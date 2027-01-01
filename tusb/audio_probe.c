/* audio_probe.c — M5 bench probe for the UAC1 ISO IN path on CH32 fsdev.
 *
 * Replaces audio_stub.c's driver registration with one that actually opens
 * the isochronous IN endpoint and streams a fixed silence cadence. See
 * audio_probe.h for what it is trying to prove and why.
 *
 * Deliberately absent, to keep the probe's failure modes unambiguous:
 *   - no ring buffer, no audio source  (payload is a constant zero buffer)
 *   - no drift17 EOF-critical arm deferral  (RP2040 erratum, no CH32 analogue)
 *   - no hardware double buffering  (impossible here: fsdev_ch32.h pins
 *     FSDEV_USE_SBUF_ISO 0 and the PMA is exactly full at single-buffered
 *     192 B — see the PMA arithmetic in audio_probe.h)
 *
 * Refill strategy is the question under test. TinyUSB's .xfer_isr hook runs
 * in dcd interrupt context, which is what board B's vendored rp2040 patch
 * gave it (drift16). If isr_count climbs at ~1000/s the hook works and M5
 * keeps this shape; if it stays at 0 while cb_count climbs, M5 refills from
 * xfer_cb in task context and eats the frame slip.
 */
#include <stdio.h>
#include <string.h>
#include "tusb.h"
#include "class/audio/audio.h"
#include "device/usbd_pvt.h"
#include "usb_descriptors.h"
#include "audio_probe.h"

static audio_probe_diag_t g_diag;

/* 192 B covers the largest packet in the 176/180 cadence with room to spare
 * (AUDIO_MAX_PACKET_SIZE). Zero-filled once: the probe streams silence. */
static uint8_t g_pkt_buf[AUDIO_MAX_PACKET_SIZE] TU_ATTR_ALIGNED(4);

static uint8_t  g_pkt_idx;      /* 0..9 within the 10-packet cadence cycle */
static bool     g_streaming;
/* PMA is allocated ONCE per bus reset, not once per SET_INTERFACE.
 *
 * dcd_pma_alloc() bump-allocates from ep_buf_ptr, and ep_buf_ptr is rewound
 * only by handle_bus_reset() -- never by SET_INTERFACE. Our budget is exactly
 * 512 B (64 BTABLE + 2x64 EP0 + 64 HID OUT + 64 HID IN + 192 ISO), so a second
 * allocation in the same session runs off the end: dcd_pma_alloc returns
 * 0xFFFF, dcd_edpt_iso_alloc writes that into the BTABLE and STILL RETURNS
 * TRUE. Proven on the bench 2026-11-27 -- first alt=1 gave slot 4 addr 0x0140
 * (correct), the second gave 0xFFFF with assert=1, and the host captured
 * garbage because the SIE was reading outside the PMA.
 *
 * Board B carries the same flag (audio_stream.c:47) for the same reason. The
 * reset callback clears it because configuration_reset() runs before every
 * SET_CONFIG and on bus reset, and both rewind the allocator. */
static bool     g_iso_allocated;
static uint8_t const *g_ac_desc;    /* AC interface start in the config desc  */
static uint16_t g_desc_len;         /* bytes owned by AC + AS (both alts)     */

/* kernel/ipod_audio.c cadence: 44100 Hz stereo S16LE averages 176.4 B/ms, so
 * nine 176-byte packets plus one 180-byte packet per 10 frames tracks the true
 * rate with no accumulating fractional remainder. Same rule as board B's
 * next_packet_len(). */
static uint16_t next_packet_len( void )
{
    uint16_t len = ( g_pkt_idx < 9 ) ? 176u : 180u;
    if( ++g_pkt_idx >= 10u ) g_pkt_idx = 0;
    return len;
}

static bool arm_packet( bool is_isr )
{
    uint16_t len = next_packet_len();
    g_diag.last_len = len;
    if( usbd_edpt_xfer( 0, EPNUM_AUDIO_IN, g_pkt_buf, len, is_isr ) )
    {
        g_diag.arm_ok++;
        return true;
    }
    g_diag.arm_fail++;
    return false;
}

/* --- class driver callbacks ------------------------------------------- */

static void probe_init( void )
{
    g_ac_desc   = NULL;
    g_desc_len  = 0;
    g_streaming = false;
    g_pkt_idx   = 0;
}

static void probe_reset( uint8_t rhport )
{
    (void)rhport;
    g_streaming = false;
    g_pkt_idx   = 0;
    /* The dcd wipes its own endpoint state and rewinds the PMA allocator on
     * bus reset / SET_CONFIG (handle_bus_reset), so the next alt=1 must
     * re-run iso_alloc. Board B learned this the hard way (audio_stream.c's
     * drift18 comment): keeping an "already allocated" flag across a reset
     * makes every later activation fail. */
    g_iso_allocated = false;
}

/* Claim the whole AC + AS block in one open(), the way board B's audiod_open
 * does. usbd's interface walk then skips past all of it, so the AS interface
 * is never offered to a driver separately — which also keeps the descriptor
 * walk from hitting a second interface whose alt-1 endpoint we would have to
 * special-case. */
static uint16_t probe_open( uint8_t rhport, tusb_desc_interface_t const *itf_desc, uint16_t max_len )
{
    (void)rhport;

    TU_VERIFY( TUSB_CLASS_AUDIO == itf_desc->bInterfaceClass, 0 );
    TU_VERIFY( AUDIO_SUBCLASS_CONTROL == itf_desc->bInterfaceSubClass, 0 );

    uint16_t len = tu_desc_len( itf_desc );
    uint8_t const *p = tu_desc_next( itf_desc );

    /* AC class-specific descriptors: header, input terminal, feature unit,
     * output terminal. Not needed at runtime. */
    while( len < max_len && tu_desc_type( p ) == TUSB_DESC_CS_INTERFACE )
    {
        len += tu_desc_len( p );
        p    = tu_desc_next( p );
    }

    /* AS alt 0 — idle, zero endpoints. */
    TU_VERIFY( len < max_len && tu_desc_type( p ) == TUSB_DESC_INTERFACE, 0 );
    len += tu_desc_len( p );
    p    = tu_desc_next( p );

    /* AS alt 1 — active, one ISO IN endpoint. */
    TU_VERIFY( len < max_len && tu_desc_type( p ) == TUSB_DESC_INTERFACE, 0 );
    len += tu_desc_len( p );
    p    = tu_desc_next( p );

    while( len < max_len && tu_desc_type( p ) == TUSB_DESC_CS_INTERFACE )
    {
        len += tu_desc_len( p );
        p    = tu_desc_next( p );
    }

    TU_VERIFY( len < max_len && tu_desc_type( p ) == TUSB_DESC_ENDPOINT, 0 );
    len += tu_desc_len( p );
    p    = tu_desc_next( p );

    if( len < max_len && tu_desc_type( p ) == TUSB_DESC_CS_ENDPOINT )
    {
        len += tu_desc_len( p );
    }

    g_ac_desc  = (uint8_t const *)itf_desc;
    g_desc_len = len;
    g_diag.open_len = len;

    printf( "[probe] open: AC+AS block claimed, %u bytes\r\n", (unsigned)len );
    return len;
}

static tusb_desc_interface_t const *find_as_alt( uint8_t itf, uint8_t alt )
{
    uint8_t const *p   = g_ac_desc;
    uint8_t const *end = g_ac_desc + g_desc_len;
    while( p < end )
    {
        if( tu_desc_type( p ) == TUSB_DESC_INTERFACE )
        {
            tusb_desc_interface_t const *d = (tusb_desc_interface_t const *)p;
            if( d->bInterfaceNumber == itf && d->bAlternateSetting == alt ) return d;
        }
        p = tu_desc_next( p );
    }
    return NULL;
}

static bool probe_set_interface( uint8_t rhport, tusb_control_request_t const *req )
{
    uint8_t itf = tu_u16_low( req->wIndex );
    uint8_t alt = tu_u16_low( req->wValue );

    printf( "[probe] SET_INTERFACE itf=%u alt=%u\r\n", (unsigned)itf, (unsigned)alt );

    if( itf != ITF_NUM_AUDIO_STREAM ) return false;

    g_streaming = false;

    if( alt == 1 )
    {
        g_diag.alt1_count++;

        tusb_desc_interface_t const *as_alt1 = find_as_alt( itf, 1 );
        if( !as_alt1 )
        {
            printf( "[probe] alt=1: AS alt-1 descriptor not found\r\n" );
            return false;
        }

        uint8_t const *p = tu_desc_next( as_alt1 );
        while( tu_desc_type( p ) == TUSB_DESC_CS_INTERFACE ) p = tu_desc_next( p );
        if( tu_desc_type( p ) != TUSB_DESC_ENDPOINT )
        {
            printf( "[probe] alt=1: endpoint descriptor not found (type=%u)\r\n",
                    (unsigned)tu_desc_type( p ) );
            return false;
        }
        tusb_desc_endpoint_t const *ep = (tusb_desc_endpoint_t const *)p;

        /* Q1: does 192 B fit the remaining PMA? Allocate once per bus reset:
         * see g_iso_allocated's comment — a repeat allocation overflows. */
        if( !g_iso_allocated )
        {
            if( !usbd_edpt_iso_alloc( 0, EPNUM_AUDIO_IN, AUDIO_MAX_PACKET_SIZE ) )
            {
                g_diag.alloc_fail++;
                printf( "[probe] usbd_edpt_iso_alloc FAILED (ep=0x%02x size=%u)\r\n",
                        (unsigned)EPNUM_AUDIO_IN, (unsigned)AUDIO_MAX_PACKET_SIZE );
                return false;
            }
            g_iso_allocated = true;
            g_diag.alloc_ok++;
        }

        if( !usbd_edpt_iso_activate( 0, ep ) )
        {
            g_diag.act_fail++;
            printf( "[probe] usbd_edpt_iso_activate FAILED (ep=0x%02x)\r\n",
                    (unsigned)ep->bEndpointAddress );
            return false;
        }
        g_diag.act_ok++;

        /* PMA PROBE: read back the BTABLE entry the dcd just wrote for this
         * endpoint, plus the first bytes of our source buffer.
         *
         * dcd_edpt_iso_alloc() ignores dcd_pma_alloc()'s return value: on
         * overflow that function returns 0xFFFF and the address is written
         * to the BTABLE anyway, while iso_alloc still returns true. So
         * alloc=1 proves nothing — the BTABLE address does. ep_buf_ptr is
         * only rewound on bus reset, so a second SET_INTERFACE alt=1 without
         * a reset allocates a second 192 B region.
         *
         * Expected on a healthy first allocation: addr in the 320..511 range
         * (after BTABLE 64 + EP0 128 + HID OUT 64 + HID IN 64), and buf all
         * zeros. addr=0xFFFF or a small value means the SIE is reading the
         * BTABLE / EP0 area instead of our buffer, which is exactly what a
         * host capture showing 0x8400/0x0100/0x00C0 words looks like. */
        {
            /* Dump the WHOLE BTABLE, not one guessed slot. dcd_ep_alloc hands
             * out slots in allocation order (EP0=0, HID OUT=1, HID IN=2,
             * ISO=3), so ep_idx is NOT the endpoint number — reading
             * ep16[epnum] reports the wrong endpoint's buffer.
             *
             * PMA is at APB1 + 0x6000 = 0x40006000; BTABLE sits at offset 0
             * (FSDEV_BTABLE_BASE 0). 8 entries x 8 bytes: {addr,count} for
             * buf 0 then {addr,count} for buf 1.
             *
             * What to look for: the ISO slot's addr should be 0x140 (after
             * BTABLE 64 + EP0 2x64 + HID 2x64) on the FIRST alt=1. On a
             * SECOND alt=1 without a bus reset, dcd_pma_alloc runs again from
             * an unwound-but-not-rewound ep_buf_ptr, so it either moves
             * (0x200) or overflows past 512 and returns 0xFFFF — which
             * iso_alloc writes into the BTABLE while still returning true.
             * addr=0xFFFF is the signature of that overflow. */
            volatile uint16_t *bt = (volatile uint16_t *)0x40006000u;
            printf( "[probe] BTABLE:" );
            for( int i = 0; i < 8; i++ )
            {
                printf( " %d=%04x/%04x/%04x/%04x",
                        i, bt[i*4+0], bt[i*4+1], bt[i*4+2], bt[i*4+3] );
            }
            printf( "\r\n" );
            g_diag.pma_addr = bt[3*4+0];
            g_diag.pma_cnt  = bt[3*4+1];

            extern volatile uint32_t diag_assert_count;
            printf( "[probe] PMA buf=%02x%02x%02x%02x%02x%02x%02x%02x assert=%lu\r\n",
                    g_pkt_buf[0], g_pkt_buf[1], g_pkt_buf[2], g_pkt_buf[3],
                    g_pkt_buf[4], g_pkt_buf[5], g_pkt_buf[6], g_pkt_buf[7],
                    (unsigned long)diag_assert_count );
        }

        g_pkt_idx   = 0;
        g_streaming = true;
        arm_packet( false );

        printf( "[probe] ISO IN active ep=0x%02x alloc=%lu act=%lu arm=%lu\r\n",
                (unsigned)EPNUM_AUDIO_IN,
                (unsigned long)g_diag.alloc_ok,
                (unsigned long)g_diag.act_ok,
                (unsigned long)g_diag.arm_ok );
    }
    else if( alt == 0 )
    {
        g_diag.alt0_count++;
        /* Nothing to close: usbd_edpt_close() is a no-op when
         * TUP_DCD_EDPT_ISO_ALLOC is defined (usbd.c:1902). Stopping the
         * refill is what actually ends the stream. */
    }
    else
    {
        return false;
    }

    /* Q2: the STATUS stage. Board B's audio_stream.c:506-521 documents that
     * returning true without this is what made every SET_INTERFACE time out
     * with -110 at the host. usbd.c only auto-ACKs when the class callback
     * returns false. */
    tud_control_status( rhport, req );
    return true;
}

static bool probe_control_xfer_cb( uint8_t rhport, uint8_t stage,
                                   tusb_control_request_t const *req )
{
    if( stage != CONTROL_STAGE_SETUP ) return true;

    if( req->bmRequestType_bit.type == TUSB_REQ_TYPE_STANDARD &&
        req->bRequest == TUSB_REQ_SET_INTERFACE )
    {
        return probe_set_interface( rhport, req );
    }

    if( req->bmRequestType_bit.type == TUSB_REQ_TYPE_STANDARD &&
        req->bRequest == TUSB_REQ_GET_INTERFACE )
    {
        uint8_t alt = 0;
        return tud_control_xfer( rhport, req, &alt, 1 );
    }

    if( req->bmRequestType_bit.type == TUSB_REQ_TYPE_CLASS )
    {
        /* UAC1 SET_CUR/GET_CUR/GET_MIN/GET_MAX/GET_RES. The probe never
         * varies rate/volume. The sampling-frequency GET_CUR on the endpoint
         * is answered honestly with 44100 Hz (same as board B) so a stricter
         * host does not give up on the readback. */
        static uint8_t scratch[4];
        tu_memclr( scratch, sizeof(scratch) );

        if( tu_edpt_dir( req->bmRequestType ) == TUSB_DIR_IN )
        {
            if( req->bmRequestType_bit.recipient == TUSB_REQ_RCPT_ENDPOINT &&
                req->wLength >= 3 )
            {
                scratch[0] = 0x44;   /* 44100 = 0x00AC44 */
                scratch[1] = 0xAC;
                scratch[2] = 0x00;
            }
            return tud_control_xfer( rhport, req, scratch,
                                     tu_min16( req->wLength, sizeof(scratch) ) );
        }

        /* SET_CUR carries 1-4 payload bytes; tud_control_status() alone would
         * skip the DATA stage and the host's data would land nowhere. */
        return tud_control_xfer( rhport, req, scratch,
                                 tu_min16( req->wLength, sizeof(scratch) ) );
    }

    return false;
}

/* Q3: does the ISR-context completion hook fire on this dcd? */
static bool probe_xfer_isr( uint8_t rhport, uint8_t ep_addr,
                            xfer_result_t result, uint32_t xferred_bytes )
{
    (void)rhport; (void)result; (void)xferred_bytes;
    if( ep_addr != EPNUM_AUDIO_IN ) return false;

    g_diag.isr_count++;
    if( g_streaming ) arm_packet( true );
    /* Return true: handled here, do not defer to xfer_cb(). */
    return true;
}

static bool probe_xfer_cb( uint8_t rhport, uint8_t ep_addr,
                           xfer_result_t result, uint32_t xferred_bytes )
{
    (void)rhport; (void)result; (void)xferred_bytes;
    if( ep_addr != EPNUM_AUDIO_IN ) return false;

    g_diag.cb_count++;
    /* Only reached if xfer_isr returned false or the port has no ISR hook.
     * Refilling here is the task-context fallback; it costs a frame slip
     * versus the ISR path, which is exactly what the probe is measuring. */
    if( g_streaming && g_diag.isr_count == 0u ) arm_packet( false );
    return true;
}

static const usbd_class_driver_t probe_driver = {
    .name            = "AUDIO-PROBE",
    .init            = probe_init,
    .deinit          = NULL,
    .reset           = probe_reset,
    .open            = probe_open,
    .control_xfer_cb = probe_control_xfer_cb,
    .xfer_cb         = probe_xfer_cb,
    .xfer_isr        = probe_xfer_isr,
    .sof             = NULL,
};

usbd_class_driver_t const *usbd_app_driver_get_cb( uint8_t *driver_count )
{
    *driver_count = 1;
    return &probe_driver;
}

void audio_probe_diag( audio_probe_diag_t *out )
{
    if( out ) *out = g_diag;
}
