/*
 * compat.h — Pico/UART shim so the iAP protocol code (ported verbatim from
 * ~/tlx_project/usb_gadget/all-in-one/daemon) compiles unchanged on TinyUSB.
 *
 * The daemon's own compat.h shimmed Zephyr's LOG_* macros to stderr for
 * Linux userspace; this one shims the same macro names to the UART printf
 * this project already logs over (see ../main.c) — no USB-CDC, since the USB
 * port is fully committed to iPod HID+Audio emulation.
 */
#ifndef IAP_COMPAT_H
#define IAP_COMPAT_H

#include <stdio.h>
#include <stdint.h>

/* Verbosity gate — flip to 0 to silence [dbg] lines once the handshake is
 * confirmed working; kept on by default since this is bring-up code.
 *
 * Was 0 (muted) for the A/B test that confirmed blocking UART writes caused
 * the head-unit audio cracking (see IMPLEMENTATION_PLAN.md), then flipped
 * back to 1 once src/async_uart_log.c made UART output non-blocking
 * (DMA-backed) to validate that fix. That test only ever exercised a
 * one-shot IDPS handshake (tools/fake_car.py / bench captures) - it never
 * produced the sustained per-frame ExtRemote status polling a real head
 * unit generates continuously during playback. 2026-08-29: a real head-unit
 * test with the iAP layer live showed heavy audio noise throughout
 * playback, absent from bench captures - same root cause as the heartbeat
 * bug (a printf's cost, even non-blocking on the wire, stalling tud_task()
 * long enough to miss consecutive ISO frames), just retriggered continuously
 * by real per-packet traffic instead of a 5s timer. Muted back to 0 - this
 * is no longer bring-up code needing every packet traced. */
#define IAPD_VERBOSE 0

#define LOG_DBG(fmt, ...) \
    do { if (IAPD_VERBOSE) printf("[dbg] " fmt "\n", ##__VA_ARGS__); } while (0)
#define LOG_INF(fmt, ...) printf("[inf] " fmt "\n", ##__VA_ARGS__)
#define LOG_WRN(fmt, ...) printf("[wrn] " fmt "\n", ##__VA_ARGS__)
#define LOG_ERR(fmt, ...) printf("[err] " fmt "\n", ##__VA_ARGS__)

#endif /* IAP_COMPAT_H */
