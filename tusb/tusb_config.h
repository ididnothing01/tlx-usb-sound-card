/* tusb_config.h — TinyUSB configuration for the CH32V203C8T6 bridge.
 *
 * J3 = USBD block (PA11/PA12) driven by TinyUSB's stm32_fsdev dcd via the
 * CH32V20X glue (fsdev_ch32.h): regs at 0x40005C00, PMA at 0x40006000,
 * IRQs 35/36/58. J1 (USBFS, PB6/PB7) stays on the vendor WCH stack as the
 * debug CDC port — the two blocks/symbol namespaces are disjoint.
 *
 * M4 (iAP): HID carries the raw iAP byte stream over a vendor-defined report
 * map (see tusb/descriptors.c) — not standard HID usages. The UAC1 audio
 * interfaces are in the descriptors but dormant (alt 0) until M5.
 * CFG_TUD_AUDIO stays 0: like board B, audio will be driven by a custom
 * class driver (usbd_app_driver_get_cb), because TinyUSB's built-in audio
 * class is UAC2-shaped and the head unit expects UAC1.
 *
 * Must define CFG_TUSB_MCU before including any tinyusb header.
 */
#ifndef _TUSB_CONFIG_H_
#define _TUSB_CONFIG_H_

#ifdef __cplusplus
extern "C" {
#endif

//--------------------------------------------------------------------
// COMMON CONFIGURATION
//--------------------------------------------------------------------

#define CFG_TUSB_MCU             OPT_MCU_CH32V20X
#define CFG_TUSB_OS              OPT_OS_NONE
#define CFG_TUSB_DEBUG           0

#define CFG_TUD_ENABLED          1
#define CFG_TUD_MAX_SPEED        OPT_MODE_FULL_SPEED
#define CFG_TUSB_RHPORT0_MODE   (OPT_MODE_DEVICE | OPT_MODE_FULL_SPEED)

#ifndef CFG_TUD_ENDPOINT0_SIZE
#define CFG_TUD_ENDPOINT0_SIZE   64
#endif

#define CFG_TUSB_MEM_SECTION
#define CFG_TUSB_MEM_ALIGN       __attribute__((aligned(4)))

/* TinyUSB's TU_BREAKPOINT() compiles to `ebreak` on RISC-V, and our startup
 * routes Breakpoint to a handler that records the fault then spins — so any
 * TU_ASSERT/TU_VERIFY failure inside the USB ISR halts the CPU silently and
 * the main loop never runs again. Route it to our own function instead, which
 * records it and RETURNS, so a failed assert is survivable and visible. */
#define CFG_TUSB_DEBUG_BREAKPOINT  bridge_tusb_breakpoint
extern void bridge_tusb_breakpoint(void);

//--------------------------------------------------------------------
// DEVICE CLASS CONFIGURATION
//--------------------------------------------------------------------

#define CFG_TUD_HID              1
#define CFG_TUD_CDC              0
#define CFG_TUD_MSC              0
#define CFG_TUD_MIDI             0
#define CFG_TUD_AUDIO            0
#define CFG_TUD_VENDOR           0

/* Largest HID report: 63 bytes payload + 1 report-ID byte (report map
 * IDs 0x04/0x09 in tusb/descriptors.c). */
#define CFG_TUD_HID_EP_BUFSIZE   64

/* NOTE for M5: fsdev_ch32.h hard-defines FSDEV_USE_SBUF_ISO to 0 —
 * single-buffered ISO, which R3 says is unavoidable on this chip anyway
 * (2x180B > 512B PMA). Board B also drives ISO via a custom driver at the
 * usbd/dcd level, not the audio class. */

#ifdef __cplusplus
}
#endif

#endif /* _TUSB_CONFIG_H_ */
