/* audio_stub.c — minimal UAC1 class driver so the descriptor set enumerates.
 *
 * WHY THIS EXISTS: our iPod descriptor set declares three interfaces —
 * HID(0), AudioControl(1), AudioStreaming(2). TinyUSB's built-in audio class
 * driver is UAC2-shaped (CFG_TUD_AUDIO=0, board B did the same), so without a
 * driver the interface walk in usbd.c's process_set_config() finds nobody to
 * claim the audio interfaces, runs off the driver list, and hits
 *     TU_ASSERT(drv_id < TOTAL_DRIVER_COUNT)
 * which STALLs SET_CONFIG — the host reports `can't set config #1, error -32`
 * and enumeration never completes.
 *
 * Board B supplies a real driver here (audio_stream.c) that drives the
 * isochronous IN endpoint. This is the M4 stand-in: it claims the interfaces
 * and accepts the standard requests a host asks during enumeration, without
 * streaming. M5 replaces the bodies with the ISO IN implementation.
 */
#include "tusb.h"
#include "class/audio/audio.h"
#include "device/usbd_pvt.h"   /* usbd_class_driver_t is internal */
#include "usb_descriptors.h"

static uint8_t _audio_itf;   /* interface number claimed by the open() call */

static void audio_stub_init(void) { }
static bool audio_stub_deinit(void) { return true; }
static void audio_stub_reset(uint8_t rhport) { (void)rhport; }

/* Claim one AudioControl or AudioStreaming interface. Returns the number of
 * bytes consumed so usbd walks past this interface to the next one. */
static uint16_t audio_stub_open(uint8_t rhport, tusb_desc_interface_t const *desc_itf, uint16_t max_len)
{
    (void)rhport;

    TU_VERIFY(TUSB_CLASS_AUDIO == desc_itf->bInterfaceClass, 0);

    /* Walk the class-specific descriptors that follow this interface. For
     * AudioStreaming alt 1 there is also a standard ISO endpoint descriptor to
     * account for; M5 will open it. For now just consume the bytes so the
     * interface walk advances cleanly. */
    uint16_t len = (uint16_t)sizeof(tusb_desc_interface_t);
    uint8_t const *p   = (uint8_t const *)desc_itf + len;
    uint8_t const *end = (uint8_t const *)desc_itf + max_len;

    while (p < end && tu_desc_len(p) > 0)
    {
        uint8_t const type = tu_desc_type(p);
        if (type == TUSB_DESC_INTERFACE && len > sizeof(tusb_desc_interface_t)) break; /* next interface */
        len += tu_desc_len(p);
        p    = (uint8_t const *)desc_itf + len;
        if (len > max_len) { len = (uint16_t)sizeof(tusb_desc_interface_t); break; }
    }

    _audio_itf = desc_itf->bInterfaceNumber;
    return len;
}

static bool audio_stub_xfer_cb(uint8_t rhport, uint8_t ep_addr,
                               xfer_result_t result, uint32_t xferred_bytes)
{
    (void)rhport; (void)ep_addr; (void)result; (void)xferred_bytes;
    return true;
}

/* Standard + class requests during enumeration. Answering generously keeps the
 * host moving; M5 will implement the real GET_CUR/SET_CUR handling. */
static bool audio_stub_control_xfer_cb(uint8_t rhport, uint8_t stage,
                                       tusb_control_request_t const *request)
{
    if (stage != CONTROL_STAGE_SETUP) return true;

    if (request->bmRequestType_bit.type == TUSB_REQ_TYPE_STANDARD)
    {
        switch (request->bRequest)
        {
            case TUSB_REQ_GET_INTERFACE:
            {
                uint8_t alt = 0;
                return tud_control_xfer(rhport, request, &alt, 1);
            }
            case TUSB_REQ_SET_INTERFACE:
                return tud_control_status(rhport, request);
            default:
                break;
        }
    }

    /* Class-specific (UAC1) request: ACK with zeros rather than STALL. */
    if (request->wLength)
    {
        static uint8_t scratch[32];
        uint16_t n = tu_min16(request->wLength, sizeof(scratch));
        for (uint16_t i = 0; i < n; i++) scratch[i] = 0;
        return tud_control_xfer(rhport, request, scratch, n);
    }
    return tud_control_status(rhport, request);
}

static const usbd_class_driver_t audio_stub_driver = {
    .name             = "AUDIO-STUB",
    .init             = audio_stub_init,
    .deinit           = audio_stub_deinit,
    .reset            = audio_stub_reset,
    .open             = audio_stub_open,
    .control_xfer_cb  = audio_stub_control_xfer_cb,
    .xfer_cb          = audio_stub_xfer_cb,
    .sof              = NULL,
};

usbd_class_driver_t const *usbd_app_driver_get_cb(uint8_t *driver_count)
{
    *driver_count = 1;
    return &audio_stub_driver;
}