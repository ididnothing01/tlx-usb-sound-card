/* audio_source.c — fills ISO IN packets for the car-facing port.
 *
 * Ported from board B's audio_source.c. Two modes, selected at build time:
 *
 *   TONE_TEST=1  synthetic 1000 Hz sine, phase-continuous across fills,
 *                identical on L and R. This is the M5 bring-up signal: the
 *                head unit (or the Pi's arecord) must see a clean tone before
 *                any real audio path is trusted.
 *   TONE_TEST=0  real audio from the ring. Silence when the producer stops is
 *                handled by ring_read()'s own underrun zero-fill, not by an
 *                "is the producer alive" gate — see the comment on
 *                audio_source_fill() for why that gate deadlocks.
 *
 * Board B used sinf() from libm. We link -lm, but a 64-entry table with a
 * phase accumulator is smaller and keeps the ISR path free of soft-float
 * transcendentals — audio_source_fill() runs in the USB interrupt.
 *
 * There is deliberately NO local mute. Board B's comment records why: it used
 * to silence its own output when the car's transport buttons paused, while the
 * phone kept playing, so the car's display and the phone's UI disagreed with
 * the actual audio. The phone is the single source of truth.
 */
#include <string.h>
#include "audio_source.h"
#include "ring.h"

void audio_source_init( void )
{
}

/* Shared by the TONE_TEST output path and the RING_SELFTEST producer, so both
 * generate the identical signal. */
#define TONE_HZ     1000u
#define TONE_RATE   44100u
#define TONE_AMP    12000

#if TONE_TEST

/* 1000 Hz at 44100 Hz = 44.1 samples per cycle — not an integer, so a fixed
 * 44-entry table would drift the phase. Instead keep a 32-bit phase
 * accumulator over the full cycle: a table of 64 points, index = phase >> 26.
 * Phase advances by (2^32 * 1000 / 44100) per sample. */

/* 64 points spanning ONE full cycle: sine64[k] = TONE_AMP*sin(2*pi*k/64).
 *
 * The first version of this table was wrong — it was a 72-point sine sampled
 * at 64 entries, so it did not close: sine64[63] was -8250 and wrapped to
 * sine64[0] = 0, a 9509-count step once per table wrap. On the bench that
 * showed up as a clean 1000 Hz fundamental with ~20k single-sample spikes and
 * strong 2/3/4 kHz harmonics. Keep the invariant: sine64[0] == 0,
 * sine64[32] == 0, sine64[16] == +TONE_AMP, sine64[48] == -TONE_AMP, and the
 * largest adjacent step is TONE_AMP*sin(2*pi/64) = 1176. */
static const int16_t sine64[64] = {
        0,   1176,   2341,   3483,   4592,   5657,   6667,   7613,
     8485,   9276,   9978,  10583,  11087,  11483,  11769,  11942,
    12000,  11942,  11769,  11483,  11087,  10583,   9978,   9276,
     8485,   7613,   6667,   5657,   4592,   3483,   2341,   1176,
        0,  -1176,  -2341,  -3483,  -4592,  -5657,  -6667,  -7613,
    -8485,  -9276,  -9978, -10583, -11087, -11483, -11769, -11942,
   -12000, -11942, -11769, -11483, -11087, -10583,  -9978,  -9276,
    -8485,  -7613,  -6667,  -5657,  -4592,  -3483,  -2341,  -1176,
};

static uint32_t tone_phase;

void audio_source_fill( uint8_t *dst, uint16_t len )
{
    int16_t *s = (int16_t *)dst;
    uint32_t n = len / 4u;                       /* whole L+R frames */
    uint32_t step = (uint32_t)( ( (uint64_t)TONE_HZ << 32 ) / TONE_RATE );

    for( uint32_t i = 0; i < n; i++ )
    {
        int16_t v = sine64[tone_phase >> 26];
        s[2 * i]     = v;                        /* L */
        s[2 * i + 1] = v;                        /* R */
        tone_phase += step;
    }
}

#else

/* RING_SELFTEST=1 feeds the ring from the same 1 kHz tone generator, from the
 * main loop, so ring_write()/ring_read() are exercised before J1 (M3) exists
 * to produce real audio. The tone is generated in ~2.9 ms chunks to mimic the
 * phone-side ISO OUT cadence. Set to 0 once J1 fills the ring for real. */
#ifndef RING_SELFTEST
#define RING_SELFTEST 0
#endif

#if RING_SELFTEST
static const int16_t sine64[64] = {
        0,   1176,   2341,   3483,   4592,   5657,   6667,   7613,
     8485,   9276,   9978,  10583,  11087,  11483,  11769,  11942,
    12000,  11942,  11769,  11483,  11087,  10583,   9978,   9276,
     8485,   7613,   6667,   5657,   4592,   3483,   2341,   1176,
        0,  -1176,  -2341,  -3483,  -4592,  -5657,  -6667,  -7613,
    -8485,  -9276,  -9978, -10583, -11087, -11483, -11769, -11942,
   -12000, -11942, -11769, -11483, -11087, -10583,  -9978,  -9276,
    -8485,  -7613,  -6667,  -5657,  -4592,  -3483,  -2341,  -1176,
};

/* One chunk = 128 stereo frames = 512 bytes, ~2.9 ms at 44100. */
#define ST_CHUNK_FRAMES 128u
static uint8_t st_buf[ST_CHUNK_FRAMES * 4u];

/* Level-servo producer, paced by the consumer.
 *
 * The real system's producer is the phone, steered by a feedback endpoint; the
 * consumer is J3's SOF at exactly 44100 frames/s. Until J1 exists, this stands
 * in: it keeps the ring topped up and lets the consumer set the rate.
 *
 * TWO RULES, both learned the hard way on the bench (2026-11-27):
 *
 * 1. NEVER produce more than the consumer drains per tick. An earlier version
 *    wrote in 128-frame chunks until the level hit a target. 441 is not a
 *    multiple of 128, so it alternated 384/512 and averaged 448/tick -- 16%
 *    faster than the 441/tick drain. The ring crept to full, ring_write()
 *    lapped the reader, ring_read() resynced half a ring back, and the host
 *    heard a phase jump every 72 ms (3175 frames, exactly the lap period).
 *
 * 2. NEVER assume the main loop runs at exactly 100 Hz. Each iteration is
 *    Delay_Ms(10) PLUS tud_task() and this pump, so the real rate is 90-95 Hz
 *    depending on USB activity. A producer that emits a fixed 441 frames per
 *    call therefore runs at 91% of the consumer and the ring starves -- the
 *    opposite failure, measured as bursts of zeros in the capture.
 *
 * So: rate-match against what the CONSUMER actually took, not against the
 * nominal tick. s_consumed is advanced by the consumer side, so the producer
 * emits exactly as many frames as have been drained since the last call. That
 * is self-correcting by construction -- if the loop is slow, more was drained
 * and more is produced; if fast, less. No loop-rate assumption at all.
 *
 * CRITICAL: no separate carry accumulator. st_produced only advances in whole
 * 128-frame chunks, so the un-emitted remainder is ALREADY implicit in
 * (consumed - st_produced). Adding a carry on top double-counts it, which made
 * st_produced overtake consumed; the unsigned subtraction then underflowed to
 * ~4.29e9, the chunk loop ran 33.5 million times, the main loop never returned,
 * tud_task() starved and the host dropped the device. That was the crash on
 * 2026-11-27. The bound below is the belt-and-braces guard against any future
 * recurrence: never emit more than one ring's worth in a single call.
 *
 * The level check is a floor, not a target: produce drained frames, but never
 * let the ring fall below ST_FLOOR_PCT (which would mean the consumer is
 * running ahead of anything this producer can fix).
 */
#define ST_FLOOR_PCT 25u

static uint32_t st_phase;
static uint32_t st_produced;  /* frames this producer has written */

/* Prefill target. The consumer drains 441 frames (10 ms) per loop tick and the
 * ring only holds 1024 (23.2 ms), so keeping it at exactly the drained amount
 * leaves no margin: any tick where the producer is late -- and it is always
 * slightly late, since ring_read() runs in the USB ISR while this runs in the
 * main loop -- drains the ring and the host hears zeros. Measured as 1.15% of
 * the capture in gaps of 9-456 frames.
 *
 * So run the ring HIGH: top it up to ST_PREFILL_PCT whenever it falls below
 * ST_REFILL_PCT. That gives ~2 ticks (20 ms) of cushion instead of ~0. The
 * producer still emits at the consumer's average rate (it only ever replaces
 * what was drained), so the extra depth is a one-time prefill, not extra
 * throughput -- it cannot creep, because the refill trigger is a level, and
 * the amount written is bounded by the target. */
#define ST_REFILL_PCT  75u
#define ST_PREFILL_PCT 95u

void audio_source_selftest_pump( void )
{
    int16_t *s = (int16_t *)st_buf;
    uint32_t step = (uint32_t)( ( (uint64_t)TONE_HZ << 32 ) / TONE_RATE );

    /* How much has the consumer taken since we last topped up?
     *
     * SIGNED on purpose. Prefill (below) can legitimately write more frames
     * than have been consumed so far, leaving st_produced ahead of consumed
     * until the consumer catches up. With unsigned arithmetic that difference
     * wraps to ~4.29e9 and the chunk loop runs 33 million times -- the crash
     * of 2026-11-27. Clamping a negative difference to zero makes "we are
     * ahead of the consumer" mean "write nothing", which is correct. */
    int32_t owed = (int32_t)( ring_frames_consumed() - st_produced );
    if( owed < 0 ) owed = 0;

    /* Below the refill trigger, top the ring UP TO the prefill level -- i.e.
     * add (target - current_level) frames, NOT (target) frames. Writing a flat
     * target on top of a partly-full ring overflows it: simulating that
     * variant reached 119% of ring capacity on 22% of ticks, which laps the
     * reader and produces the phase jumps seen earlier.
     *
     * The level MUST come from ring_level_pct() (s_written - s_read), not from
     * (st_produced - consumed). Those two counters diverge permanently after
     * the first underrun, because s_consumed_frames advances on every read
     * including the zero-filled part while st_produced only counts real
     * writes. Using the difference as a "level" made the servo stop working
     * after the first gap, which is why the gaps persisted. */
    if( ring_level_pct() < ST_REFILL_PCT )
    {
        uint32_t const ring_frames = RING_HALFWORDS / 2u;
        uint32_t const cur  = ring_frames * ring_level_pct() / 100u;
        uint32_t const tgt  = ring_frames * ST_PREFILL_PCT / 100u;
        int32_t  const add  = ( tgt > cur ) ? (int32_t)( tgt - cur ) : 0;
        if( add > owed ) owed = add;
    }

    /* Never write more than the ring can hold. */
    if( owed > (int32_t)( RING_HALFWORDS / 2u ) ) owed = (int32_t)( RING_HALFWORDS / 2u );

    uint32_t chunks = (uint32_t)owed / ST_CHUNK_FRAMES;

    for( uint32_t c = 0; c < chunks; c++ )
    {
        for( uint32_t i = 0; i < ST_CHUNK_FRAMES; i++ )
        {
            int16_t v = sine64[st_phase >> 26];
            s[2 * i]     = v;
            s[2 * i + 1] = v;
            st_phase += step;
        }
        ring_write( st_buf, sizeof(st_buf) );
        st_produced += ST_CHUNK_FRAMES;
    }
}
#endif /* RING_SELFTEST */

void audio_source_fill( uint8_t *dst, uint16_t len )
{
    /* Always read; ring_read() zero-fills and counts an underrun for whatever
     * is not there. Do NOT gate this on ring_is_active(): that flag means "the
     * producer wrote recently", and a producer that is keeping the ring at its
     * target level writes only intermittently by design. Gating on it caused a
     * deadlock on the bench (2026-11-27): the producer stopped at lvl=50%, the
     * flag expired 300 ms later, the consumer emitted silence forever, so the
     * level never fell and the producer never resumed. The ring's own
     * underrun accounting is the correct signal, and it is what board B's
     * audio_link_rx_read() does. */
    ring_read( dst, len );
}

#endif /* TONE_TEST */
