/* uac2_sink.h — J1 (USBFS) phone-facing side: UAC2 asynchronous speaker and
 * consumer-control HID, on WCH's vendor USBFS device stack.
 *
 * Board A exposed exactly this device to the phone (firmware_tinyusb/src/),
 * where TinyUSB's audio class did the class-protocol work. TinyUSB's device
 * core is single-instance, so it cannot also drive J1 next to J3's fsdev port
 * — hence the vendor stack on J1 and this module doing by hand what the class
 * library did: UAC2 entity requests, the feedback endpoint, and the isochronous
 * OUT pipe into the ring.
 *
 * CONTEXTS. Functions are grouped below by who calls them:
 *   - the USBFS interrupt (everything under "EP0" and "streaming")
 *   - the main loop (HID keys, tick, diagnostics)
 * The two USB interrupts do not nest on this core, so state written by the J1
 * ISR and read by the J3 ISR needs no locking, provided each variable has one
 * writer.
 */
#ifndef J1_UAC2_SINK_H_
#define J1_UAC2_SINK_H_

#include <stdint.h>
#include <stdbool.h>

#ifndef EP4_PARK
#define EP4_PARK 0
#endif

/* ---- lifecycle ---------------------------------------------------------- */

/* Once, before USBFS_Device_Init(). */
void j1_sink_init( void );

/* From the stack on USB bus reset and on SET_CONFIGURATION(0). The stack
 * re-initialises the endpoint registers immediately afterwards. */
void j1_sink_bus_reset( void );

/* Every 10 ms from the main loop (alongside ring_tick()). Releases a pressed
 * HID key once the host has had time to see the press. */
void j1_sink_tick( void );

/* ---- EP0: descriptors (ISR) -------------------------------------------- */

/* Call for every GET_DESCRIPTOR of type DEVICE, CONFIG, BOS or STRING.
 * Feeds the host-OS guess, which decides the feedback wire format. */
void j1_sink_note_descriptor( uint8_t type );

/* The configuration descriptor to return for THIS request. macOS on full
 * speed wants a 3-byte feedback endpoint; everyone else gets 4 bytes. */
const uint8_t *j1_sink_config_descriptor( void );

/* Serial-number string descriptor, built from the chip's unique ID. */
const uint8_t *j1_sink_serial_descriptor( void );

/* ---- EP0: class requests (ISR) ----------------------------------------- */

/* A class request addressed to the audio function or the HID interface.
 * Returns false to have the stack STALL it.
 *
 *   device-to-host: sets *resp / *resp_len (at most 64 bytes; a single packet)
 *   host-to-device: accepted here; the payload, if any, arrives in
 *                   j1_sink_class_data_out()
 */
bool j1_sink_setup( uint8_t bmRequestType, uint8_t bRequest, uint16_t wValue,
                    uint16_t wIndex, uint16_t wLength,
                    const uint8_t **resp, uint16_t *resp_len );

/* Data stage of a host-to-device class request. */
void j1_sink_class_data_out( const uint8_t *data, uint16_t len );

/* ---- interfaces (ISR) --------------------------------------------------- */

bool   j1_sink_set_alt( uint8_t itf, uint8_t alt );   /* false -> STALL */
uint8_t j1_sink_get_alt( uint8_t itf );

/* ---- streaming (ISR) ---------------------------------------------------- */

/* One isochronous OUT packet arrived on EP3: into the ring it goes, and the
 * feedback value gets its once-per-frame update. */
void j1_sink_iso_out( const uint8_t *data, uint16_t len );

/* EP1's feedback packet went out; re-arm with the current value. */
void j1_sink_feedback_done( void );

#if EP4_PARK
/* Called at the end of the J3 USBD ISR handlers: flags a USBFS EP3 OUT
 * completion left pending (i.e. the USBFS ISR is being delayed by the J3
 * ISR), so j1_sink_iso_out() can tell it ran late and must not arm EP4. */
void j1_sink_j3_isr_done( void );
#endif

bool j1_sink_streaming( void );

/* ---- media keys (main loop) -------------------------------------------- */

/* Translate an iAP PlayControlCmd (the car's transport buttons, carried
 * untranslated) into a consumer-control key press on the phone. Returns false
 * if the command has no HID equivalent or a key is already in flight. */
bool j1_sink_hid_playcontrol( uint8_t playcontrol_cmd );

/* Called from the USBFS ISR on each EP2 IN completion (and from the give-up
 * path): re-arms the feedback endpoint if hid_send() paused it. */
void j1_sink_hid_sent( void );

/* Every 10 ms from the main loop: drains the J1 event log (EP2 arm/completion
 * and SET_INTERFACE lines). printf must not run in the USBFS ISR. */
void j1_hid_evt_poll( void );

#if FB_LOG
/* FB_LOG build: prints ring level + feedback value every 10 calls (100 ms). */
void j1_fb_log_tick( void );

/* FB_LOG build diagnostic snapshots, all written in the USBFS ISR and read
 * by the main loop. j1_ep4_tok/j1_ep2_tok/j1_setup_cnt/j1_ep0_cnt/
 * j1_other_tok count ISR entries by token+endpoint as read from INT_ST;
 * j1_isr_* are the values seen at the most recent ISR entry. */
extern volatile uint32_t j1_ep4_tok, j1_ep2_tok, j1_setup_cnt;
extern volatile uint32_t j1_ep0_cnt, j1_other_tok;
extern volatile uint8_t  j1_isr_intst, j1_isr_intflag;
extern volatile uint16_t j1_isr_rxlen;
extern volatile uint8_t  j1_isr_hist[8];
extern volatile uint8_t  j1_isr_hist_w;

/* Called from the USBFS ISR at the top of the SETUP branch: logs the raw
 * 8-byte setup packet + INT_ST snapshot for the main loop to print. */
void j1_sink_log_setup( void );
#endif

#if HID_ONLY || FORCE_HID
/* HID-only / forced-HID test builds: every 10 ms from the main loop; forces
 * one Play/Pause report onto EP2 every 5 s. */
void j1_hid_test_tick( void );
#endif

/* ---- diagnostics -------------------------------------------------------- */

typedef struct {
    uint32_t isr_in;        /* USBFS interrupt entries (any token)          */
    uint32_t ep3_tok;       /* transfer interrupts whose endpoint is EP3    */
    uint32_t iso_pk;        /* ISO OUT packets received on EP3              */
    uint32_t iso_bytes;     /* ... and their total size                      */
    uint32_t iso_maxlen;    /* largest packet seen (must stay <= 180)        */
    uint32_t n44, n45;      /* packets of 44 / 45 stereo frames (176/180 B)  */
    uint32_t nzlp, nother;  /* zero-length packets / any other length        */
    uint32_t fb_sent;       /* feedback packets sent on EP1                  */
    uint32_t alt1_count;    /* times the host opened the stream (alt 1)      */
    uint32_t hid_keys;      /* media keys sent                               */
    uint32_t hid_done;      /* EP2 IN completions (host collected a report)  */
    uint32_t stalls;        /* class requests we did not understand          */
    int32_t  fb;            /* current feedback value, 16.16                 */
    uint8_t  streaming;     /* AS interface at alt 1                         */
    uint8_t  fb3;           /* 3-byte feedback format in use                 */
    uint8_t  os_guess;      /* 0 unknown, 1 Linux, 2 macOS, 3 Windows        */
} j1_sink_diag_t;

/* Counters the USBFS ISR bumps directly (they are the only way to tell "the
 * interrupt never fired" from "it fired but the packet was empty"). */
extern volatile uint32_t j1_isr_in, j1_ep3_tok;
extern volatile uint32_t j1_hid_done;   /* EP2 IN completions              */
extern volatile uint32_t j1_delayed_cnt;   /* EP3 ISRs that ran late (EP4_PARK) */

void j1_sink_diag( j1_sink_diag_t *out );

#endif /* J1_UAC2_SINK_H_ */
