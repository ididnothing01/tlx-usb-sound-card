#ifndef IPOD_USB_DESCRIPTORS_H_
#define IPOD_USB_DESCRIPTORS_H_

#include <stdint.h>

// Hardcoded interface numbers (see USB_DESCRIPTOR.md - the head unit
// requires this exact order, unlike vanilla ipod-gadget's audio=0/1,HID=2).
#define ITF_NUM_HID       0
#define ITF_NUM_AUDIO_CTRL 1
#define ITF_NUM_AUDIO_STREAM 2
#define ITF_NUM_TOTAL     3

// Endpoint addresses (direction bit set via 0x80 for IN).
#define EPNUM_HID_IN   0x81
#define EPNUM_HID_OUT  0x01
#define EPNUM_AUDIO_IN 0x82

#define AUDIO_SAMPLE_RATE 44100u
#define AUDIO_SAMPLE_BYTES 2u   // 16-bit
#define AUDIO_CHANNELS     2u
#define AUDIO_MAX_PACKET_SIZE 192u

// 108-byte vendor-defined report map carrying raw iAP frames - byte-for-byte
// copy of the full-speed report descriptor in
// usb_gadget/all-in-one/kernel/ipod.h:300-309 (the head unit's HID pipe
// speaks this, not standard HID usages).
extern uint8_t const ipod_hid_report_desc[108];

uint8_t const *tud_descriptor_device_cb(void);
uint8_t const *tud_hid_descriptor_report_cb(uint8_t itf);
uint8_t const *tud_descriptor_configuration_cb(uint8_t index);
uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid);

#endif // IPOD_USB_DESCRIPTORS_H_
