#!/usr/bin/env python3
"""e2e_stress.py — 5-minute end-to-end stress for the CH32V203 bridge.

Topology: both board ports on this host (lsusb: cafe:4001 + 05ac:1297).
  J1 = "phone" side : aplay feeds a 5-minute stereo 1 kHz tone into the
        UAC2 asynchronous speaker (ALSA card named *RP2350-Plus USB Sound
        Card*). Its HID interface is watched for relayed media keys.
  J3 = "car" side   : arecord captures the UAC1 ISO IN stream (ALSA card
        named *iPod*).
Every 20 s of playback a car-side NEXT_TRACK is injected through
headunit_emu.py (the head-unit emulation) — 14 injections total.

What this proves:
  - audio integrity under concurrent iAP/HID traffic (capture vs the
    exact tone we generated, later analysis)
  - the full button path: car NEXT_TRACK -> iAP -> HID media key out of
    the sound card (expected reports: b5 00 press, 00 00 release)
  - via the UART log it names: ring under/overruns and the J1 counters
    during the bursts

Run:   sudo python3 e2e_stress.py        (~5.5 minutes; stdlib only)
Output: e2e_stress_<timestamp>/ with timeline.log + capture.wav
"""

import array
import math
import glob
import os
import subprocess
import sys
import time
import wave

HOME         = ( "/home/%s" % os.environ["SUDO_USER"] ) if "SUDO_USER" in os.environ \
               else os.path.expanduser( "~" )          # sudo makes ~ = /root
HERE         = os.path.dirname( os.path.abspath( __file__ ) )
EMU          = os.path.join( HERE, "headunit_emu.py" )   # sits next to this script
UART_LOG_DIR = os.path.join( HOME, "node_uart_log", "logs" )
TONE         = os.path.join( HOME, "tone5min.wav" )
SECS         = 300
INJECT_EVERY = 20          # seconds between NEXT_TRACK injections
AMPL         = 12000

def log( f, msg ):
    line = "[%7.2f] %s" % ( time.monotonic() - T0, msg )
    print( line, flush = True )
    f.write( line + "\n" )
    f.flush()

def sh( cmd ):
    return subprocess.run( cmd, shell = True, capture_output = True, text = True )

def find_card( cmd, needle ):
    """Return hw:N,0 for the first ALSA card whose name line contains needle."""
    r = sh( cmd )
    for line in r.stdout.splitlines():
        if needle in line and line.startswith( "card " ):
            card = line.split( ":" )[0].split()[-1]
            return "hw:%s,0" % card
    return None

def find_hidraw( vid, pid ):
    for ue in glob.glob( "/sys/class/hidraw/hidraw*/device/uevent" ):
        try:
            txt = open( ue ).read()
        except OSError:
            continue
        if ( "0000%04X" % vid ) in txt and ( "0000%04X" % pid ) in txt:
            return ue.split( "/" )[4]        # .../hidrawN/device/uevent
    return None

def gen_tone( path, secs ):
    """Stereo 1 kHz, exact integer period: 441 frames = 10 cycles, so the
    generated file is phase-perfect for bit-exact comparison downstream."""
    chunk_frames = 441
    chunk = array.array( "h", [0] * ( chunk_frames * 2 ) )
    for k in range( chunk_frames ):
        v = int( AMPL * math.sin( 2.0 * math.pi * 10.0 * k / chunk_frames ) )
        chunk[2 * k]     = v                # L
        chunk[2 * k + 1] = v                # R
    w = wave.open( path, "wb" )
    w.setnchannels( 2 )
    w.setsampwidth( 2 )
    w.setframerate( 44100 )
    data = chunk.tobytes()
    for _ in range( secs * 100 ):           # 100 chunks/sec
        w.writeframes( data )
    w.close()

def newest_uart_log():
    logs = sorted( glob.glob( os.path.join( UART_LOG_DIR, "uart2_*.log" ) ),
                   key = os.path.getmtime )
    return logs[-1] if logs else None

def main():
    global T0
    T0 = time.monotonic()

    outdir = os.path.join( HOME, "e2e_stress_%s" % time.strftime( "%Y%m%d_%H%M%S" ) )
    os.makedirs( outdir, exist_ok = True )
    f = open( os.path.join( outdir, "timeline.log" ), "w", buffering = 1 )

    # ---- discover everything -------------------------------------------
    play_dev  = find_card( "aplay -l",  "RP2350-Plus USB Sound Card" )
    rec_dev   = find_card( "arecord -l", "iPod" )
    hid_sc    = find_hidraw( 0xCAFE, 0x4001 )
    hid_pod   = find_hidraw( 0x05AC, 0x1297 )
    uart      = newest_uart_log()

    log( f, "playback device : %s" % play_dev )
    log( f, "capture device  : %s" % rec_dev )
    log( f, "sound-card HID  : %s" % hid_sc )
    log( f, "ipod HID        : %s" % hid_pod )
    log( f, "uart log        : %s" % uart )
    if not ( play_dev and rec_dev and hid_sc and hid_pod ):
        sys.exit( "device discovery failed — plug both ports in and retry" )
    if uart and ( time.time() - os.path.getmtime( uart ) ) > 30:
        log( f, "WARNING: newest uart log is stale — is the capture running?" )

    # ---- tone ----------------------------------------------------------
    if os.path.exists( TONE ) and os.path.getsize( TONE ) == SECS * 44100 * 4:
        log( f, "tone file ok    : %s (%d bytes)" % ( TONE, os.path.getsize( TONE ) ) )
    else:
        log( f, "generating 5-min tone ..." )
        gen_tone( TONE, SECS )
        log( f, "tone written    : %s (%d bytes)" % ( TONE, os.path.getsize( TONE ) ) )

    # ---- watch the sound card's HID (relayed media keys) ----------------
    try:
        hid_fd = os.open( "/dev/%s" % hid_sc, os.O_RDONLY | os.O_NONBLOCK )
    except OSError as e:
        hid_fd = None
        log( f, "WARNING: cannot open %s (%s) — key relay not watched" % ( hid_sc, e ) )

    hid_events = []
    stop_hid = [False]
    def hid_reader():
        while not stop_hid[0]:
            try:
                rpt = os.read( hid_fd, 16 )
                hid_events.append( ( time.monotonic() - T0, rpt.hex() ) )
                log( f, "HID report from sound card: %s" % rpt.hex() )
            except BlockingIOError:
                time.sleep( 0.05 )
            except OSError:
                break
    if hid_fd is not None:
        import threading
        threading.Thread( target = hid_reader, daemon = True ).start()

    # ---- capture FIRST, then playback (learned the hard way) ------------
    cap = os.path.join( outdir, "capture.wav" )
    log( f, "starting capture: arecord %s" % cap )
    arec = subprocess.Popen( [ "arecord", "-D", rec_dev, "-f", "S16_LE",
                               "-c", "2", "-r", "44100", "-d", str( SECS + 10 ),
                               "-t", "wav", cap ],
                             stderr = subprocess.DEVNULL )
    time.sleep( 2 )

    log( f, "starting playback: aplay %s" % TONE )
    aplay = subprocess.Popen( [ "aplay", "-D", play_dev, TONE ],
                              stderr = subprocess.DEVNULL )
    t0play = time.monotonic()

    # ---- inject NEXT_TRACK every 20 s of playback -----------------------
    n_inj = 0
    next_at = INJECT_EVERY
    while ( aplay.poll() is None ) and ( next_at <= SECS - 5 ):
        if ( time.monotonic() - t0play ) >= next_at:
            n_inj += 1
            log( f, "injecting car NEXT_TRACK (#%d)" % n_inj )
            r = subprocess.run( [ sys.executable, EMU,
                                  "--send", "NEXT_TRACK", "--no-tail" ],
                                capture_output = True, text = True )
            log( f, "  headunit_emu rc=%d %s" % ( r.returncode,
                  ( r.stdout or r.stderr ).strip()[:120] ) )
            next_at += INJECT_EVERY
        time.sleep( 0.2 )

    aplay.wait()
    log( f, "playback ended (rc=%d)" % aplay.returncode )
    try:
        arec.wait( timeout = 30 )
    except subprocess.TimeoutExpired:
        arec.kill()
    log( f, "capture ended (rc=%s)" % arec.returncode )

    stop_hid[0] = True
    if hid_fd is not None:
        os.close( hid_fd )

    presses = [ e for e in hid_events if e[1] not in ( "0000", "" ) ]
    log( f, "SUMMARY: injections=%d  hid_events=%d (presses=%d)  capture=%s (%d bytes)"
            % ( n_inj, len( hid_events ), len( presses ),
                cap, os.path.getsize( cap ) if os.path.exists( cap ) else 0 ) )
    log( f, "pull for analysis: %s and %s" % ( cap, uart ) )
    f.close()

if __name__ == "__main__":
    main()
