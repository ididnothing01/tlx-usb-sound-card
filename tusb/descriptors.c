// USB descriptor set for the iPod-mimic composite device (HID iAP transport +
// UAC1 audio), ported byte-for-byte from
// usb_gadget/all-in-one/kernel/ipod.h - see USB_DESCRIPTOR.md for why every
// field here is the way it is. Interface numbers are hardcoded (no dynamic
// bind-time renumbering like the Linux composite framework does):
// HID=0 (IN+OUT interrupt), AudioControl=1, AudioStreaming=2 (IAD-grouped).

#include "tusb.h"
#include "class/audio/audio.h"
#include "usb_descriptors.h"

//--------------------------------------------------------------------+
// Device Descriptor
//--------------------------------------------------------------------+

tusb_desc_device_t const desc_device = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,

    // Misc / Common Class / IAD - tells the host to parse the Interface
    // Association Descriptor instead of trusting top-level class fields.
    // The head unit never opens the HID pipe without this triple.
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = 0x02,
    .bDeviceProtocol = 0x01,

    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,

    .idVendor = 0x05AC,   // Apple
    .idProduct = 0x1297,  // spoofs a real iPhone 4's PID
    .bcdDevice = 0x0310,

    .iManufacturer = 0x01,
    .iProduct = 0x02,
    .iSerialNumber = 0x00, // no serial - matches kernel driver (checked by some head units)

    .bNumConfigurations = 0x01
};

uint8_t const *tud_descriptor_device_cb(void) {
  return (uint8_t const *) &desc_device;
}

//--------------------------------------------------------------------+
// HID Report Descriptor
//--------------------------------------------------------------------+

// Vendor-defined usage page 0xFF00 carrying raw iAP frames as HID reports
// (report IDs 0x01-0x04 = IN, 0x05-0x09 = OUT) - not standard HID usages.
uint8_t const ipod_hid_report_desc[108] = {
    0x06, 0x00, 0xff, 0x09, 0x01, 0xa1, 0x01, 0x75, 0x08, 0x26, 0x80, 0x00,
    0x15, 0x00, 0x09, 0x01, 0x85, 0x01, 0x95, 0x0c, 0x82, 0x02, 0x01, 0x09,
    0x01, 0x85, 0x02, 0x95, 0x0e, 0x82, 0x02, 0x01, 0x09, 0x01, 0x85, 0x03,
    0x95, 0x14, 0x82, 0x02, 0x01, 0x09, 0x01, 0x85, 0x04, 0x95, 0x3f, 0x82,
    0x02, 0x01, 0x09, 0x01, 0x85, 0x05, 0x95, 0x08, 0x92, 0x02, 0x01, 0x09,
    0x01, 0x85, 0x06, 0x95, 0x0a, 0x92, 0x02, 0x01, 0x09, 0x01, 0x85, 0x07,
    0x95, 0x0e, 0x92, 0x02, 0x01, 0x09, 0x01, 0x85, 0x08, 0x95, 0x14, 0x92,
    0x02, 0x01, 0x09, 0x01, 0x85, 0x09, 0x95, 0x3f, 0x92, 0x02, 0x01, 0xc0
};

uint8_t const *tud_hid_descriptor_report_cb(uint8_t itf) {
  (void) itf;
  return ipod_hid_report_desc;
}

//--------------------------------------------------------------------+
// Configuration Descriptor
//--------------------------------------------------------------------+
//
// Byte layout, in order:
//   [HID]   interface(9) + HID desc(9) + ep OUT(7) + ep IN(7)      = 32
//   [IAD]   8
//   [AC]    interface(9) + AC header(9) + input term(12)
//             + feature unit(13) + output term(9)                 = 52
//   [AS]    interface alt0(9) + interface alt1(9) + AS header(7)
//             + format type I(11) + iso ep(9) + iso ep CS(7)       = 52
// total wTotalLength = 9 (config) + 32 + 8 + 52 + 52 = 153

#define CONFIG_TOTAL_LEN (9 + TUD_HID_INOUT_DESC_LEN + 8 + 52 + 52)

#define EP_AUDIO_ISO_SIZE AUDIO_MAX_PACKET_SIZE

static uint8_t const desc_configuration[] = {
    // Config number, interface count, string index, total length,
    // attribute (self-powered), power in mA (200mA -> 100 in 2mA units)
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, CONFIG_TOTAL_LEN,
                           TUSB_DESC_CONFIG_ATT_SELF_POWERED, 100),

    // ---- Interface 0: HID (iAP transport), interrupt IN+OUT, 64B, 1ms ----
    TUD_HID_INOUT_DESCRIPTOR(ITF_NUM_HID, 0, HID_ITF_PROTOCOL_NONE,
                              sizeof(ipod_hid_report_desc),
                              EPNUM_HID_OUT, EPNUM_HID_IN, 64, 1),

    // ---- IAD grouping AudioControl(1) + AudioStreaming(2) ----
    8, TUSB_DESC_INTERFACE_ASSOCIATION,
    ITF_NUM_AUDIO_CTRL,     // bFirstInterface
    2,                      // bInterfaceCount
    TUSB_CLASS_AUDIO,       // bFunctionClass
    0x00,                   // bFunctionSubClass
    0x00,                   // bFunctionProtocol
    0x00,                   // iFunction

    // ---- Interface 1: AudioControl, alt 0, 0 endpoints ----
    // (bInterfaceProtocol=0: UAC1 predates the protocol byte's use)
    9, TUSB_DESC_INTERFACE, ITF_NUM_AUDIO_CTRL, 0, 0,
    TUSB_CLASS_AUDIO, AUDIO_SUBCLASS_CONTROL, 0x00, 0,

    // AC class-specific header: bcdADC=1.00, wTotalLength=43 (9+12+13+9),
    // baInterfaceNr={2} (AudioStreaming's interface number)
    9, TUSB_DESC_CS_INTERFACE, AUDIO10_CS_AC_INTERFACE_HEADER,
    U16_TO_U8S_LE(0x0100), U16_TO_U8S_LE(43), 1, ITF_NUM_AUDIO_STREAM,

    // Input Terminal (ID=1): USB streaming source is irrelevant here - this
    // IT models the *analog* side per the real iPod's descriptor (terminal
    // type 0x0201), 2ch, assoc terminal 3.
    12, TUSB_DESC_CS_INTERFACE, AUDIO10_CS_AC_INTERFACE_INPUT_TERMINAL,
    1,                      // bTerminalID
    U16_TO_U8S_LE(0x0201),  // wTerminalType
    3,                      // bAssocTerminal
    2,                      // bNrChannels
    U16_TO_U8S_LE(0x0003),  // wChannelConfig
    0,                      // iChannelNames
    0,                      // iTerminal

    // Feature Unit (ID=2, source=IT 1): per-channel mute+volume. Vanilla
    // ipod-gadget wires IT straight to OT with no Feature Unit; this head
    // unit expects the full IT->FU->OT chain.
    13, TUSB_DESC_CS_INTERFACE, AUDIO10_CS_AC_INTERFACE_FEATURE_UNIT,
    2,                      // bUnitID
    1,                      // bSourceID
    2,                      // bControlSize
    0x00, 0x00,             // bmaControls[0] master: none
    0x03, 0x00,             // bmaControls[1] ch1: mute+volume
    0x03, 0x00,             // bmaControls[2] ch2: mute+volume
    0,                      // iFeature

    // Output Terminal (ID=3, source=FU 2): USB streaming (0x0101), assoc
    // terminal 1 (the Input Terminal above).
    9, TUSB_DESC_CS_INTERFACE, AUDIO10_CS_AC_INTERFACE_OUTPUT_TERMINAL,
    3,                      // bTerminalID
    U16_TO_U8S_LE(0x0101),  // wTerminalType
    1,                      // bAssocTerminal
    2,                      // bSourceID
    0,                      // iTerminal

    // ---- Interface 2: AudioStreaming, alt 0 (idle, 0 endpoints) ----
    9, TUSB_DESC_INTERFACE, ITF_NUM_AUDIO_STREAM, 0, 0,
    TUSB_CLASS_AUDIO, AUDIO_SUBCLASS_STREAMING, 0x00, 0,

    // ---- Interface 2: AudioStreaming, alt 1 (active, 1 ISO IN endpoint) ----
    9, TUSB_DESC_INTERFACE, ITF_NUM_AUDIO_STREAM, 1, 1,
    TUSB_CLASS_AUDIO, AUDIO_SUBCLASS_STREAMING, 0x00, 0,

    // AS class-specific header: bTerminalLink=2 (the Output Terminal),
    // bDelay=1, wFormatTag=1 (PCM)
    7, TUSB_DESC_CS_INTERFACE, AUDIO10_CS_AS_INTERFACE_AS_GENERAL,
    2, 1, U16_TO_U8S_LE(0x0001),

    // Format Type I, single discrete rate = 44100 Hz only (the head unit
    // hardcodes this request regardless of what's advertised - see
    // USB_DESCRIPTOR.md).
    11, TUSB_DESC_CS_INTERFACE, AUDIO10_CS_AS_INTERFACE_FORMAT_TYPE,
    AUDIO10_FORMAT_TYPE_I,   // bFormatType
    AUDIO_CHANNELS,        // bNrChannels
    AUDIO_SAMPLE_BYTES,    // bSubframeSize
    16,                    // bBitResolution
    1,                     // bSamFreqType (1 discrete rate)
    0x44, 0xAC, 0x00,      // tSamFreq = 44100 (3-byte LE)

    // ISO IN endpoint: device -> host (the iPod streams audio TO the head
    // unit - the car plays the iPod's music, so the iPod is the source).
    9, TUSB_DESC_ENDPOINT, EPNUM_AUDIO_IN,
    (uint8_t) (TUSB_XFER_ISOCHRONOUS | TUSB_ISO_EP_ATT_NO_SYNC),
    U16_TO_U8S_LE(EP_AUDIO_ISO_SIZE),
    1,    // bInterval (full-speed, 1ms)
    0, 0, // bRefresh, bSynchAddress

    // UAC iso-endpoint CS descriptor: sampling-freq-control, no lock delay.
    7, TUSB_DESC_CS_ENDPOINT, AUDIO10_CS_EP_SUBTYPE_GENERAL,
    0x01,             // bmAttributes (sampling freq control)
    0,                // bLockDelayUnits
    U16_TO_U8S_LE(0), // wLockDelay
};

uint8_t const *tud_descriptor_configuration_cb(uint8_t index) {
  (void) index;
  return desc_configuration;
}

//--------------------------------------------------------------------+
// String Descriptors
//--------------------------------------------------------------------+

char const *string_desc_arr[] = {
    (const char[]) {0x09, 0x04}, // 0: language ID (en-US)
    "Apple Inc.",                // 1: iManufacturer
    "iPod",                      // 2: iProduct
};

static uint16_t _desc_str[32];

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid) {
  (void) langid;
  size_t chr_count;

  if (index == 0) {
    memcpy(&_desc_str[1], string_desc_arr[0], 2);
    chr_count = 1;
  } else {
    if (index >= sizeof(string_desc_arr) / sizeof(string_desc_arr[0])) {
      return NULL;
    }

    char const *str = string_desc_arr[index];
    chr_count = strlen(str);
    size_t const max_count = sizeof(_desc_str) / sizeof(_desc_str[0]) - 1;
    if (chr_count > max_count) chr_count = max_count;

    for (size_t i = 0; i < chr_count; i++) {
      _desc_str[1 + i] = str[i];
    }
  }

  _desc_str[0] = (uint16_t) ((TUSB_DESC_STRING << 8) | (2 * chr_count + 2));

  return _desc_str;
}
