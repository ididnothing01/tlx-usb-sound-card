/* Generates J1's descriptor byte arrays from TinyUSB's own templates.
 * Parameters mirror board A (firmware_tinyusb/src/usb_descriptors.c), which
 * is proven against the phone; only the endpoint numbers differ, because on
 * the CH32 USBFS block only EP3 can hold a >64-byte packet.
 *
 * Build and run (from this directory), which rewrites usb_desc.c:
 *   gcc -std=gnu11 -I. -I../../../tinyusb/src -o /tmp/gen gen.c && \
 *       /tmp/gen > ../../j1_usbfs/usb_desc.c
 * tusb_config.h here is host-only: it lets TinyUSB's headers compile with gcc. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "tusb.h"

#define ITF_AC          0
#define ITF_AS          1
#define ITF_HID         2
#define EP_AUDIO_OUT    0x03
#define EP_AUDIO_FB     0x81
#define EP_HID          0x82
#define EP_AUDIO_OUT_SZ 180     /* 45 stereo frames x 4 bytes */
#define EP_HID_SZ       16

#define FU_CTRL (AUDIO20_CTRL_RW << AUDIO20_FEATURE_UNIT_CTRL_MUTE_POS | \
                 AUDIO20_CTRL_RW << AUDIO20_FEATURE_UNIT_CTRL_VOLUME_POS)
#define TOT_AC  (TUD_AUDIO20_DESC_CLK_SRC_LEN + TUD_AUDIO20_DESC_INPUT_TERM_LEN + \
                 TUD_AUDIO20_DESC_OUTPUT_TERM_LEN + TUD_AUDIO20_DESC_FEATURE_UNIT_LEN(2))

#define UAC2_PART(fbsz) \
  TUD_AUDIO20_DESC_IAD(ITF_AC, 0x02, 0x00), \
  TUD_AUDIO20_DESC_STD_AC(ITF_AC, 0x00, 4), \
  TUD_AUDIO20_DESC_CS_AC(0x0200, AUDIO20_FUNC_DESKTOP_SPEAKER, TOT_AC, AUDIO20_CS_AS_INTERFACE_CTRL_LATENCY_POS), \
  TUD_AUDIO20_DESC_CLK_SRC(0x04, AUDIO20_CLOCK_SOURCE_ATT_INT_PRO_CLK, (AUDIO20_CTRL_RW << AUDIO20_CLOCK_SOURCE_CTRL_CLK_FRQ_POS), 0x01, 0x00), \
  TUD_AUDIO20_DESC_INPUT_TERM(0x01, AUDIO_TERM_TYPE_USB_STREAMING, 0x00, 0x04, 0x02, AUDIO20_CHANNEL_CONFIG_NON_PREDEFINED, 0x00, 0, 0x00), \
  TUD_AUDIO20_DESC_OUTPUT_TERM(0x03, AUDIO_TERM_TYPE_OUT_DESKTOP_SPEAKER, 0x01, 0x02, 0x04, 0x0000, 0x00), \
  TUD_AUDIO20_DESC_FEATURE_UNIT(0x02, 0x01, 0x00, FU_CTRL, FU_CTRL, FU_CTRL), \
  TUD_AUDIO20_DESC_STD_AS_INT(ITF_AS, 0x00, 0x00, 0x00), \
  TUD_AUDIO20_DESC_STD_AS_INT(ITF_AS, 0x01, 0x02, 0x00), \
  TUD_AUDIO20_DESC_CS_AS_INT(0x01, AUDIO20_CTRL_NONE, AUDIO20_FORMAT_TYPE_I, AUDIO20_DATA_FORMAT_TYPE_I_PCM, 0x02, AUDIO20_CHANNEL_CONFIG_NON_PREDEFINED, 0x00), \
  TUD_AUDIO20_DESC_TYPE_I_FORMAT(2, 16), \
  TUD_AUDIO20_DESC_STD_AS_ISO_EP(EP_AUDIO_OUT, (uint8_t)(TUSB_XFER_ISOCHRONOUS | TUSB_ISO_EP_ATT_ASYNCHRONOUS | TUSB_ISO_EP_ATT_DATA), EP_AUDIO_OUT_SZ, 1), \
  TUD_AUDIO20_DESC_CS_AS_ISO_EP(AUDIO20_CS_AS_ISO_DATA_EP_ATT_NON_MAX_PACKETS_OK, AUDIO20_CTRL_NONE, AUDIO20_CS_AS_ISO_DATA_EP_LOCK_DELAY_UNIT_MILLISEC, 0x0001), \
  TUD_AUDIO20_DESC_STD_AS_ISO_FB_EP(EP_AUDIO_FB, fbsz, 1)

uint8_t const desc_hid_report[] = { TUD_HID_REPORT_DESC_CONSUMER() };

/* One more Feature Unit channel = 4 more bytes of bmaControls. */
#define CFG_LEN (TUD_CONFIG_DESC_LEN + TUD_AUDIO20_SPEAKER_MONO_FB_DESC_LEN + 4 + TUD_HID_DESC_LEN)
uint8_t const cfg4[] = {
  TUD_CONFIG_DESCRIPTOR(1, 3, 0, CFG_LEN, 0x00, 100),
  UAC2_PART(4),
  TUD_HID_DESCRIPTOR(ITF_HID, 5, HID_ITF_PROTOCOL_NONE, sizeof(desc_hid_report), EP_HID, EP_HID_SZ, 5),
};
uint8_t const cfg3[] = {
  TUD_CONFIG_DESCRIPTOR(1, 3, 0, CFG_LEN, 0x00, 100),
  UAC2_PART(3),
  TUD_HID_DESCRIPTOR(ITF_HID, 5, HID_ITF_PROTOCOL_NONE, sizeof(desc_hid_report), EP_HID, EP_HID_SZ, 5),
};
/* The declared wTotalLength must equal what is actually shipped. */
_Static_assert(sizeof cfg4 == CFG_LEN, "cfg4 size != CFG_LEN");
_Static_assert(sizeof cfg3 == CFG_LEN, "cfg3 size != CFG_LEN");
uint8_t const bos[] = {
  TUD_BOS_DESCRIPTOR(TUD_BOS_DESC_LEN + 7, 1),
  0x07, TUSB_DESC_DEVICE_CAPABILITY, DEVICE_CAPABILITY_USB20_EXTENSION, 0x00, 0x00, 0x00, 0x00
};

/* Mirrors board A: bcdUSB 2.01, VID 0xCAFE PID 0x4001, serial present.
 *
 * bDeviceClass/SubClass/Protocol MUST be EF/02/01 (Miscellaneous, Common,
 * Interface Association). The first version of this file had 02/02/01 --
 * Communications, ACM -- which is what a CDC device claims. The Pi bound it
 * anyway because the IAD is present, but a device that says "Communications"
 * and then offers audio interfaces is malformed, and phones are less
 * forgiving than Linux. */
uint8_t const dev[] = {
  0x12, 0x01, 0x01, 0x02, 0xEF, 0x02, 0x01, 64, 0xFE, 0xCA, 0x01, 0x40, 0x00, 0x01, 1, 2, 3, 1
};
uint8_t const str_lang[] = { 0x04, 0x03, 0x09, 0x04 };

static const char *file_header =
    "/* usb_desc.c -- J1 (USBFS) descriptors for the phone-facing side.\n"
    " *\n"
    " * GENERATED FILE -- do not hand-edit. Regenerate with:\n"
    " *     cd bridge/tools/gen; see the command in the comment at the top of this file\n"
    " *\n"
    " * The arrays come from TinyUSB's own descriptor templates, with the\n"
    " * parameters board A used (see gen.c). Only the endpoint numbers differ\n"
    " * from board A: on the CH32 USBFS block only EP3 can hold a >64-byte\n"
    " * packet, so the isochronous OUT moved from 0x01 to 0x03 and the feedback\n"
    " * and HID endpoints to 0x81 / 0x82.\n"
    " */\n"
    "#include \"usb_desc.h\"\n\n";

static void dump_str(const char *name, const char *ascii) {
  size_t n = strlen(ascii);
  printf("const uint8_t %s[] = { 0x%02zX, 0x03, ", name, 2 * n + 2);
  for (size_t i = 0; i < n; i++) printf("'%c', 0, ", ascii[i]);
  printf("};\n");
}
static void dump(const char *name, const uint8_t *p, unsigned n) {
  printf("const uint8_t %s[] = {\n", name);
  for (unsigned i = 0; i < n; i++) printf("    0x%02X,%s", p[i], (i % 12 == 11 || i == n - 1) ? "\n" : " ");
  printf("};\n");
}
int main(void) {
  /* Refuse to emit anything if the declared length disagrees with the bytes. */
  unsigned declared = cfg4[2] | (cfg4[3] << 8);
  if (declared != sizeof cfg4 || sizeof cfg3 != sizeof cfg4) {
    fprintf(stderr, "LENGTH MISMATCH: declared %u, sizeof cfg4 %zu, sizeof cfg3 %zu\n",
            declared, sizeof cfg4, sizeof cfg3);
    return 1;
  }
  fputs(file_header, stdout);
  dump_str("MyManuInfo", "Waveshare");
  dump_str("MyProdInfo", "RP2350-Plus USB Sound Card");
  dump_str("MyAudioItfInfo", "UAC2 Speaker");
  dump_str("MyHidItfInfo", "HID Media Keys");
  dump("MyDevDescr", dev, sizeof dev);
  dump("MyLangDescr", str_lang, sizeof str_lang);
  dump("MyCfgDescr", cfg4, sizeof cfg4);
  dump("MyCfgDescrFb3", cfg3, sizeof cfg3);
  dump("MyBOSDescr", bos, sizeof bos);
  dump("MyHidReportDescr", desc_hid_report, sizeof desc_hid_report);

  fputs(
    "_Static_assert(sizeof(MyDevDescr) == 18, \"device descriptor length\");\n"
    "_Static_assert(sizeof(MyCfgDescr) == DEF_USBD_CONFIG_DESC_LEN, \"config descriptor length\");\n"
    "_Static_assert(sizeof(MyCfgDescrFb3) == DEF_USBD_CONFIG_DESC_LEN, \"config (3-byte fb) length\");\n"
    "_Static_assert(sizeof(MyHidReportDescr) == DEF_USBD_HID_REPORT_DESC_LEN, \"HID report descriptor length\");\n",
    stdout);
  return 0;
}
