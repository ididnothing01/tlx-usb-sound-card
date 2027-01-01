#!/usr/bin/env python3
"""Pretend to be the car head unit: send iAP PlayControl commands to Board B.

Runs on the Pi with B plugged in. B sees an interrupt OUT report on its HID
interface, exactly as it would from a real head unit, and runs its normal path:

    USB report -> hid_decoder_push -> iap_dispatch_frame -> lingo_extremote
              -> playback_apply_control -> level_link_send_command
              -> A -> HID consumer report -> phone

So pressing a key here exercises the whole chain that a car press would.

Nothing here touches the serial port. B's log is captured by
pico-uart-log.service, and A's log is what you watch (see HEADUNIT_EMU_PLAN.md
1.3): A's `cmd_ok` climbing proves B received the report and parsed the frame.

Keys:
  p  previous track   (PlayControl 0x04)
  n  next track       (PlayControl 0x03)
  a  play             (PlayControl 0x0A)
  b  pause            (PlayControl 0x0B)
  t  toggle           (PlayControl 0x01)
  s  stop             (PlayControl 0x02)
  h  help
  e  end - close the device and exit

Ctrl+C does the same as 'e'.

Usage:
  sudo python3 headunit_emu.py                 # interactive
  sudo python3 headunit_emu.py --send pause    # send one command and exit
"""
import argparse
import glob
import os
import sys
import threading
import time

import usb1

VID, PID = 0x05AC, 0x1297


def default_log_dir():
    """~ for the user who invoked us, not for whoever we run as.

    The emulator needs root for raw USB, so it is normally started with sudo -
    and then os.path.expanduser("~") is /root, where no logs exist. SUDO_USER
    names the real invoker, so prefer their home.
    """
    user = os.environ.get("SUDO_USER")
    if user:
        try:
            import pwd
            return os.path.join(pwd.getpwnam(user).pw_dir, "logs")
        except KeyError:
            pass
    return os.path.expanduser("~/logs")

# HID interface 0. Commands go over EP0 as a HID SET_REPORT control transfer -
# that is the path a real car uses (ipod-gadget/gadget/ipod_hid.c declares only
# an IN endpoint and receives everything through HID_REQ_SET_REPORT on ep0).
# The interrupt OUT endpoint 0x01 also exists on the device and also reaches
# tud_hid_set_report_cb(), but via a different TinyUSB code path whose report
# handling differs - do not use it; it does not represent the car.
ITF_HID = 0
REPORT_ID_OUT = 0x05      # report ID 5: Output, 8 data bytes
LC_DONE = 0x00            # LinkControl: last (or only) report of a frame

# bmRequestType 0x21 = host->device, class, interface. bRequest 0x09 is
# HID_REQ_SET_REPORT (USB HID 1.11, 7.2.2). wValue is (report type << 8) |
# report ID, with report type 3 = Output. This is exactly what the kernel
# gadget's HID_REQ_SET_REPORT case handles - and TinyUSB's EP0 path strips the
# leading report-ID byte off the buffer before calling the app callback
# (hid_device.c:326), which is what Board B's handler expects.
REQ_TYPE_SET_REPORT = 0x21
REQ_SET_REPORT = 0x09
REPORT_TYPE_OUTPUT = 3

LINGO_EXT_REMOTE = 0x04   # the only lingo with a 2-byte command id
CMD_PLAYCONTROL = 0x0029

# PlayControlCmd values, as the car sends them (ipod_2350/src/iap/lingo_extremote.c).
PLAYCONTROL = {
    0x01: "TOGGLE",
    0x02: "STOP",
    0x03: "NEXT_TRACK",
    0x04: "PREV_TRACK",
    0x0A: "PLAY",
    0x0B: "PAUSE",
}

# keystroke -> PlayControlCmd
KEYS = {
    "p": 0x04,
    "n": 0x03,
    "a": 0x0A,
    "b": 0x0B,
    "t": 0x01,
    "s": 0x02,
}
QUIT_KEYS = ("e", "q")


# Lines worth showing while the emulator runs. B logs the iAP it parsed; A
# (when the UART is on it) logs the command frame and the HID report sent.
INTERESTING = (
    "PlayControl", "playback state", "dither:", "hid: sent", "hid: dropping",
    "unknown report", "[wrn]", "[err]", "ipod_2350 booting", "post-init",
)


class LogTailer(threading.Thread):
    """Follow the newest pico-uart log FILE while the emulator runs.

    Reads the file the logger service writes - never the serial port, so it
    cannot steal bytes from the service (HEADUNIT_EMU_PLAN.md 1.2). Handles
    the service's rotation: when a newer log appears, it switches to it.
    """

    def __init__(self, log_dir, patterns=INTERESTING, stop_event=None):
        super().__init__(daemon=True)
        self.log_dir = log_dir
        self.patterns = patterns
        self.stop_event = stop_event or threading.Event()
        self.path = None
        self.fh = None

    def _newest(self):
        files = glob.glob(os.path.join(self.log_dir, "pico-uart-*.log"))
        return max(files, key=os.path.getmtime) if files else None

    def run(self):
        while not self.stop_event.is_set():
            newest = self._newest()
            if newest != self.path:
                if self.fh:
                    self.fh.close()
                    self.fh = None
                if newest is None:
                    self.path = None
                    time.sleep(0.5)
                    continue
                # Start at the END of an existing file so we do not replay
                # hours of history; a fresh file starts at 0.
                fresh = self.path is None and os.path.getsize(newest) > 0
                self.fh = open(newest, "rb")
                if fresh:
                    self.fh.seek(0, os.SEEK_END)
                self.path = newest
                print("[tail] following %s" % os.path.basename(newest))

            # No file yet (the service may not have written one), so there is
            # nothing to read - wait rather than dereferencing None.
            if self.fh is None:
                time.sleep(0.5)
                continue

            line = self.fh.readline()
            if not line:
                if os.path.exists(self.path) and os.path.getsize(self.path) < self.fh.tell():
                    self.fh.seek(0)          # truncated by rotation
                time.sleep(0.2)
                continue
            text = line.decode("utf-8", "replace").rstrip("\r\n")
            if any(p in text for p in self.patterns):
                print("   | " + text)

    def stop(self):
        self.stop_event.set()


def iap_frame(lingo, cmd, data=b""):
    """Build one iAP packet: [0x55][LEN][PAYLOAD][CHECKSUM].

    PAYLOAD is [lingo][cmd][trx][data]. The command id is TWO bytes big-endian
    only for LINGO_EXT_REMOTE (0x04) - iap_lingo.c's cmd_id_is_wide() returns
    true for that lingo alone, everything else uses one byte. No transaction
    field: trx_enabled is false until StartIDPS is sent, and this emulator does
    not handshake.

    CHECKSUM is the two's complement of the sum of every byte from LEN through
    the end of PAYLOAD, so sum(LEN..CHECKSUM) & 0xFF == 0 (iap_packet.h).
    """
    cmd_bytes = cmd.to_bytes(2, "big") if lingo == LINGO_EXT_REMOTE else bytes([cmd])
    payload = bytes([lingo]) + cmd_bytes + data
    if len(payload) > 255:
        raise ValueError("payload too long for a short packet")
    len_byte = bytes([len(payload)])
    checksum = (-sum(len_byte + payload)) & 0xFF
    return bytes([0x55]) + len_byte + payload + bytes([checksum])


def playcontrol_frame(cmd):
    """The iAP frame for one PlayControlCmd."""
    return iap_frame(LINGO_EXT_REMOTE, CMD_PLAYCONTROL, bytes([cmd]))


def hid_report(frame):
    """Build the report buffer for the SET_REPORT control transfer.

    This is the buffer the kernel gadget would receive in req->buf: the report
    INCLUDING its leading report-ID byte, then the LinkControl byte, then the
    iAP frame zero-padded to report ID 5's 8 declared data bytes.

        [0x05][0x00][frame...]        9 bytes total

    Checked against the head unit's own captured report `05 00 55 04 00 38 00
    01 c3`, which has the same shape with a 7-byte frame.

    On the device, TinyUSB's EP0 path strips that leading 0x05 and passes it as
    report_id (hid_device.c:326), so the firmware's callback receives
    LC + frame and re-prepends the ID - reconstructing exactly this buffer.
    """
    assert len(frame) <= 7, "frame is %d bytes, report holds 7" % len(frame)
    return bytes([REPORT_ID_OUT, LC_DONE]) + frame.ljust(7, b"\x00")


def open_device():
    """Open B and claim the HID interface. Returns (handle, context)."""
    ctx = usb1.USBContext()
    handle = ctx.openByVendorIDAndProductID(VID, PID, skip_on_error=True)
    if handle is None:
        print("B not found (%04x:%04x). Is it plugged in? (lsusb | grep 05ac)"
              % (VID, PID), file=sys.stderr)
        ctx.close()
        sys.exit(1)

    # The kernel may hold the HID interface (usbhid). Detach only if bound.
    try:
        if handle.kernelDriverActive(ITF_HID):
            handle.detachKernelDriver(ITF_HID)
    except usb1.USBError:
        pass
    handle.claimInterface(ITF_HID)
    return handle, ctx


def send(handle, cmd):
    """Send one PlayControl command as an EP0 SET_REPORT transfer.

    bmRequestType 0x21 (host->device, class, interface), bRequest 0x09
    (SET_REPORT), wValue = (Output << 8) | report ID, wIndex = the HID
    interface, data = the report buffer. Returns the bytes sent, for logging.
    """
    frame = playcontrol_frame(cmd)
    report = hid_report(frame)
    handle.controlWrite(REQ_TYPE_SET_REPORT, REQ_SET_REPORT,
                        (REPORT_TYPE_OUTPUT << 8) | REPORT_ID_OUT,
                        ITF_HID, report, timeout=1000)
    return report


def fmt(report):
    return " ".join("%02x" % b for b in report)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--send", choices=sorted(PLAYCONTROL.values()),
                    help="send one named command and exit (no keyboard loop)")
    ap.add_argument("--log-dir", default=default_log_dir(),
                    help="dir of pico-uart-*.log to follow (default: $SUDO_USER's ~/logs)")
    ap.add_argument("--no-tail", action="store_true",
                    help="do not follow the log while running")
    args = ap.parse_args()

    handle, ctx = open_device()

    try:
        if args.send:
            cmd = next(k for k, v in PLAYCONTROL.items() if v == args.send)
            report = send(handle, cmd)
            print("sent %s (0x%02x): %s" % (args.send, cmd, fmt(report)))
            return

        tailer = None
        if not args.no_tail:
            tailer = LogTailer(args.log_dir)
            tailer.start()

        print("B claimed (itf %d, EP0 SET_REPORT). keys: "
              "p=prev n=next a=play b=pause t=toggle s=stop e=end" % ITF_HID)
        while True:
            key = input("> ").strip().lower()
            if not key:
                continue
            if key in QUIT_KEYS:
                break
            if key == "h":
                for k, cmd in KEYS.items():
                    print("  %s  %s (0x%02x)" % (k, PLAYCONTROL[cmd], cmd))
                continue
            if key not in KEYS:
                print("  unknown key %r - press h for help" % key)
                continue

            cmd = KEYS[key]
            try:
                report = send(handle, cmd)
            except usb1.USBError as e:
                print("  send failed: %s" % e)
                continue
            print("  sent %-10s (0x%02x)  [%s]" % (PLAYCONTROL[cmd], cmd, fmt(report)))
    except (KeyboardInterrupt, EOFError):
        print()
    finally:
        print("closing...")
        try:
            tailer.stop()
        except Exception:
            pass
        try:
            handle.releaseInterface(ITF_HID)
        except Exception:
            pass
        ctx.close()


if __name__ == "__main__":
    main()
