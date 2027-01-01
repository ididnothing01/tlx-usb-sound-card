#ifndef BRIDGE_AUDIO_SOURCE_H_
#define BRIDGE_AUDIO_SOURCE_H_

#include <stdint.h>

/* Fills `len` bytes (even) of interleaved S16LE stereo into `dst`.
 *
 * Called from the ISO IN refill path, i.e. USB interrupt context on J3, once
 * per 1 ms frame. Must not printf, allocate, or block.
 *
 * TONE_TEST=1 -> synthetic 1000 Hz sine (M5 bring-up signal)
 * TONE_TEST=0 -> ring contents, or silence when the producer is idle
 */
void audio_source_fill( uint8_t *dst, uint16_t len );

void audio_source_init( void );

/* RING_SELFTEST=1 only: generate and push one ~2.9 ms chunk into the ring.
 * Call from the main loop at roughly that rate. Stands in for the J1
 * producer until M3 exists, so the ring path is exercised on real hardware. */
void audio_source_selftest_pump( void );

#endif /* BRIDGE_AUDIO_SOURCE_H_ */
