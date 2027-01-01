# TLX USB sound card — CH32V203 phone→car audio bridge firmware

> Note: this file was written during development, when the firmware directory
> was named `bridge/` — its `bridge/...` paths map 1:1 to this repo's top
> level (e.g. `bridge/j1_usbfs/` → `j1_usbfs/`).

One CH32V203C8T6 (RISC-V, 96 MHz), two USB device ports:

- **J1 — USBFS (PB6/PB7), faces the phone.** The phone sees a USB sound card:
  UAC2 asynchronous speaker (44.1 kHz stereo, EP3 ISO OUT 176/180 B per ms
  frame), a 4-byte feedback endpoint (EP4 ISO IN, 16.16 Hz value), and HID
  consumer media keys (EP2 IN, Play/Pause = usage 0x00CD). Vendor WCH stack,
  class layer in `j1_usbfs/`.
- **J3 — USBD (PA11/PA12), faces the car.** The car sees an **iPod**
  (05AC:1297): iAP over HID for buttons and metadata, UAC1 ISO IN for the
  audio. TinyUSB `stm32_fsdev` dcd, glue in `tusb/`, iAP stack in `j3_iap/`.

Audio path: phone → EP3 → ring buffer → J3 ISO IN → car. Media keys flow the
other way: car button → iAP → J1 HID report → the phone pauses/plays.

## Notable: the EP4_PARK fix (2026-12-31)

The USBFS SIE shares one `UIF_TRANSFER`/`INT_ST`/`RX_LEN` register set across
all endpoints. When the J3 interrupt (~40 µs, 1 kHz, beating against the phone
SOF with a 7.65 s period) delays the USBFS ISR past the phone's feedback poll
(~4 µs after each audio packet), the EP4 IN completion overwrites the pending
EP3 status and the audio packet is silently lost — ~0.2 s of dropouts every
7.7 s. The fix (`EP4_PARK=1`, the default): park the feedback endpoint at NAK,
re-arm it at the top of the EP3 handler, and skip arming on frames known to be
late (`j1_sink_j3_isr_done()` trip-wire at the end of the J3 ISRs). Verified:
60 s captures with zero packets lost, `e4t + dly == e3t` exactly, HID toggle
stress 12/12.

## Build

Dependencies: **xpack riscv-none-elf-gcc 15.2.0** (no MounRiver needed — the
WCH SDK headers and the TinyUSB tree are vendored under `third_party/`).

```
make all            # audio firmware (TONE_TEST=0, EP4_PARK=1)
```

A plain `make all` reproduces the release binary bit-for-bit: `tlx_bridge.bin`,
md5 `86bfef2514f6aa0a51dc07f725f43880` (34,968 bytes). Functionally identical
to the car-tested build (its only difference is the renamed boot banner; the
pre-rename binary was md5 `2401ab9062c192cce1e409fd98020280`, released as
`hello_usb.bin`).
Point the build at your toolchain with `TOOL=/path/to/xpack-riscv-none-elf-gcc-15.2.0-1`
or `WCH_GCC` in the environment.

Flash on the target (CH32V203C8T6, 96 MHz PLL from 8 MHz HSE):

```
sudo ~/bin/wchisp flash build/tlx_bridge.bin
```

## Build flags (Makefile)

| flag | default | meaning |
|---|---|---|
| `TONE_TEST` | 0 | 1: J3 streams a synthetic 1 kHz sine instead of ring audio (bring-up aid) |
| `EP4_PARK` | 1 | the shared-register workaround described above; leave on |
| `FB_FREEZE` | 0 | 1: freeze the UAC2 feedback value at nominal (A/B diagnostics) |
| `FB_LOG` | 0 | 1: 100 ms ring/feedback telemetry + `[evt]` event ring on UART1 (115200, PA9) |
| `HID_ONLY` | 0 | 1: reduce J1 to a single HID interface (media-keys isolation test) |
| `NO_FB` | 0 | 1: never arm the feedback endpoint (bisect builds) |
| `FORCE_HID` | 0 | 1: force a Play/Pause report every 5 s |

Gotcha: changing `-D` flags does not rebuild unchanged objects — use a fresh
`BUILD=build_xxx` directory (or `make clean`) per configuration.

## Pi-side test tools (`tools/`)

- `headunit_emu.py` — pretends to be the car head unit over USB HID (send
  TOGGLE etc. to the board's J3).
- `toggle_stress.py` — Play/Pause stress: every N seconds run an emulated
  car TOGGLE, optionally recording the car-side ALSA card to a WAV.

## Layout

```
j1_usbfs/    WCH USBFS device stack + UAC2/HID class layer (phone side)
tusb/        TinyUSB config + descriptors + ch32_irq + ring + audio_stream
j3_iap/      iAP protocol stack (iPod emulation)
glue/        main.c: dual-stack init and main loop
startup/     startup_ch32v20x_D6.S
ld/          ch32v203c8.ld
vendor/      WCH SDK sources compiled in (RCC, GPIO, USART, system, ...)
third_party/tinyusb     TinyUSB @ 93d9eced4 (src only, MIT)
third_party/wch-sdk     WCH EVT headers (EXAM/SRC/Peripheral/inc)
tools/       Pi-side test scripts
```
