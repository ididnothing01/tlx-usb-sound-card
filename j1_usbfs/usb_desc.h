/********************************** (C) COPYRIGHT *******************************
 * File Name          : usb_desc.h
 * Description        : J1 (USBFS) descriptors — phone-facing side of the bridge.
 *
 *   J1 presents a UAC2 ASYNCHRONOUS SPEAKER + consumer-control HID, the same
 *   device class board A (firmware_tinyusb/src/usb_descriptors.c) presented to
 *   the phone. That shape is proven against the phone; this port keeps every
 *   descriptor field identical except the endpoint numbers, because on the
 *   CH32 USBFS block only EP3 can hold a packet larger than 64 bytes.
 *
 *   ISO OUT audio   EP3 0x03  (board A used 0x01) — 180 B max = 45 stereo frames
 *   feedback ISO IN EP4 0x84  4 B (3 B for macOS on full speed)
 *   HID consumer    EP2 0x82  16 B, every 5 ms
 *
 * The byte arrays in usb_desc.c are GENERATED from TinyUSB's own descriptor
 * templates by ../tools/gen/gen.c — do not hand-edit them. See that file for
 * the template parameters and the build command.
 *******************************************************************************/

#ifndef USER_USB_DESC_H_
#define USER_USB_DESC_H_

#include <stdint.h>

/******************************************************************************/
/* usb device info define — same VID/PID as board A */
#define DEF_USB_VID                  0xCAFE
#define DEF_USB_PID                  0x4001
#define DEF_IC_PRG_VER               0x01

/******************************************************************************/
/* usb device endpoint size define */
#define DEF_USBD_UEP0_SIZE           64     /* control endpoint */

/* EP1 IN: isochronous feedback. Only 4 bytes go on the wire. */
#define DEF_USBD_ENDP1_SIZE          64
/* EP2 IN: interrupt, HID consumer report (2 bytes). */
#define DEF_USBD_ENDP2_SIZE          64
/* EP3 OUT: isochronous audio. wMaxPacketSize is 180; the SIE DMAs whatever
 * arrives at UEP3_DMA with no length limit of its own, so this buffer must be
 * at least the largest packet the host may legally send. Hosts cap ISO OUT at
 * wMaxPacketSize, so 192 leaves slack without wasting RAM on the 1023 the
 * hardware could take. */
#define DEF_USBD_ENDP3_SIZE          192
#define DEF_USBD_FS_ISO_PACK_SIZE    1023   /* usb fs device max iso pack size */

/******************************************************************************/
/* interfaces and endpoints */
#if HID_ONLY
/* HID-only test build: no audio function is presented; the HID interface is
 * interface 0 (the audio ITF_* defines are unused by the descriptors). */
#define ITF_NUM_HID                  0
#define ITF_NUM_TOTAL                1
#else
#define ITF_NUM_AUDIO_CTRL           0
#define ITF_NUM_AUDIO_STREAM         1
#define ITF_NUM_HID                  2
#define ITF_NUM_TOTAL                3
#endif

#define EPNUM_AUDIO_OUT              0x03
#define EPNUM_AUDIO_FB               0x84
#define EPNUM_HID                    0x82

#define AUDIO_SAMPLE_RATE            44100u
/* 45 stereo frames x 4 bytes. The host sends 44 frames (176 B) or 45 (180 B)
 * per 1 ms frame, averaging 44.1 — the fractional part is the whole reason the
 * feedback endpoint exists. */
#define AUDIO_MAX_PACKET_SIZE        180u

/* UAC2 entity IDs, as board A / TinyUSB's speaker template number them */
#define UAC2_ENTITY_INPUT_TERMINAL   0x01
#define UAC2_ENTITY_FEATURE_UNIT     0x02
#define UAC2_ENTITY_OUTPUT_TERMINAL  0x03
#define UAC2_ENTITY_CLOCK            0x04

/* USB_DESCR_TYP_BOS (0x0F) is already defined by the SDK header */
#define USB_DESCR_TYP_DEVICE_CAP     0x10
#define DEF_STRING_DESC_AUDIO        4
#define DEF_STRING_DESC_HID          5

/******************************************************************************/
/* usb device Descriptor length */
#if HID_ONLY
#define DEF_USBD_CONFIG_DESC_LEN     34u    /* HID-only config: 9+9+9+7 */
#else
#define DEF_USBD_CONFIG_DESC_LEN     177u   /* asserted against sizeof() in usb_desc.c */
#endif
#define DEF_USBD_DEVICE_DESC_LEN     ((uint8_t)MyDevDescr[0])
#define DEF_USBD_BOS_DESC_LEN        ((uint16_t)MyBOSDescr[0])
/* wDescriptorLength in the HID descriptor; asserted against sizeof() in usb_desc.c */
#define DEF_USBD_HID_REPORT_DESC_LEN 23u
#define DEF_USBD_LANG_DESC_LEN       ((uint16_t)MyLangDescr[0])
#define DEF_USBD_MANU_DESC_LEN       ((uint16_t)MyManuInfo[0])
#define DEF_USBD_PROD_DESC_LEN       ((uint16_t)MyProdInfo[0])
#define DEF_USBD_AUDIO_ITF_DESC_LEN  ((uint16_t)MyAudioItfInfo[0])
#define DEF_USBD_HID_ITF_DESC_LEN    ((uint16_t)MyHidItfInfo[0])

/******************************************************************************/
/* external variables */
extern const uint8_t MyDevDescr[ ];
extern const uint8_t MyCfgDescr[ ];       /* 4-byte feedback (default)      */
extern const uint8_t MyCfgDescrFb3[ ];    /* 3-byte feedback (macOS on FS)  */
extern const uint8_t MyBOSDescr[ ];
extern const uint8_t MyHidReportDescr[ ];
extern const uint8_t MyLangDescr[ ];
extern const uint8_t MyManuInfo[ ];
extern const uint8_t MyProdInfo[ ];
extern const uint8_t MyAudioItfInfo[ ];
extern const uint8_t MyHidItfInfo[ ];

#endif /* USER_USB_DESC_H_ */
