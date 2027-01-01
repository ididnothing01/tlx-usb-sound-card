/* audio_stream.c — UAC1 ISO IN driver for the car-facing port (J3).
 *
 * Port of board B's audio_stream.c, adapted to the CH32 USBD block. Registered
 * via usbd_app_driver_get_cb() exactly like the probe and stub before it.
 *
 * WHAT THE PROBE SETTLED (bench, 2026-11-27 — see commit ba9f800):
 *   - 192 B ISO fits the 512 B PMA (BTABLE slot 4 = 0x0140)
 *   - SET_INTERFACE alt=1 completes, provided tud_control_status() is called
 *   - .xfer_isr fires at ~1000/s, so refill happens in USB ISR context
 *
 * WHAT DOES NOT PORT FROM BOARD B:
 *   - drift15 hardware double buffering. fsdev_ch32.h pins FSDEV_USE_SBUF_ISO
 *     to 0 and the PMA is exactly full at single-buffered 192 B, so there is
 *     one buffer. A late refill costs a whole frame of silence; it cannot
 *     truncate an in-flight packet the way board B's single-buffer design
 *     could, because the SIE has already copied the packet out.
 *   - drift17 EOF-critical arm deferral. That guards an RP2040 erratum with
 *     no CH32 analogue.
 *   - drift16's vendored dcd patch. TinyUSB now exposes .xfer_isr directly.
 *
 * The 176/180 packet cadence is unchanged: 44100 Hz stereo S16LE averages
 * 176.4 B/ms, so nine 176-byte packets plus one 180-byte packet per 10 frames
 * tracks the true rate with no accumulating fractional remainder.
 */
#include <stdio.h>
#include <string.h>
#include "tusb.h"
#include "class/audio/audio.h"
#include "device/usbd_pvt.h"
#include "usb_descriptors.h"
#include "audio_stream.h"
#include "audio_source.h"
#include "ring.h"

static audio_stream_diag_t g_diag;

/* 192 B covers the largest packet in the 176/180 cadence with room to spare
 * (AUDIO_MAX_PACKET_SIZE). Filled by audio_source_fill() on every arm. */
static uint8_t g_pkt_buf[AUDIO_MAX_PACKET_SIZE] TU_ATTR_ALIGNED(4);

static uint8_t  g_pkt_idx;      /* 0..9 within the 10-packet cadence cycle */
static volatile bool g_streaming;   /* set from tud_task, read from the J1 ISR */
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

    /* Fill first, then arm. audio_source_fill() runs here in USB ISR context,
     * which is the single-context invariant board B's drift16 established:
     * next_packet_len() and the fill must never be called from two contexts or
     * adjacent packets get swapped. */
    audio_source_fill( g_pkt_buf, len );

    if( usbd_edpt_xfer( 0, EPNUM_AUDIO_IN, g_pkt_buf, len, is_isr ) )
    {
        g_diag.arm_ok++;
        return true;
    }
    g_diag.arm_fail++;
    return false;
}

/* --- class driver callbacks ------------------------------------------- */

static void stream_init( void )
{
    g_ac_desc   = NULL;
    g_desc_len  = 0;
    g_streaming = false;
    g_pkt_idx   = 0;
}

static void stream_reset( uint8_t rhport )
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
static uint16_t stream_open( uint8_t rhport, tusb_desc_interface_t const *itf_desc, uint16_t max_len )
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

    printf( "[audio] open: AC+AS block claimed, %u bytes\r\n", (unsigned)len );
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

static bool stream_set_interface( uint8_t rhport, tusb_control_request_t const *req )
{
    uint8_t itf = tu_u16_low( req->wIndex );
    uint8_t alt = tu_u16_low( req->wValue );

    printf( "[audio] SET_INTERFACE itf=%u alt=%u\r\n", (unsigned)itf, (unsigned)alt );

    if( itf != ITF_NUM_AUDIO_STREAM ) return false;

    g_streaming = false;

    if( alt == 1 )
    {
        g_diag.alt1_count++;

        tusb_desc_interface_t const *as_alt1 = find_as_alt( itf, 1 );
        if( !as_alt1 )
        {
            printf( "[audio] alt=1: AS alt-1 descriptor not found\r\n" );
            return false;
        }

        uint8_t const *p = tu_desc_next( as_alt1 );
        while( tu_desc_type( p ) == TUSB_DESC_CS_INTERFACE ) p = tu_desc_next( p );
        if( tu_desc_type( p ) != TUSB_DESC_ENDPOINT )
        {
            printf( "[audio] alt=1: endpoint descriptor not found (type=%u)\r\n",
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
                printf( "[audio] usbd_edpt_iso_alloc FAILED (ep=0x%02x size=%u)\r\n",
                        (unsigned)EPNUM_AUDIO_IN, (unsigned)AUDIO_MAX_PACKET_SIZE );
                return false;
            }
            g_iso_allocated = true;
            g_diag.alloc_ok++;
        }

        if( !usbd_edpt_iso_activate( 0, ep ) )
        {
            g_diag.act_fail++;
            printf( "[audio] usbd_edpt_iso_activate FAILED (ep=0x%02x)\r\n",
                    (unsigned)ep->bEndpointAddress );
            return false;
        }
        g_diag.act_ok++;

        /* Start the consumer at mid-ring before the first packet is armed,
         * so the first read does not take the overrun path and log a spurious
         * event (board B's audio_link_rx_prime rationale). */
        ring_prime();

        g_pkt_idx   = 0;
        g_streaming = true;
        arm_packet( false );

        printf( "[audio] ISO IN active ep=0x%02x alloc=%lu act=%lu arm=%lu\r\n",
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

static bool stream_control_xfer_cb( uint8_t rhport, uint8_t stage,
                                   tusb_control_request_t const *req )
{
    if( stage != CONTROL_STAGE_SETUP ) return true;

    if( req->bmRequestType_bit.type == TUSB_REQ_TYPE_STANDARD &&
        req->bRequest == TUSB_REQ_SET_INTERFACE )
    {
        return stream_set_interface( rhport, req );
    }

    if( req->bmRequestType_bit.type == TUSB_REQ_TYPE_STANDARD &&
        req->bRequest == TUSB_REQ_GET_INTERFACE )
    {
        uint8_t alt = 0;
        return tud_control_xfer( rhport, req, &alt, 1 );
    }

    if( req->bmRequestType_bit.type == TUSB_REQ_TYPE_CLASS )
    {
        /* UAC1 SET_CUR/GET_CUR/GET_MIN/GET_MAX/GET_RES. The driver never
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

/* Refill from USB ISR context. Board B needed a vendored dcd patch for this
 * (drift16); TinyUSB's .xfer_isr hook does the same job on fsdev, and the
 * probe measured it firing at ~1000/s. */
static bool stream_xfer_isr( uint8_t rhport, uint8_t ep_addr,
                            xfer_result_t result, uint32_t xferred_bytes )
{
    (void)rhport; (void)result; (void)xferred_bytes;
    if( ep_addr != EPNUM_AUDIO_IN ) return false;

    g_diag.isr_count++;
    if( g_streaming ) arm_packet( true );
    /* Return true: handled here, do not defer to xfer_cb(). */
    return true;
}

static bool stream_xfer_cb( uint8_t rhport, uint8_t ep_addr,
                           xfer_result_t result, uint32_t xferred_bytes )
{
    (void)rhport; (void)result; (void)xferred_bytes;
    if( ep_addr != EPNUM_AUDIO_IN ) return false;

    g_diag.cb_count++;
    /* Only reached if xfer_isr returned false or the port has no ISR hook.
     * Refilling here is the task-context fallback; it costs a frame slip
     * versus the ISR path, which is exactly what the probe measured. */
    if( g_streaming && g_diag.isr_count == 0u ) arm_packet( false );
    return true;
}

static const usbd_class_driver_t stream_driver = {
    .name            = "IPOD_AUDIO",
    .init            = stream_init,
    .deinit          = NULL,
    .reset           = stream_reset,
    .open            = stream_open,
    .control_xfer_cb = stream_control_xfer_cb,
    .xfer_cb         = stream_xfer_cb,
    .xfer_isr        = stream_xfer_isr,
    .sof             = NULL,
};

usbd_class_driver_t const *usbd_app_driver_get_cb( uint8_t *driver_count )
{
    *driver_count = 1;
    return &stream_driver;
}

void audio_stream_diag( audio_stream_diag_t *out )
{
    if( out ) *out = g_diag;
}

bool audio_stream_is_active( void )
{
    return g_streaming;
}
