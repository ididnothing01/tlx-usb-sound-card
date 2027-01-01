#include <stdio.h>
#include <string.h>
#include "tusb.h"
#include "hid_transport.h"
#include "hid_frame.h"
#include "iap_dispatch.h"
#include "playback_state.h"

// TinyUSB-side equivalent of usb_gadget/all-in-one/daemon's ipod_daemon.c:
// that daemon read one HID report at a time from /dev/iap0, pushed it
// through hid_decoder_push(), and dispatched complete frames via
// iap_dispatch_frame() - see ipod_daemon.c:124-144. Here the same push/
// dispatch happens inside tud_hid_set_report_cb(), which TinyUSB already
// calls from tud_task() in main.c's loop - no separate read thread needed.

static iap_dispatch_t g_dispatch;
static hid_decoder_t  g_decoder;

// TinyUSB's rp2040/rp2350 dcd is not safe to re-arm the interrupt IN
// endpoint while a previous tud_hid_report() transfer is still in flight -
// doing so corrupts the endpoint's buffer-control state (observed as
// `assertion "buf_ctrl & USB_BUF_CTRL_FULL" failed ... sync_ep_buffer`,
// followed by a hard reset). The Linux kernel gadget this protocol code was
// validated against avoids this by queuing and waiting for each transfer's
// completion before sending the next (see ipod_daemon.c:16-22); TinyUSB
// doesn't do that for us, so this queue serializes sends: only one report is
// ever handed to tud_hid_report() at a time, and the next queued report is
// sent from tud_hid_report_complete_cb()/tud_hid_report_failed_cb().
//
// Sized for the largest frame observed in the reference trace (the ~498-byte
// auth cert chunk, split across report ID 0x04's 62-byte payload cap ->
// ~9 reports); 16 gives headroom without a dynamic allocator.
#define HID_TX_QUEUE_LEN 16

typedef struct {
  uint8_t data[1 + CFG_TUD_HID_EP_BUFSIZE];
  uint8_t len;
} hid_tx_item_t;

static hid_tx_item_t g_tx_queue[HID_TX_QUEUE_LEN];
static uint8_t       g_tx_head = 0, g_tx_tail = 0;
static bool          g_tx_busy = false;

static bool tx_queue_push(const uint8_t *raw, size_t len) {
  uint8_t next = (uint8_t) ((g_tx_tail + 1) % HID_TX_QUEUE_LEN);
  if (next == g_tx_head) {
    printf("[err] hid tx queue full, dropping report\n");
    return false;
  }
  memcpy(g_tx_queue[g_tx_tail].data, raw, len);
  g_tx_queue[g_tx_tail].len = (uint8_t) len;
  g_tx_tail = next;
  return true;
}

// Send the next queued report if the endpoint is free. Called both after
// enqueueing a new report and from the TinyUSB completion/failure callbacks.
static void tx_queue_pump(void) {
  if (g_tx_busy || g_tx_head == g_tx_tail) return;

  hid_tx_item_t *item = &g_tx_queue[g_tx_head];
  g_tx_head = (uint8_t) ((g_tx_head + 1) % HID_TX_QUEUE_LEN);

  g_tx_busy = true;
  // item->data[0] is the HID report ID; tud_hid_report() prepends it itself.
  if (!tud_hid_report(item->data[0], item->data + 1, (uint16_t) (item->len - 1))) {
    // Endpoint wasn't ready to accept it (e.g. not yet mounted) - no
    // completion callback will fire for this one, so don't leave g_tx_busy
    // stuck forever.
    g_tx_busy = false;
  }
}

// iap_dispatch's send_fn: HID-encode one iAP packet into report(s) and
// enqueue each one for the interrupt IN endpoint. Mirrors ipod_daemon.c's
// send_packet()/write_report() (ipod_daemon.c:47-74), swapping write(fd,...)
// for the queued hid_transport_send() path below.
static int write_report(const uint8_t *raw, size_t raw_len, void *ctx) {
  (void) ctx;
  tx_queue_push(raw, raw_len);
  tx_queue_pump();
  return 0;
}

static void send_packet(const uint8_t *packet, size_t len, void *ctx) {
  (void) ctx;
  int rc = hid_encode_frame(packet, len, write_report, NULL);
  if (rc != 0) {
    printf("[err] hid_encode_frame failed: %d\n", rc);
  }
}

void hid_transport_init(void) {
  iap_dispatch_init(&g_dispatch, send_packet, NULL);
  playback_state_init();
  hid_decoder_init(&g_decoder);
}

// Invoked when the previous tud_hid_report() transfer has actually completed
// on the wire - safe to arm the next queued report now.
void tud_hid_report_complete_cb(uint8_t instance, uint8_t const *report, uint16_t len) {
  (void) instance;
  (void) report;
  (void) len;
  g_tx_busy = false;
  tx_queue_pump();
}

// A transfer failed (e.g. the head unit stopped polling mid-frame) - don't
// leave the queue stuck waiting for a completion that will never arrive.
void tud_hid_report_failed_cb(uint8_t instance, hid_report_type_t report_type,
                               uint8_t const *report, uint16_t xferred_bytes) {
  (void) instance;
  (void) report_type;
  (void) report;
  (void) xferred_bytes;
  g_tx_busy = false;
  tx_queue_pump();
}

// Invoked when the head unit writes an iAP frame. This is the CAR's path, and
// it is an EP0 SET_REPORT control transfer, not the interrupt OUT endpoint.
//
// The reference is the Linux gadget this project was ported from
// (ipod-gadget/gadget/ipod_hid.c): it declares only an IN endpoint
// (usb_ep_autoconfig on USB_DIR_IN) and receives every command through
//
//     case HID_REQ_SET_REPORT:
//         req->complete = ipod_hid_recv_complete;   // queued on ep0
//
// On the kernel, req->buf for that transfer carries the report INCLUDING its
// report-ID byte, which is exactly what hid_decoder_push() wants (raw[0] ==
// id; ported from usb_gadget - see ipod_daemon.c:139-143).
//
// TinyUSB's EP0 SET_REPORT path differs: it strips the ID byte out of the
// buffer and passes it separately as report_id (hid_device.c:326-331),
//
//     if ((report_id != INVALID) && (report_len > 1) && (report_id == report_buf[0])) {
//       report_buf++; report_len--;
//     }
//
// so re-prepending it here reconstructs the same layout the kernel had
// natively. That is what this function did originally, and it is correct.
//
// WARNING: do NOT "simplify" this to pass `buffer` straight through by
// reasoning from the interrupt-OUT path in hid_device.c:400, which hardcodes
// report_id=0 and leaves the ID in the buffer. That path is used by a PC-side
// emulator, NOT by a car, and applying its convention here makes every real
// EP0 frame decode as report id 0x00 ("unknown report id 0x00") - i.e. it
// breaks the car's entire iAP handshake, silently. The two paths genuinely
// differ; this board must handle the EP0 one.
void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type,
                            uint8_t const *buffer, uint16_t bufsize) {
  (void) instance;
  (void) report_type;

  static uint8_t raw[1 + CFG_TUD_HID_EP_BUFSIZE];
  if (bufsize > sizeof(raw) - 1) {
    printf("[wrn] hid rx too large: %u bytes\n", bufsize);
    return;
  }
  raw[0] = report_id;
  memcpy(&raw[1], buffer, bufsize);

  if (hid_decoder_push(&g_decoder, raw, (size_t) bufsize + 1)) {
    iap_dispatch_frame(&g_dispatch, g_decoder.buf, g_decoder.len);
  }
}

// GET_REPORT over EP0 is a read, not the path commands arrive on - commands
// come in the other direction, as SET_REPORT writes (see
// tud_hid_set_report_cb above). ipod_hid.c (ipod_hid_setup(), case
// HID_REQ_GET_REPORT) always answers with w_length zero bytes rather than
// stalling. Returning 0 here makes TinyUSB's TU_ASSERT(xferlen > 0) fail and
// STALL the request - match the reference driver's never-stall behavior
// instead.
uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type,
                                 uint8_t *buffer, uint16_t reqlen) {
  (void) instance;
  (void) report_id;
  (void) report_type;
  memset(buffer, 0x00, reqlen);
  return reqlen;
}

// Apple accessory vendor control request 0x40, seen on EP0 outside the
// HID/Audio class requests. ipod_hid.c explicitly claims and ACKs this
// (ipod_hid_req_match() + ipod_hid_setup() case 0x40) rather than letting it
// stall - its exact purpose isn't documented upstream, but it reads like
// part of Apple's accessory identify/auth handshake that can precede or
// accompany the iAP-over-HID exchange. Any TUSB_REQ_TYPE_VENDOR request is
// routed here regardless of recipient (usbd.c's process_control_request()
// checks vendor type first, before interface/class dispatch); the default
// weak tud_vendor_control_xfer_cb() just stalls, so without this override a
// real head unit's identify sequence could be rejected before iAP even
// starts.
bool tud_vendor_control_xfer_cb(uint8_t rhport, uint8_t stage, tusb_control_request_t const *request) {
  if (stage != CONTROL_STAGE_SETUP) return true;

  if (request->bRequest == 0x40) {
    if (request->wLength == 0) {
      return tud_control_status(rhport, request);
    }
    static uint8_t scratch[64];
    memset(scratch, 0x00, sizeof(scratch));
    return tud_control_xfer(rhport, request, scratch, tu_min16(request->wLength, sizeof(scratch)));
  }

  return false;
}
