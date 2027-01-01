/* uac2_sink.c — see uac2_sink.h for what this is and who calls what.
 *
 * What is ported from board A rather than reinvented, because each piece was
 * validated against the phone and the comments there record why:
 *
 *   - the feedback loop (firmware_tinyusb/src/main.c: feedback_update).
 *     Bang-bang: nudge the reported rate by a fixed +-16 (16.16) per frame in
 *     the direction that empties/fills the ring, clamped to a +-0.4% band.
 *     Board A measured a "nicer" proportional version as WORSE (0 -> 8
 *     glitches per 17 s) and reverted it. Do not fix this without an A/B
 *     glitch count.
 *   - the host-OS guess (quirk_os_guessing.c): the ORDER in which a host asks
 *     for descriptors identifies it. macOS on full speed expects a 3-byte
 *     feedback value (10.14) instead of 4 (16.16).
 *   - volume and mute are STORED and echoed but never applied: the car's head
 *     unit is the user's volume control and the phone's audio passes through
 *     untouched, exactly as board A did.
 *   - the media-key mapping and its press/release timing (hid_send_usage,
 *     hid_usage_for_playcontrol): PLAY and PAUSE both map to PLAY_PAUSE
 *     because Android ignores the discrete usages (measured 2026-10-02).
 *
 * What differs from board A, and why:
 *
 *   - the control variable is the ring level, not an I2S pool's free count.
 *   - feedback_update() runs once per received audio packet (1 kHz, the same
 *     cadence as board A's audio_task) instead of from the superloop, and only
 *     while the car is actually consuming: with no consumer the ring just
 *     fills, and letting the loop chase that would park the value on a rail
 *     for when the car does start.
 */
#include <string.h>
#include "ch32v20x.h"
#include "ch32v20x_usbfs_device.h"
#include "uac2_sink.h"
#include "ring.h"
#include "audio_stream.h"      /* audio_stream_is_active(): is J3 consuming? */

#ifndef EP4_PARK
#define EP4_PARK 0
#endif

/* ---- UAC2 control selectors and requests (Audio 2.0, 5.2.1 / 4.x) ---- */
#define CS_CLK_FREQ             0x01
#define CS_FU_MUTE              0x01
#define CS_FU_VOLUME            0x02
#define CS_IT_CONNECTOR         0x01
#define UAC2_REQ_CUR            0x01
#define UAC2_REQ_RANGE          0x02

/* ---- HID class requests (HID 1.11, 7.2) ---- */
#define HID_GET_REPORT          0x01
#define HID_GET_IDLE            0x02
#define HID_GET_PROTOCOL        0x03
#define HID_SET_REPORT          0x09
#define HID_SET_IDLE            0x0A
#define HID_SET_PROTOCOL        0x0B

/* HID consumer usages (HUT 1.22, Consumer page 0x0C) */
#define HID_USAGE_CONSUMER_STOP           0x00B7
#define HID_USAGE_CONSUMER_SCAN_NEXT      0x00B5
#define HID_USAGE_CONSUMER_SCAN_PREVIOUS  0x00B6
#define HID_USAGE_CONSUMER_PLAY_PAUSE     0x00CD

/* ---- feedback: board A's constants, verbatim ---- */
/* Samples per full-speed frame in 16.16: 44.1 * 65536 = 2890137.6 */
#define FB_NOMINAL_1616    ((int32_t)( ((uint64_t)AUDIO_SAMPLE_RATE << 16) / 1000u ))
#define FB_STEP            16        /* 16.16 units nudged per packet       */
/* Volume range, as board A answered it: -128 dB .. 0 dB in 1/256 dB steps */
#define VOL_SILENCE        ((int16_t)0x8000)
#define VOL_0_DB           ((int16_t)0x0000)
#define VOL_RES            256

#define ENT_CS(itf, cs)        ( (uint16_t)( ( (itf) << 8 ) | (cs) ) )

/* ---- state (ISR side unless noted) ---- */
static volatile uint8_t  s_alt_as;      /* alt setting of the AudioStreaming interface */
static volatile uint8_t  s_fb3;         /* 3-byte (10.14) feedback on the wire          */
static volatile int32_t  s_fb;          /* feedback value, 16.16                         */
static int32_t           s_fb_min;
static int32_t           s_fb_max;
static volatile uint8_t  s_hid_arm_pending; /* (kept for ABI compat; unused) */

/* Feature Unit state: index 0 = master, 1..2 = channels. Stored only. */
static uint8_t  s_mute[3];
static int16_t  s_volume[3];

/* Host-OS guess, board A's quirk_os_guessing.c */
enum { OS_UNKNOWN = 0, OS_LINUX = 1, OS_OSX = 2, OS_WINDOWS = 3 };
static uint8_t s_desc_seq[2];
static uint8_t s_desc_idx;

/* HID (main-loop side) */
enum { HID_IDLE = 0, HID_PRESSED };
static volatile uint8_t s_hid_state;
static uint8_t           s_hid_ticks;
static uint8_t           s_release_owed;   /* give-up: stale press may still go out */
#define HID_HOLD_TICKS     1      /* release no sooner than 10 ms after the press  */
#define HID_GIVEUP_TICKS   50     /* 500 ms: a suspended phone never completes it  */

/* Feedback pause while an EP2 report is pending (bisect 2026-12-31: with the
 * ISO IN feedback armed the SIE NAKs an armed EP2 IN forever; with the
 * feedback endpoint at NAK — the NO_FB bisect — HID goes through while EP3
 * audio OUT keeps streaming). hid_send() parks UEP4 at NAK before arming EP2;
 * the EP2 completion (j1_sink_hid_sent) or the give-up re-arms it. */
static volatile uint8_t s_fb_paused;

/* Event log published to the main loop (j1_hid_evt_poll prints it there;
 * printf must not run inside the USBFS ISR). set_alt writes these from the
 * ISR; the main loop drains them. */
static volatile uint8_t  s_alt_evt_itf, s_alt_evt_alt;
static volatile uint32_t s_alt_evt_seq;
static uint32_t          s_evt_done_seen, s_evt_alt_seen;

/* Serial-number string descriptor: 12 hex digits from the 96-bit unique ID. */
#define UID_BASE            0x1FFFF7E8u     /* per SDK FLASH_GetMACAddress() */
#define SERIAL_CHARS        12
static uint8_t s_serial[2 + 2u * SERIAL_CHARS];

/* ---- counters, all written in ISR context ---- */
volatile uint32_t j1_iso_pk, j1_iso_bytes, j1_iso_maxlen;
/* ISR entry count and EP3-specific token count. If isr_in climbs during
 * playback but ep3_tok stays 0, the SIE is not delivering EP3 completions at
 * all; if ep3_tok climbs but iso_pk does not, the OUT branch is not being
 * reached. */
volatile uint32_t j1_isr_in, j1_ep3_tok;
volatile uint32_t j1_n44, j1_n45, j1_nzlp, j1_nother;
volatile uint32_t j1_fb_sent, j1_alt1, j1_hid_keys, j1_stalls;
volatile uint32_t j1_hid_done;   /* EP2 IN completions (host collected a report) */
volatile uint32_t j1_delayed_cnt;   /* EP3 ISRs that ran late (EP4_PARK)      */

/* EP0 response scratch. Single packet, ISR-only. */
static uint8_t s_resp[64];

/* ------------------------------------------------------------------------ */
/* small helpers                                                            */
/* ------------------------------------------------------------------------ */

static void put16( uint8_t *p, uint16_t v )
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)( v >> 8 );
}

static void put32( uint8_t *p, uint32_t v )
{
    put16( p, (uint16_t)v );
    put16( p + 2, (uint16_t)( v >> 16 ) );
}

#if FB_LOG
/* ---- diagnostic snapshots and event ring (FB_LOG build only) ----------
 * The USBFS SIE has ONE UIF_TRANSFER flag and ONE INT_ST/RX_LEN pair shared
 * by every endpoint, so a later completion can overwrite an earlier one.
 * These snapshots let the main loop print what the ISR actually saw at each
 * entry, and let a gap or a bad length in EP3 OUT be traced. Written only in
 * the USBFS ISR; drained by j1_hid_evt_poll() in the main loop (printf must
 * not run in the ISR). */
volatile uint32_t j1_ep4_tok, j1_ep2_tok, j1_setup_cnt;
volatile uint32_t j1_ep0_cnt, j1_other_tok;
volatile uint8_t  j1_isr_intst, j1_isr_intflag;
volatile uint16_t j1_isr_rxlen;
volatile uint8_t  j1_isr_hist[8];
volatile uint8_t  j1_isr_hist_w;

#define J1_EVT_N 16
typedef struct {
    uint8_t  kind;      /* 'S' setup, 'L' bad EP3 length, 'R' RX_LEN moved,
                           'G' EP3 silent while EP4 ticked                  */
    uint8_t  intst;
    uint8_t  intflag;
    uint8_t  r3;        /* UEP3_RX_CTRL raw at event time                  */
    uint8_t  hist[4];   /* last 4 INT_ST values, oldest first              */
    uint16_t rx_entry;  /* RX_LEN latched at ISR entry                     */
    uint16_t arg;       /* 'L'/'R': length passed; 'G': EP4 ticks skipped  */
    uint8_t  raw[8];    /* 'S': the 8 SETUP bytes                          */
} j1_evt_t;

static volatile j1_evt_t s_evt[ J1_EVT_N ];
static volatile uint32_t s_evt_w;    /* ISR write counter                  */
static uint32_t          s_evt_r;    /* main loop read counter             */
static volatile uint32_t s_ep4_at_ep3;   /* j1_ep4_tok at last EP3 packet  */

static volatile j1_evt_t *evt_begin( uint8_t kind, uint16_t arg )
{
    uint32_t w = s_evt_w;
    volatile j1_evt_t *e = &s_evt[ w & ( J1_EVT_N - 1u ) ];
    uint8_t hw = j1_isr_hist_w;
    uint8_t i;

    e->kind     = kind;
    e->intst    = j1_isr_intst;
    e->intflag  = j1_isr_intflag;
    e->r3       = USBFSD->UEP3_RX_CTRL;
    e->rx_entry = j1_isr_rxlen;
    e->arg      = arg;
    for( i = 0u; i < 4u; i++ )
        e->hist[i] = j1_isr_hist[(uint8_t)( hw - 4u + i ) & 7u];
    for( i = 0u; i < 8u; i++ )
        e->raw[i] = 0u;
    return e;
}

static void evt_end( void )
{
    s_evt_w = s_evt_w + 1u;
}

void j1_sink_log_setup( void )
{
    volatile j1_evt_t *e = evt_begin( 'S', 0u );
    uint8_t i;
    for( i = 0u; i < 8u; i++ )
        e->raw[i] = USBFS_EP0_Buf[i];
    evt_end();
}
#endif /* FB_LOG */

/* ------------------------------------------------------------------------ */
/* feedback endpoint                                                        */
/* ------------------------------------------------------------------------ */

/* Load the current feedback value and mark EP4 ready. An isochronous IN
 * endpoint takes no handshake, so "NONE" is the response that sends. No data
 * toggle: isochronous packets are DATA0-only. */
#if !NO_FB
static void feedback_arm( void )
{
    uint32_t v = (uint32_t)s_fb;

    if( s_fb3 )
    {
        v >>= 2;                                 /* 16.16 -> 10.14 */
        USBFS_EP4_Buf[0] = (uint8_t)v;
        USBFS_EP4_Buf[1] = (uint8_t)( v >> 8 );
        USBFS_EP4_Buf[2] = (uint8_t)( v >> 16 );
        USBFSD->UEP4_TX_LEN = 3;
    }
    else
    {
        USBFS_EP4_Buf[0] = (uint8_t)v;
        USBFS_EP4_Buf[1] = (uint8_t)( v >> 8 );
        USBFS_EP4_Buf[2] = (uint8_t)( v >> 16 );
        USBFS_EP4_Buf[3] = (uint8_t)( v >> 24 );
        USBFSD->UEP4_TX_LEN = 4;
    }
    USBFSD->UEP4_TX_CTRL = USBFS_UEP_T_RES_NONE;
}
#endif /* !NO_FB */

static void feedback_reset( void )
{
    const int32_t nominal = FB_NOMINAL_1616;

    s_fb = nominal;
    /* +-0.4%-ish band: wide enough for any crystal, narrow enough that a
     * runaway value cannot audibly mistune playback. */
    s_fb_min = nominal - ( nominal >> 8 );
    s_fb_max = nominal + ( nominal >> 8 );
}

/* Board A's bang-bang loop. See the file header before changing it. */
static void feedback_update( void )
{
#if FB_FREEZE
    /* A/B build: hold the feedback value at nominal (skip the ring-level
     * bang-bang) to test whether the periodic ~0.17 s dropouts come from the
     * feedback regulation loop. */
    s_fb = FB_NOMINAL_1616;
    return;
#endif

    /* The ring level only means something while J3 is taking audio out. With
     * no consumer the ring simply fills; chasing that would drive the value to
     * the slow rail and leave it there for when the car does start. */
    if( !audio_stream_is_active() )
    {
        s_fb = FB_NOMINAL_1616;
        return;
    }

    const int32_t level = (int32_t)ring_avail();
    const int32_t error = level - (int32_t)( RING_HALFWORDS / 2u );

    if( error > 0 )
    {
        s_fb -= FB_STEP;                 /* too full: tell the phone to slow down */
    }
    else if( error < 0 )
    {
        s_fb += FB_STEP;                 /* too empty: tell the phone to speed up  */
    }

    if( s_fb < s_fb_min ) s_fb = s_fb_min;
    if( s_fb > s_fb_max ) s_fb = s_fb_max;
}

#if EP4_PARK
/* Set by j1_sink_j3_isr_done() (called at the end of the J3 USBD ISR) when a
 * USBFS EP3 OUT completion was sitting pending at that moment: we are about
 * to run the USBFS ISR late (delayed by the J3 ISR), i.e. after the phone's
 * EP4 IN poll has already passed for this frame. Then arming EP4 would only
 * feed the NEXT frame's poll, which lands ~4 us after the next EP3 OUT data
 * ends — right inside the next delayed window — so skip arming that frame. */
static volatile uint8_t s_j3_delayed;

void j1_sink_j3_isr_done( void )
{
    if( ( USBFSD->INT_FG & USBFS_UIF_TRANSFER ) != 0u &&
        ( ( USBFSD->INT_ST & ( USBFS_UIS_TOKEN_MASK | USBFS_UIS_ENDP_MASK ) ) ==
          ( USBFS_UIS_TOKEN_OUT | DEF_UEP3 ) ) )
    {
        s_j3_delayed = 1u;
    }
}
#endif

void j1_sink_feedback_done( void )
{
#if NO_FB
    return;                     /* bisect build: EP1 IN is never armed */
#else
    if( !s_alt_as )
    {
        USBFSD->UEP4_TX_CTRL = USBFS_UEP_T_RES_NAK;
        return;
    }
    j1_fb_sent++;
#if EP4_PARK
    /* SIE shared-register workaround (2026-12-31, diag2 run): the USBFS SIE
     * has one INT_ST/RX_LEN pair for every endpoint and one UIF_TRANSFER
     * flag. When the USBFS ISR is delayed past the EP4 IN token that the
     * phone sends ~4 us after each EP3 OUT data ends (completion ~12 us
     * after it), the EP4 IN completion
     * overwrites the pending EP3 OUT status and the audio packet is lost
     * (~0.18 s every ~7.65 s while J3 streams; see the EP3BAD/EP3GAP/SETUP
     * [evt] lines and the NO_FB control run, which is gap-free). So do NOT
     * keep EP4 armed between frames: park it here, and re-arm it from the
     * EP3 OUT handler (j1_sink_iso_out) right after feedback_update(). In a
     * delayed-ISR frame the phone's EP4 poll then finds nothing armed -> no
     * completion -> INT_ST/RX_LEN survive -> the EP3 packet is still
     * processed. The phone misses one feedback poll in that frame; the
     * hid_send() pause already relies on EP4 NAK being tolerated. */
    USBFSD->UEP4_TX_CTRL = (uint8_t)( ( USBFSD->UEP4_TX_CTRL & ~USBFS_UEP_T_RES_MASK ) |
                                      USBFS_UEP_T_RES_NAK );
#if FB_LOG
    if( s_j3_delayed )
    {
        /* An EP4 completion was serviced while a delayed EP3 was flagged:
         * the EP4 IN overwrote INT_ST before the EP3 OUT ISR ran. */
        (void)evt_begin( 'K', (uint16_t)j1_isr_rxlen );
        evt_end();
    }
#endif
    s_j3_delayed = 0u;          /* the EP4 branch consumed whatever was pending */
#else
    if( !s_fb_paused )
        feedback_arm();
#endif
#endif
}

/* ------------------------------------------------------------------------ */
/* isochronous OUT: phone -> ring                                           */
/* ------------------------------------------------------------------------ */

void j1_sink_iso_out( const uint8_t *data, uint16_t len )
{
#if EP4_PARK && !NO_FB
    /* EP4_PARK: EP4 is parked at NAK between frames (see feedback_done) and
     * re-armed here, at the very top of the handler. The phone's EP4 IN poll
     * follows the end of the EP3 OUT data on the wire by only ~4 us, so the
     * arm must happen before ring_write() and the rest of the handler, or
     * the poll misses and EP4 only answers every other frame (e4t ~ 0.5/ms,
     * observed in the fbfix run). The value armed is the one computed at the
     * previous packet's feedback_update() (one frame stale, 16.16 LSB;
     * irrelevant to the bang-bang loop). If this ISR ran late (the J3 ISR
     * delayed it past the poll), skip the arm: the poll for this frame is
     * already gone, and arming now would only feed the next frame's poll
     * inside the next delayed window. */
    {
        uint8_t delayed = s_j3_delayed;
        s_j3_delayed = 0u;
        if( s_alt_as && !s_fb_paused )
        {
            if( delayed )
                j1_delayed_cnt++;
            else
                feedback_arm();
        }
    }
#endif
#if FB_LOG
    /* Diagnostics: EP4 IN completes once per 1 ms frame, so the number of
     * EP4 completions since the previous EP3 packet is the silence length in
     * ms. Also flag any RX_LEN change between ISR entry and this call. */
    {
        uint32_t e4 = j1_ep4_tok;
        uint32_t d  = e4 - s_ep4_at_ep3;
        if( s_alt_as && d > 3u )
        {
            (void)evt_begin( 'G', (uint16_t)( d > 0xFFFFu ? 0xFFFFu : d ) );
            evt_end();
        }
        s_ep4_at_ep3 = e4;
        if( j1_isr_rxlen != len )
        {
            (void)evt_begin( 'R', len );
            evt_end();
        }
    }
#endif
    j1_iso_pk++;
    j1_iso_bytes += len;
    if( len > j1_iso_maxlen ) j1_iso_maxlen = len;

    /* Histogram by stereo frames. The host should only ever send 44 or 45;
     * anything else is the first thing to show a broken pipe, and a max of 64
     * would mean the SIE truncated the packet to a "normal" endpoint size. */
    if( len == 176u )      j1_n44++;
    else if( len == 180u ) j1_n45++;
    else if( len == 0u )   j1_nzlp++;
    else
    {
        j1_nother++;
#if FB_LOG
        (void)evt_begin( 'L', len );
        evt_end();
#endif
    }

    if( len >= 2u && len <= DEF_USBD_ENDP3_SIZE )
    {
        ring_write( data, (uint16_t)( len & ~1u ) );
    }

    feedback_update();
}

bool j1_sink_streaming( void )
{
    return s_alt_as != 0u;
}

/* ------------------------------------------------------------------------ */
/* interfaces                                                               */
/* ------------------------------------------------------------------------ */

#if !HID_ONLY
static void rx_res( uint8_t value )
{
    USBFSD->UEP3_RX_CTRL = (uint8_t)( ( USBFSD->UEP3_RX_CTRL & ~USBFS_UEP_R_RES_MASK ) | value );
}
#endif

bool j1_sink_set_alt( uint8_t itf, uint8_t alt )
{
    s_alt_evt_itf = itf;
    s_alt_evt_alt = alt;
    s_alt_evt_seq++;
#if HID_ONLY
    return ( itf == ITF_NUM_HID ) ? ( alt == 0u ) : false;
#else
    if( itf == ITF_NUM_AUDIO_STREAM )
    {
        if( alt > 1u ) return false;

        if( alt == 1u )
        {
            j1_alt1++;
            feedback_reset();
            s_alt_as = 1u;
#if FB_LOG
            s_ep4_at_ep3 = j1_ep4_tok;          /* gap tracker baseline */
#endif
            rx_res( USBFS_UEP_R_RES_NONE );     /* accept audio: ISO OUT has no handshake */
#if !NO_FB
            if( !s_fb_paused )
                feedback_arm();                 /* and start answering the feedback EP    */
#endif
        }
        else
        {
            s_alt_as = 0u;
            rx_res( USBFS_UEP_R_RES_NAK );      /* no stream: take nothing                */
            USBFSD->UEP4_TX_CTRL = USBFS_UEP_T_RES_NAK;
        }
        return true;
    }

    if( itf == ITF_NUM_AUDIO_CTRL || itf == ITF_NUM_HID )
    {
        return alt == 0u;
    }
    return false;
#endif
}

uint8_t j1_sink_get_alt( uint8_t itf )
{
#if HID_ONLY
    (void)itf;
    return 0u;
#else
    if( itf == ITF_NUM_AUDIO_STREAM ) return s_alt_as;
    if( itf < ITF_NUM_TOTAL ) return 0u;
    return 0u;
#endif
}

/* ------------------------------------------------------------------------ */
/* EP0: descriptors and the host-OS guess                                   */
/* ------------------------------------------------------------------------ */

/* Each OS asks for descriptors in its own order (board A's measurements):
 *   Windows 10-11    Device, Config,  BOS,    String
 *   Linux 3.16-6.8   Device, BOS,     Config, String
 *   macOS Ventura+   Device, String,  Config | BOS, (BOS | Config)
 * So the first two requests after the device descriptor identify it. */
static uint8_t os_guess( void )
{
    if( s_desc_idx < 2u ) return OS_UNKNOWN;
    if( s_desc_seq[0] == USB_DESCR_TYP_BOS && s_desc_seq[1] == USB_DESCR_TYP_CONFIG )
        return OS_LINUX;
    if( s_desc_seq[0] == USB_DESCR_TYP_CONFIG && s_desc_seq[1] == USB_DESCR_TYP_BOS )
        return OS_WINDOWS;
    if( s_desc_seq[0] == USB_DESCR_TYP_STRING &&
        ( s_desc_seq[1] == USB_DESCR_TYP_BOS || s_desc_seq[1] == USB_DESCR_TYP_CONFIG ) )
        return OS_OSX;
    return OS_UNKNOWN;
}

void j1_sink_note_descriptor( uint8_t type )
{
    if( type == USB_DESCR_TYP_DEVICE )
    {
        s_desc_idx = 0;
        return;
    }
    /* Skip a redundant repeat of the same type: hosts re-ask for the
     * configuration descriptor first truncated, then in full. */
    if( s_desc_idx == 0u || ( s_desc_idx == 1u && s_desc_seq[0] != type ) )
    {
        s_desc_seq[s_desc_idx++] = type;
    }
}

const uint8_t *j1_sink_config_descriptor( void )
{
#if HID_ONLY
    return MyCfgDescr;
#else
    /* Decided per request, so macOS gets the 3-byte variant from its very
     * first config read — by then it has already asked for a string. */
    s_fb3 = ( os_guess() == OS_OSX ) ? 1u : 0u;
    return s_fb3 ? MyCfgDescrFb3 : MyCfgDescr;
#endif
}

const uint8_t *j1_sink_serial_descriptor( void )
{
    return s_serial;
}

/* ------------------------------------------------------------------------ */
/* EP0: class requests                                                      */
/* ------------------------------------------------------------------------ */

static bool hid_request( uint8_t is_in, uint8_t bRequest, uint16_t wLength,
                         const uint8_t **resp, uint16_t *resp_len )
{
    static uint8_t r[2];

    switch( bRequest )
    {
        case HID_GET_REPORT:
            /* The report map has no report IDs, so the input report is a bare
             * 16-bit usage. Never STALL a probe a real host makes during
             * enumeration: answer with "no key pressed". */
            if( !is_in ) return false;
            r[0] = 0;
            r[1] = 0;
            *resp = r;
            *resp_len = ( wLength < 2u ) ? wLength : 2u;
            return true;

        case HID_GET_IDLE:
            if( !is_in ) return false;
            r[0] = 0;
            *resp = r;
            *resp_len = 1;
            return true;

        case HID_GET_PROTOCOL:
            if( !is_in ) return false;
            r[0] = 1;                      /* report protocol */
            *resp = r;
            *resp_len = 1;
            return true;

        case HID_SET_IDLE:
        case HID_SET_PROTOCOL:
        case HID_SET_REPORT:
            return true;                   /* accepted; payload, if any, ignored */

        default:
            return false;
    }
}

/* Requests addressed to an AudioControl entity. wValue = (CS << 8) | CN,
 * wIndex = (entity << 8) | interface. */
#if !HID_ONLY
static bool audio_request( uint8_t is_in, uint8_t bRequest, uint16_t wValue,
                           uint16_t wIndex, const uint8_t **resp, uint16_t *resp_len )
{
    uint8_t *b = s_resp;
    const uint8_t entity = (uint8_t)( wIndex >> 8 );
    const uint8_t cs     = (uint8_t)( wValue >> 8 );
    const uint8_t cn     = (uint8_t)( wValue & 0xFFu );

    if( cn > 2u ) return false;            /* master + two channels only */

    switch( ENT_CS( entity, cs ) )
    {
        case ENT_CS( UAC2_ENTITY_CLOCK, CS_CLK_FREQ ):
            if( bRequest == UAC2_REQ_CUR )
            {
                /* 44100 Hz, the only rate this bridge runs. A SET_CUR is
                 * accepted and ignored. */
                put32( b, AUDIO_SAMPLE_RATE );
                *resp_len = 4;
            }
            else if( bRequest == UAC2_REQ_RANGE && is_in )
            {
                put16( b + 0,  1 );                        /* wNumSubRanges */
                put32( b + 2,  AUDIO_SAMPLE_RATE );        /* dMIN          */
                put32( b + 6,  AUDIO_SAMPLE_RATE );        /* dMAX          */
                put32( b + 10, 0 );                        /* dRES          */
                *resp_len = 14;
            }
            else
            {
                return false;
            }
            break;

        case ENT_CS( UAC2_ENTITY_FEATURE_UNIT, CS_FU_MUTE ):
            if( bRequest != UAC2_REQ_CUR ) return false;
            b[0] = s_mute[cn];
            *resp_len = 1;
            break;

        case ENT_CS( UAC2_ENTITY_FEATURE_UNIT, CS_FU_VOLUME ):
            if( bRequest == UAC2_REQ_CUR )
            {
                put16( b, (uint16_t)s_volume[cn] );
                *resp_len = 2;
            }
            else if( bRequest == UAC2_REQ_RANGE && is_in )
            {
                put16( b + 0, 1 );                          /* wNumSubRanges  */
                put16( b + 2, (uint16_t)VOL_SILENCE );      /* dMIN  -128 dB  */
                put16( b + 4, (uint16_t)VOL_0_DB );         /* dMAX    0 dB   */
                put16( b + 6, VOL_RES );                    /* dRES  1/256 dB */
                *resp_len = 8;
            }
            else
            {
                return false;
            }
            break;

        case ENT_CS( UAC2_ENTITY_INPUT_TERMINAL, CS_IT_CONNECTOR ):
            if( bRequest != UAC2_REQ_CUR ) return false;
            b[0] = 0;                                      /* no plug inserted */
            *resp_len = 1;
            break;

        default:
            return false;
    }

    if( is_in ) *resp = s_resp;
    return true;
}
#endif /* !HID_ONLY */

bool j1_sink_setup( uint8_t bmRequestType, uint8_t bRequest, uint16_t wValue,
                    uint16_t wIndex, uint16_t wLength,
                    const uint8_t **resp, uint16_t *resp_len )
{
    const uint8_t is_in      = (uint8_t)( bmRequestType & DEF_UEP_IN );
    const uint8_t recipient  = (uint8_t)( bmRequestType & USB_REQ_RECIP_MASK );
    const uint8_t itf        = (uint8_t)( wIndex & 0xFFu );

    *resp     = NULL;
    *resp_len = 0;

    /* Same rule the car side learned the hard way: a real host's identify
     * sequence includes requests we cannot predict, and a STALL aborts it. So
     * the HID interface answers its probes; the audio function STALLs only
     * what it genuinely does not define. */
    if( recipient == USB_REQ_RECIP_INTERF && itf == ITF_NUM_HID )
    {
        return hid_request( is_in, bRequest, wLength, resp, resp_len );
    }

#if HID_ONLY
    return false;          /* HID-only build: no audio function exists */
#else
    if( recipient != USB_REQ_RECIP_INTERF || itf != ITF_NUM_AUDIO_CTRL )
    {
        return false;          /* nothing is defined on the AS interface or on an endpoint */
    }

    if( !audio_request( is_in, bRequest, wValue, wIndex, resp, resp_len ) )
    {
        j1_stalls++;
        return false;
    }
    return true;
#endif
}

void j1_sink_class_data_out( const uint8_t *data, uint16_t len )
{
#if HID_ONLY
    (void)data;
    (void)len;
#else
    /* The request's fields are still in the stack's USBFS_SetupReq* globals. */
    const uint8_t entity = (uint8_t)( USBFS_SetupReqIndex >> 8 );
    const uint8_t cs     = (uint8_t)( USBFS_SetupReqValue >> 8 );
    const uint8_t cn     = (uint8_t)( USBFS_SetupReqValue & 0xFFu );
    const uint8_t itf    = (uint8_t)( USBFS_SetupReqIndex & 0xFFu );

    if( itf != ITF_NUM_AUDIO_CTRL || cn > 2u || USBFS_SetupReqCode != UAC2_REQ_CUR ) return;

    switch( ENT_CS( entity, cs ) )
    {
        case ENT_CS( UAC2_ENTITY_FEATURE_UNIT, CS_FU_MUTE ):
            if( len >= 1u ) s_mute[cn] = (uint8_t)( data[0] & 1u );
            break;

        case ENT_CS( UAC2_ENTITY_FEATURE_UNIT, CS_FU_VOLUME ):
            if( len >= 2u ) s_volume[cn] = (int16_t)( data[0] | ( (uint16_t)data[1] << 8 ) );
            break;

        default:
            /* Clock frequency SET_CUR: the host is welcome to ask for 44100. */
            break;
    }
#endif
}

/* ------------------------------------------------------------------------ */
/* media keys (main loop)                                                   */
/* ------------------------------------------------------------------------ */

/* Map an iAP PlayControlCmd to a HID consumer usage; 0 = no equivalent, which
 * is dropped rather than guessed at. Board A measured that Android ignores
 * the discrete PLAY (0xB0) / PAUSE (0xB1) usages and honours only PLAY_PAUSE,
 * so both go there. The cost is a lossy mapping: car PLAY while the phone is
 * already playing will PAUSE it. Accepted there ("i can click play again"). */
static uint16_t hid_usage_for_playcontrol( uint8_t cmd )
{
    switch( cmd )
    {
        case 0x01: return HID_USAGE_CONSUMER_PLAY_PAUSE;      /* TOGGLE       */
        case 0x02: return HID_USAGE_CONSUMER_STOP;            /* STOP         */
        case 0x03: return HID_USAGE_CONSUMER_SCAN_NEXT;       /* NEXT_TRACK   */
        case 0x04: return HID_USAGE_CONSUMER_SCAN_PREVIOUS;   /* PREV_TRACK   */
        case 0x08: return HID_USAGE_CONSUMER_SCAN_NEXT;       /* NEXT         */
        case 0x09: return HID_USAGE_CONSUMER_SCAN_PREVIOUS;   /* PREV         */
        case 0x0A: return HID_USAGE_CONSUMER_PLAY_PAUSE;      /* PLAY         */
        case 0x0B: return HID_USAGE_CONSUMER_PLAY_PAUSE;      /* PAUSE        */
        case 0x0C: return HID_USAGE_CONSUMER_SCAN_NEXT;       /* NEXT_CHAPTER */
        case 0x0D: return HID_USAGE_CONSUMER_SCAN_PREVIOUS;   /* PREV_CHAPTER */
        /* 0x05 START_FF / 0x06 START_REW / 0x07 END_FF_REW: no HID equivalent */
        default:   return 0;
    }
}

/* Put one 2-byte report on EP2. EP2 is transmit-only, so its data lives at the
 * UEP2_DMA base (a bidirectional endpoint would read it from base + 64).
 * Deliberately not USBFS_Endp_DataUp(): its copy mode writes through
 * USBFSD_UEP_BUF(), which adds 0x20000000 to the DMA address.
 *
 * While the audio stream is active the feedback endpoint is held at NAK for
 * the duration of the transfer: with the ISO IN feedback armed the USBFS SIE
 * NAKs an armed EP2 IN indefinitely (bisect 2026-12-31, EP1 and EP4 alike).
 * j1_sink_hid_sent() re-arms the feedback when the EP2 IN completes, and the
 * give-up path does the same if the report never goes out. EP3 audio OUT
 * keeps streaming the whole time. */
static bool hid_send( uint16_t usage )
{
    if( USBFS_Endp_Busy[ DEF_UEP2 ] ) return false;     /* a report is still out */

    USBFS_EP2_Buf[0] = (uint8_t)usage;
    USBFS_EP2_Buf[1] = (uint8_t)( usage >> 8 );
    NVIC_DisableIRQ( USBFS_IRQn );
    USBFS_Endp_Busy[ DEF_UEP2 ] = 1;
    USBFSD->UEP2_TX_LEN = 2;
    USBFSD->UEP2_TX_CTRL = (uint8_t)( ( USBFSD->UEP2_TX_CTRL & ~USBFS_UEP_T_RES_MASK ) | USBFS_UEP_T_RES_ACK );
#if !NO_FB
    if( s_alt_as )
    {
        USBFSD->UEP4_TX_CTRL = (uint8_t)( ( USBFSD->UEP4_TX_CTRL & ~USBFS_UEP_T_RES_MASK ) | USBFS_UEP_T_RES_NAK );
        s_fb_paused = 1u;
    }
#endif
    NVIC_EnableIRQ( USBFS_IRQn );
    return true;
}

/* EP2 IN completion (called from the USBFS ISR; also from the give-up path).
 * Re-arm the feedback endpoint if hid_send() paused it. */
void j1_sink_hid_sent( void )
{
#if !NO_FB
    if( s_fb_paused )
    {
        s_fb_paused = 0u;
        if( s_alt_as ) feedback_arm();
    }
#endif
}

bool j1_sink_hid_playcontrol( uint8_t playcontrol_cmd )
{
    const uint16_t usage = hid_usage_for_playcontrol( playcontrol_cmd );

    if( usage == 0u || s_hid_state != HID_IDLE ) return false;
    if( !hid_send( usage ) ) return false;     /* endpoint busy or bus suspended */

    s_hid_ticks  = 0;
    s_hid_state  = HID_PRESSED;
    j1_hid_keys++;
    printf( "[hid] arm#%lu usage=%04X ep2c=%02x ep2l=%u busy2=%u ep3=%lu str=%u\r\n",
            (unsigned long)j1_hid_keys, (unsigned)usage,
            (unsigned)USBFSD->UEP2_TX_CTRL, (unsigned)USBFSD->UEP2_TX_LEN,
            (unsigned)USBFS_Endp_Busy[ DEF_UEP2 ],
            (unsigned long)j1_iso_pk, (unsigned)s_alt_as );
    return true;
}

void j1_sink_tick( void )
{
    if( s_hid_state == HID_PRESSED )
    {
        s_hid_ticks++;

        /* Send the release a few ms after the press, not back-to-back, so the
         * host sees a distinct press edge before the release. */
        if( s_hid_ticks >= HID_HOLD_TICKS && USBFS_Endp_Busy[ DEF_UEP2 ] == 0u )
        {
            if( hid_send( 0 ) )
            {
                s_hid_state = HID_IDLE;
                printf( "[hid] rel ep2c=%02x ep2l=%u busy2=%u ep3=%lu\r\n",
                        (unsigned)USBFSD->UEP2_TX_CTRL, (unsigned)USBFSD->UEP2_TX_LEN,
                        (unsigned)USBFS_Endp_Busy[ DEF_UEP2 ], (unsigned long)j1_iso_pk );
            }
        }

        /* A phone timing out into suspend between the press and the release is
         * routine. Give up waiting rather than refusing every later key, but
         * remember the press is still armed in the SIE: if it ever goes out
         * later the host has seen 0x00CD without its release, so the release
         * is owed. Resume the feedback that hid_send() paused, too. */
        if( s_hid_state == HID_PRESSED && s_hid_ticks >= HID_GIVEUP_TICKS )
        {
            printf( "[hid] giveup busy2=%u ep2c=%02x hidst=%u ep3=%lu\r\n",
                    (unsigned)USBFS_Endp_Busy[ DEF_UEP2 ],
                    (unsigned)USBFSD->UEP2_TX_CTRL,
                    (unsigned)s_hid_state, (unsigned long)j1_iso_pk );
            s_hid_state = HID_IDLE;
            s_release_owed = 1u;
            j1_sink_hid_sent();
        }
        return;
    }

    /* Give-up left a press armed in the SIE. When it finally completes, send
     * the matching 0x0000 so the phone's consumer state is not stuck pressed
     * (a repeated 0x00CD then would be a no-op for the host). */
    if( s_release_owed && USBFS_Endp_Busy[ DEF_UEP2 ] == 0u )
    {
        if( hid_send( 0 ) )
        {
            s_release_owed = 0u;
            printf( "[hid] rel-late ep2c=%02x ep2l=%u busy2=%u ep3=%lu\r\n",
                    (unsigned)USBFSD->UEP2_TX_CTRL, (unsigned)USBFSD->UEP2_TX_LEN,
                    (unsigned)USBFS_Endp_Busy[ DEF_UEP2 ], (unsigned long)j1_iso_pk );
        }
    }
}

#if FB_LOG
/* Drain the ISR diagnostic event ring (see evt_begin): SETUP packets seen by
 * the SIE, EP3 OUT completions with a bad length, RX_LEN moving during the
 * ISR, and EP3 silences measured in EP4 (1 ms) ticks. */
static void j1_evt_poll( void )
{
    uint32_t w = s_evt_w;
    if( (uint32_t)( w - s_evt_r ) > J1_EVT_N ) s_evt_r = w - J1_EVT_N;
    while( s_evt_r != w )
    {
        uint32_t r = s_evt_r;
        const volatile j1_evt_t *e = &s_evt[ r & ( J1_EVT_N - 1u ) ];
        uint8_t k = e->kind;
        uint8_t h0 = e->hist[0], h1 = e->hist[1], h2 = e->hist[2], h3 = e->hist[3];

        if( k == 'S' )
            printf( "[evt] SETUP raw=%02x%02x%02x%02x%02x%02x%02x%02x "
                    "st=%02x fg=%02x r3=%02x rx=%u h=%02x,%02x,%02x,%02x\r\n",
                    e->raw[0], e->raw[1], e->raw[2], e->raw[3],
                    e->raw[4], e->raw[5], e->raw[6], e->raw[7],
                    e->intst, e->intflag, e->r3, e->rx_entry, h0, h1, h2, h3 );
        else if( k == 'L' )
            printf( "[evt] EP3BAD len=%u rx_entry=%u st=%02x fg=%02x r3=%02x\r\n",
                    e->arg, e->rx_entry, e->intst, e->intflag, e->r3 );
        else if( k == 'R' )
            printf( "[evt] RXCHG use=%u entry=%u st=%02x fg=%02x\r\n",
                    e->arg, e->rx_entry, e->intst, e->intflag );
        else if( k == 'G' )
            printf( "[evt] EP3GAP ms=%u st=%02x fg=%02x r3=%02x rx=%u "
                    "h=%02x,%02x,%02x,%02x\r\n",
                    e->arg, e->intst, e->intflag, e->r3, e->rx_entry, h0, h1, h2, h3 );
        else if( k == 'K' )
            printf( "[evt] EP3KILL rx=%u st=%02x fg=%02x r3=%02x "
                    "h=%02x,%02x,%02x,%02x\r\n",
                    e->rx_entry, e->intst, e->intflag, e->r3, h0, h1, h2, h3 );

        s_evt_r = r + 1u;
        w = s_evt_w;
    }
}
#endif

/* Main-loop event drain: prints EP2 completions (j1_hid_done is bumped in the
 * ISR) and J1 SET_INTERFACE calls (captured in the ISR) in order, with the
 * live register state so a wedge shows exactly which arm got stuck. */
void j1_hid_evt_poll( void )
{
#if FB_LOG
    j1_evt_poll();
#endif
    if( j1_hid_done != s_evt_done_seen )
    {
        s_evt_done_seen = j1_hid_done;
        printf( "[hid] done hd=%lu ep2c=%02x ep2l=%u busy2=%u ep3=%lu str=%u\r\n",
                (unsigned long)j1_hid_done,
                (unsigned)USBFSD->UEP2_TX_CTRL, (unsigned)USBFSD->UEP2_TX_LEN,
                (unsigned)USBFS_Endp_Busy[ DEF_UEP2 ],
                (unsigned long)j1_iso_pk, (unsigned)s_alt_as );
    }
    if( s_alt_evt_seq != s_evt_alt_seen )
    {
        s_evt_alt_seen = s_alt_evt_seq;
        printf( "[j1] set_alt itf=%u alt=%u ep3=%lu sent=%lu\r\n",
                (unsigned)s_alt_evt_itf, (unsigned)s_alt_evt_alt,
                (unsigned long)j1_iso_pk, (unsigned long)j1_fb_sent );
    }
}

#if FB_LOG
/* 100 ms diagnostic (FB_LOG=1 build): ring level + feedback value, so the
 * ring trajectory around a dropout can be read straight off the UART log.
 * Extended: ISR entry counts per token/endpoint and the raw shared registers
 * (UEP3_RX_CTRL, last INT_ST/INT_FG/RX_LEN seen at ISR entry). */
static uint32_t s_fb_log_ticks;

void j1_fb_log_tick( void )
{
    if( ++s_fb_log_ticks < 10u ) return;
    s_fb_log_ticks = 0u;
    printf( "[fb] avail=%u lvl=%u%% fb=%ld str=%u ep3=%lu isr=%lu e3t=%lu "
            "e4t=%lu e2t=%lu sup=%lu oth=%lu mx=%lu dly=%lu r3=%02x st=%02x fg=%02x rx=%u\r\n",
            (unsigned)ring_avail(), (unsigned)ring_level_pct(), (long)s_fb,
            (unsigned)s_alt_as, (unsigned long)j1_iso_pk,
            (unsigned long)j1_isr_in, (unsigned long)j1_ep3_tok,
            (unsigned long)j1_ep4_tok, (unsigned long)j1_ep2_tok,
            (unsigned long)j1_setup_cnt, (unsigned long)j1_nother,
            (unsigned long)j1_iso_maxlen,
            (unsigned long)j1_delayed_cnt,
            (unsigned)USBFSD->UEP3_RX_CTRL,
            (unsigned)j1_isr_intst, (unsigned)j1_isr_intflag,
            (unsigned)j1_isr_rxlen );
}
#endif

#if HID_ONLY || FORCE_HID
/* HID-only / forced-HID test builds: force one Play/Pause report onto EP2
 * every 5 s. Called from the 10 ms pump in main.c. The arm is unconditional —
 * even if the previous report is still marked busy — because exercising the
 * ACK write itself is the point of this build. */
static uint32_t s_hid_test_ticks;
static uint32_t s_hid_test_n;
static uint32_t s_hid_test_last_done;

void j1_hid_test_tick( void )
{
    if( j1_hid_done != s_hid_test_last_done )
    {
        s_hid_test_last_done = j1_hid_done;
        printf( "[hid] completed #%lu (arms=%lu)\r\n",
                (unsigned long)s_hid_test_last_done,
                (unsigned long)s_hid_test_n );
    }

    if( ++s_hid_test_ticks < 500u ) return;   /* 500 x 10 ms = 5 s */
    s_hid_test_ticks = 0u;
    s_hid_test_n++;

    USBFS_EP2_Buf[0] = (uint8_t)HID_USAGE_CONSUMER_PLAY_PAUSE;
    USBFS_EP2_Buf[1] = 0x00;
    NVIC_DisableIRQ( USBFS_IRQn );
    USBFS_Endp_Busy[ DEF_UEP2 ] = 1u;
    USBFSD->UEP2_TX_LEN = 2u;
    USBFSD->UEP2_TX_CTRL = (uint8_t)( ( USBFSD->UEP2_TX_CTRL & ~USBFS_UEP_T_RES_MASK ) | USBFS_UEP_T_RES_ACK );
    NVIC_EnableIRQ( USBFS_IRQn );

    s_hid_state = HID_PRESSED;
    s_hid_ticks = 0u;
    j1_hid_keys++;

    printf( "[hid] arm#%lu usage=00CD ep2c=%02x ep2l=%u busy2=%u done=%lu\r\n",
            (unsigned long)s_hid_test_n,
            (unsigned)USBFSD->UEP2_TX_CTRL,
            (unsigned)USBFSD->UEP2_TX_LEN,
            (unsigned)USBFS_Endp_Busy[ DEF_UEP2 ],
            (unsigned long)j1_hid_done );
}
#endif

/* ------------------------------------------------------------------------ */
/* lifecycle                                                                */
/* ------------------------------------------------------------------------ */

void j1_sink_bus_reset( void )
{
    s_alt_as   = 0u;
    s_fb3      = 0u;
    s_hid_state = HID_IDLE;
    s_desc_idx = 0u;
    feedback_reset();
}

void j1_sink_init( void )
{
    static const char hex[] = "0123456789ABCDEF";
    const uint8_t *uid = (const uint8_t *)UID_BASE;

    memset( s_mute,   0, sizeof(s_mute) );
    memset( s_volume, 0, sizeof(s_volume) );

    s_serial[0] = (uint8_t)sizeof(s_serial);
    s_serial[1] = 0x03;
    for( uint32_t i = 0; i < SERIAL_CHARS; i++ )
    {
        const uint8_t nib = ( i & 1u ) ? ( uid[i / 2u] >> 4 ) : ( uid[i / 2u] & 0x0Fu );
        s_serial[2u + 2u * i]     = (uint8_t)hex[nib];
        s_serial[2u + 2u * i + 1u] = 0;
    }

    j1_sink_bus_reset();
}

/* ------------------------------------------------------------------------ */
/* diagnostics                                                              */
/* ------------------------------------------------------------------------ */

void j1_sink_diag( j1_sink_diag_t *out )
{
    if( !out ) return;

    out->isr_in     = j1_isr_in;
    out->ep3_tok    = j1_ep3_tok;
    out->iso_pk     = j1_iso_pk;
    out->iso_bytes  = j1_iso_bytes;
    out->iso_maxlen = j1_iso_maxlen;
    out->n44        = j1_n44;
    out->n45        = j1_n45;
    out->nzlp       = j1_nzlp;
    out->nother     = j1_nother;
    out->fb_sent    = j1_fb_sent;
    out->alt1_count = j1_alt1;
    out->hid_keys   = j1_hid_keys;
    out->hid_done   = j1_hid_done;
    out->stalls     = j1_stalls;
    out->fb         = s_fb;
    out->streaming  = s_alt_as;
    out->fb3        = s_fb3;
    out->os_guess   = os_guess();
}
