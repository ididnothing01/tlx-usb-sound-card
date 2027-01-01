#ifndef IPOD_HID_TRANSPORT_H_
#define IPOD_HID_TRANSPORT_H_

// Raw HID interrupt IN/OUT transport for iAP frames - the TinyUSB-side
// equivalent of usb_gadget/all-in-one/daemon's ipod_daemon.c main loop.
// tud_hid_set_report_cb() feeds incoming reports through iap/hid_frame.c's
// decoder into iap/iap_dispatch.c; response packets are queued and sent one
// at a time via tud_hid_report(), serialized against
// tud_hid_report_complete_cb()/tud_hid_report_failed_cb() (see hid_transport.c
// for why - TinyUSB's rp2040/rp2350 dcd corrupts endpoint state if a new
// transfer is armed before the previous one completes).

// Initialize the iAP dispatcher state. Call once from main() before the
// tud_task() loop starts.
void hid_transport_init(void);

#endif // IPOD_HID_TRANSPORT_H_
