/* Host-side only: lets TinyUSB's descriptor templates compile with gcc. */
#ifndef _TUSB_CONFIG_H_
#define _TUSB_CONFIG_H_
#define CFG_TUSB_MCU     OPT_MCU_NONE
#define CFG_TUSB_OS      OPT_OS_NONE
#define CFG_TUSB_DEBUG   0
#define CFG_TUD_ENABLED  1
#define CFG_TUD_AUDIO    1
#define CFG_TUD_HID      1
#endif
