/* ring.h — in-SRAM audio ring for the single-chip bridge.
 *
 * Replaces board B's audio_link_rx.{c,h}. On the two-board system this ring
 * was filled by a PIO program receiving a strobe-framed serial link; here the
 * producer is whichever USB port carries phone audio (J1, M3) and the
 * consumer is the car-facing ISO IN endpoint on J3 (M5).
 *
 * The CONSUMER POLICY is ported verbatim from board B, because it was tuned
 * against real head units and the comments there record why each branch
 * exists:
 *   - underrun  -> copy what exists, zero-fill the rest, count it
 *   - overrun   -> resync to half a ring behind "now", count it
 *   - prime()   -> start the consumer at mid-ring so the first read does not
 *                  take the overrun path and log a spurious event
 *
 * Geometry differs. Board B had 32 KB for a 186 ms ring; we have ~5 KB of
 * headroom in 20 KB SRAM, so the ring is 4 KB = 2048 halfwords = 1024 stereo
 * frames = 23 ms. That is the same depth as board B's *original* 8-chunk ring,
 * which its own comment says "only deferred drift rather than absorbing it".
 * At 23 ms the ring is a jitter buffer, not a drift buffer — the drift job
 * belongs to the feedback endpoint on the phone side, which is M3's problem.
 *
 * Indexing is by 16-bit halfword, matching board B, so every consumer sees
 * interleaved S16LE L/R with no translation.
 */
#ifndef BRIDGE_RING_H_
#define BRIDGE_RING_H_

#include <stdint.h>
#include <stdbool.h>

/* 4 KB: 2048 halfwords, power of two so the mask wrap is free. */
#define RING_HALFWORDS 2048u
#define RING_MASK      ( RING_HALFWORDS - 1u )
#define RING_BYTES     ( RING_HALFWORDS * 2u )

void ring_init( void );

/* Producer side. Called by whatever fills the ring (M3: the phone-facing ISO
 * OUT completion). `len` is bytes of interleaved S16LE, must be even.
 * Single-writer discipline: only the producer ISR may call this, and it is
 * the only place `s_written` advances. */
void ring_write( const uint8_t *src, uint16_t len );

/* Consumer side. Copies `len` bytes (even) of the oldest unread audio into
 * `dst`, zero-filling and counting an underrun for any part not yet
 * available. Called from the J3 ISO IN refill path. */
void ring_read( uint8_t *dst, uint16_t len );

/* Point the consumer at mid-ring. Call at stream start (SET_INTERFACE alt=1)
 * before the first packet is armed. */
void ring_prime( void );

/* Fill level 0..100, for the diagnostic line. */
uint8_t ring_level_pct( void );

/* Halfwords currently readable, clamped to [0, RING_HALFWORDS]. This is the
 * control variable for the phone-side feedback loop (uac2_sink.c): ring_write()
 * runs in the J1 ISR and is the only writer of s_written, ring_read() runs in
 * the J3 ISR and is the only writer of s_read, and the two interrupts do not
 * nest on this core, so the difference is always a consistent snapshot.
 * Clamped because an idle consumer lets the producer lap it, which would
 * otherwise read as a huge unsigned value. */
uint16_t ring_avail( void );

/* True if the producer wrote something within the last ~300 ms. */
bool ring_is_active( void );

/* Advance the software clock by one 10 ms step. Call from the main loop's
 * 10 ms pump — this build has no free-running hardware timer (Delay_Init
 * reprograms SysTick), so time is driven from ring_tick(). */
void ring_tick( void );

/* Ring depth in milliseconds — the conversion factor for turning an
 * under/overrun event interval into a crystal mismatch in ppm. */
uint32_t ring_ms( void );

typedef struct {
    uint32_t underrun;   /* reads that had to zero-fill      */
    uint32_t overrun;    /* times the producer lapped us     */
    uint8_t  level_pct;
} ring_stats_t;

void ring_get_stats( ring_stats_t *out );

/* Total stereo frames the consumer has taken since ring_init(), including
 * underrun zero-fill (i.e. it advances with every ring_read() call, whether or
 * not data was available). A producer that emits exactly
 * (this - last_seen) frames per call is rate-matched to the consumer with no
 * assumption about how often it is called. */
uint32_t ring_frames_consumed( void );

#endif /* BRIDGE_RING_H_ */
