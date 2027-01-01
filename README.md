# TLX USB sound card

Plays audio from an android/linux phone into an Acura TLX's iPod USB port. No soldering, one chip, one cable to the phone, one to the car.

**Huge credit to [oandrew/ipod-gadget](https://github.com/oandrew/ipod-gadget)** — all the hard parts (the iAP handshake, the lingo parsing, the whole pretend-to-be-an-iPod dance) are his work. This repo is just an AI slop of that, running on a pain in the ass chinese wch32 chip instead of a raspberry pi.

## skip this repo if

- **you have an iphone.** just add a song to it and plug it in — the ipod port plays iphone audio directly. you don't need any of this.
- your car has an ipod port and you're happy with the bluetooth audio. bluetooth is less work.
- you're going to upgrade the radio and dsp anyway. do that instead.

## what it actually is

the wch32v203 chip has two usb controllers:

- one mimics an ipod (05ac:1297) so the car talks to it — that's oandrew's protocol work: iAP over HID, then a UAC1 audio stream to the car.
- the other is just a regular usb sound card, and it only accepts 44.1 khz audio — that's the side your android/linux phone plays into.

so basically: oandrew's work on an MCU, plus a usb sound card. the only nice thing about it is that no soldering is needed. the chip itself is terrible to work with, and it's chinese, so not sure if it's even legal in the US — that part's on you.

## got a different car with an ipod usb port?

give this a shot. the port doesn't care what's plugged into it — iAP is a standard. tell your coding agent to update the iAP handshake for your car, keep the uart log running, and it will get the handshake for you from the logs.

## can solder? skip this chip

the board i'm using is the **MuseLab nanoCH32V203** (~$2, get it on aliexpress — it's the one with both USB ports already broken out, which is why this needs zero soldering).

if you can solder a few pins onto a dev board, get **2× Raspberry Pi Pico 2 (RP2350)** instead. cheaper, better chip, and I have another solution for you there.

## build

```
make all TOOL=/path/to/xpack-riscv-none-elf-gcc-15.2.0-1
```

everything is vendored in `third_party/` (no other checkouts needed). output: `build/tlx_bridge.bin`, md5 `86bfef2514f6aa0a51dc07f725f43880`, flash with wchisp. registers, dropouts, and the debugging diary live in [README_technical.md](README_technical.md).

## license

MIT (see [LICENSE](LICENSE)). I'm not making any money with this — and note MIT doesn't stop anyone else from commercializing it either; it just keeps the credit where it belongs:

- **[oandrew/ipod-gadget](https://github.com/oandrew/ipod-gadget)** (MIT, © 2017 Andrew Onyshchuk) — the ipod side of this project. thank him.
- [tinyusb](https://github.com/hathach/tinyusb) (MIT) — vendored in `third_party/tinyusb`
- WCH's SDK headers (`third_party/wch-sdk`) — published by WCH, copyright headers kept; their repo declares no explicit OSS license, so they're redistributed as published.
