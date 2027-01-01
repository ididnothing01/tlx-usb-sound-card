#!/usr/bin/env python3
"""toggle_stress.py — Play/Pause stress: one car TOGGLE every N seconds.

For SECS seconds, every EVERY seconds run headunit_emu.py --send TOGGLE:
  car button -> J3 iAP PlayControl (0x01) -> J1 HID Play/Pause (0x00CD)
  on the phone. Phone must already be playing; each toggle should pause /
  resume it.

The UART log capture (uart-log.service on the Pi, ~/node_uart_log/logs/
uart2_*.log) records the whole run — nothing extra to capture there; the
script only prints its own timeline and the uart log path.

With --record the script also runs arecord against the car-side ALSA card
("iPod", the J3 UAC1 device) for the same window and writes a WAV:
  ~/toggle_capture_<YYYYmmdd_HHMMSS>.wav, or the path given to --record.

Run on the Pi (sudo: headunit_emu needs the hidraw access):
    sudo python3 toggle_stress.py                    # 180 s, every 10 s
    sudo python3 toggle_stress.py --secs 60 --every 5
    sudo python3 toggle_stress.py --record           # + wav capture (default name)
    sudo python3 toggle_stress.py --record /tmp/cap.wav
"""

import argparse
import glob
import os
import signal
import subprocess
import sys
import time

# headunit_emu.py sits next to this script; override with --emu
EMU = os.path.join(os.path.dirname(os.path.abspath(__file__)), "headunit_emu.py")

# sudo resets ~ to /root; use the invoking user's home like e2e_stress.py
HOME = ("/home/%s" % os.environ["SUDO_USER"]) if "SUDO_USER" in os.environ \
       else os.path.expanduser("~")
UART_LOG_DIR = os.path.join(HOME, "node_uart_log", "logs")


def newest_uart_log():
    logs = sorted(glob.glob(os.path.join(UART_LOG_DIR, "uart2_*.log")),
                  key=os.path.getmtime)
    return logs[-1] if logs else None


def find_card(cmd, needle):
    """Return hw:N,0 for the first ALSA card whose name line contains needle."""
    r = subprocess.run(cmd, shell=True, capture_output=True, text=True)
    for line in r.stdout.splitlines():
        if needle in line and line.startswith("card "):
            card = line.split(":")[0].split()[-1]
            return "hw:%s,0" % card
    return None


def main():
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--secs", type=int, default=180, help="total run time (default 180)")
    ap.add_argument("--every", type=int, default=10, help="seconds between toggles (default 10)")
    ap.add_argument("--emu", default=EMU, help="path to headunit_emu.py")
    ap.add_argument("--record", nargs="?", const="auto", default=None, metavar="WAV",
                    help="also capture audio with arecord into WAV "
                         "(default: ~/toggle_capture_<timestamp>.wav)")
    ap.add_argument("--card", default="iPod",
                    help="ALSA capture card name substring (default iPod)")
    ap.add_argument("--rate", type=int, default=44100,
                    help="capture sample rate (default 44100)")
    args = ap.parse_args()

    t0 = time.monotonic()
    logpath = newest_uart_log()

    arec = None
    wav = None
    if args.record is not None:
        rec_dev = find_card("arecord -l", args.card)
        if rec_dev is None:
            print("error: no ALSA capture card matching %r (see arecord -l)" %
                  args.card, flush=True)
            return 1
        wav = args.record if args.record != "auto" else os.path.join(
            HOME, "toggle_capture_%s.wav" % time.strftime("%Y%m%d_%H%M%S"))
        arec = subprocess.Popen(
            ["arecord", "-D", rec_dev, "-f", "S16_LE", "-c", "2",
             "-r", str(args.rate), "-d", str(args.secs + 6), "-t", "wav", wav],
            stderr=subprocess.DEVNULL)
        print("recording: arecord -D %s -r %d -> %s" % (rec_dev, args.rate, wav),
              flush=True)
        time.sleep(0.3)
        if arec.poll() is not None:
            print("error: arecord exited immediately (rc=%s)" % arec.returncode, flush=True)
            return 1

    print("toggle_stress: %d s, TOGGLE every %d s (%d toggles)" %
          (args.secs, args.every, args.secs // args.every), flush=True)
    print("uart log: %s" % logpath, flush=True)

    try:
        n = 0
        next_at = args.every
        while next_at <= args.secs:
            # sleep in short steps so the cadence stays close if a toggle hangs
            while True:
                left = t0 + next_at - time.monotonic()
                if left <= 0:
                    break
                time.sleep(min(left, 0.5))
            n += 1
            t = time.monotonic() - t0
            try:
                r = subprocess.run([sys.executable, args.emu,
                                    "--send", "TOGGLE", "--no-tail"],
                                   capture_output=True, text=True, timeout=15)
                out = (r.stdout or r.stderr or "").strip().splitlines()
                print("[%6.1fs] toggle #%d (t=%ds) rc=%d %s" %
                      (t, n, next_at, r.returncode, out[0] if out else ""), flush=True)
            except Exception as e:
                print("[%6.1fs] toggle #%d (t=%ds) FAILED: %s" % (t, n, next_at, e),
                      flush=True)
            next_at += args.every
    finally:
        if arec is not None:
            # arecord has -d secs+6: wait for its natural end, stop it early on interrupt
            try:
                arec.wait(timeout=max(1.0, (t0 + args.secs + 6) - time.monotonic()))
            except subprocess.TimeoutExpired:
                arec.send_signal(signal.SIGINT)
                try:
                    arec.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    arec.kill()
            if wav and os.path.exists(wav):
                print("wav: %s (%d bytes)" % (wav, os.path.getsize(wav)), flush=True)
            else:
                print("wav: %s (missing!)" % wav, flush=True)

    print("done: %d toggles in %.0f s; uart log is %s" %
          (n, time.monotonic() - t0, logpath), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
