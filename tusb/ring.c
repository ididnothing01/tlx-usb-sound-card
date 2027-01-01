/* ring.c — in-SRAM audio ring. See ring.h for the policy and its provenance.
 *
 * Concurrency: one producer, one consumer, no lock. `s_written` is written
 * only by the producer (USB ISR); `s_read` only by the consumer (also USB
 * ISR on J3, but a different endpoint's completion, so the two can interleave
 * — hence both are volatile and each is single-writer).
 *
 * The 32-bit counters deliberately wrap. `written - read` in unsigned
 * arithmetic gives the correct distance across a wrap, which is why the
 * overrun test is `avail > RING_HALFWORDS` rather than a comparison of the
 * raw counters.
 */
#include <string.h>
#include "ring.h"
#include "ch32v20x.h"

/* Halfword-indexed, matching board B: the consumer wants interleaved S16LE
 * and a halfword index makes the mask wrap free. */
static uint16_t s_buf[RING_HALFWORDS];

static volatile uint32_t s_written;   /* halfwords produced since init() */
static volatile uint32_t s_read;      /* halfwords consumed since init() */

static volatile uint32_t s_underrun;
static volatile uint32_t s_overrun;

/* Stereo frames the consumer has REQUESTED (not necessarily received). See
 * ring_frames_consumed(). */
static volatile uint32_t s_consumed_frames;

static volatile uint32_t s_tick;              /* 10 ms ticks, from ring_tick() */
static volatile uint32_t s_active_until;      /* tick value at which we go idle */

/* No free-running hardware clock is available here: Delay_Init() reprograms
 * SysTick on every call (vendor/debug.c:47-55), so SysTick->CNT is not
 * monotonic across a Delay_Us(). Time therefore comes from the main loop via
 * ring_tick(), which runs every 10 ms inside pump_ms(). Single writer (main
 * loop), read by the ISR side — safe without locking. */
#define ACTIVE_TICKS 30u   /* 30 x 10 ms = 300 ms */

void ring_init( void )
{
    memset( s_buf, 0, sizeof(s_buf) );
    s_written = 0;
    s_read    = 0;
    s_underrun = 0;
    s_overrun  = 0;
    s_consumed_frames = 0;
    s_tick          = 0;
    s_active_until  = 0;
}

void ring_write( const uint8_t *src, uint16_t len )
{
    if( len == 0u ) return;

    uint16_t n = (uint16_t)( len / 2u );          /* halfwords */
    uint32_t w = s_written;

    uint16_t const *in = (uint16_t const *)src;
    uint32_t pos = w & RING_MASK;
    for( uint16_t i = 0; i < n; i++ )
    {
        s_buf[pos] = in[i];
        pos = ( pos + 1u ) & RING_MASK;
    }

    s_written = w + n;

    /* Deliberately does NOT touch s_read, even when the write just lapped the
     * consumer. s_read is the CONSUMER's variable; having the producer adjust
     * it would make it two-writer (both run in USB ISR context on different
     * endpoints and can interleave), and ring_read()'s trailing
     * `s_read = read + n_avail` would clobber the adjustment anyway. The lap
     * is caught on the read side by the `avail > RING_HALFWORDS` resync below,
     * which is board B's design. */

    /* Producer wrote: keep the "active" window open. Written from the ISR,
     * read by is_active() in the same or the other context — a single 32-bit
     * store, so no tearing on RV32. */
    s_active_until = s_tick + ACTIVE_TICKS;
}

void ring_read( uint8_t *dst, uint16_t len )
{
    uint16_t n = (uint16_t)( len / 2u );
    uint16_t *out = (uint16_t *)dst;

    uint32_t written = s_written;
    uint32_t read    = s_read;
    uint32_t avail   = written - read;

    /* The producer lapped us by a whole ring or more (first read after a long
     * idle, or a stalled consumer). `read` points at long-overwritten data, so
     * resync to half a ring behind "now" instead of emitting stale samples.
     * This is also what absorbs the producer coming and going, so no extra
     * discontinuity handling is needed anywhere. */
    if( avail > RING_HALFWORDS )
    {
        s_overrun++;
        read  = written - ( RING_HALFWORDS / 2u );
        avail = RING_HALFWORDS / 2u;
    }

    uint32_t pos = read & RING_MASK;
    uint16_t n_avail = ( avail < n ) ? (uint16_t)avail : n;

    for( uint16_t i = 0; i < n_avail; i++ )
    {
        out[i] = s_buf[pos];
        pos = ( pos + 1u ) & RING_MASK;
    }
    for( uint16_t i = n_avail; i < n; i++ )
    {
        out[i] = 0u;                  /* underrun: emit silence */
    }

    if( n_avail < n ) s_underrun++;

    s_read = read + n_avail;
    s_consumed_frames += n / 2u;   /* full request, incl. zero-filled part */
}

void ring_prime( void )
{
    /* Start the consumer at mid-ring rather than at zero. Without this the
     * first read sees avail > RING_HALFWORDS, takes the overrun path and
     * counts a spurious event that pollutes the drift measurement. */
    uint32_t written = s_written;
    s_read = ( written > RING_HALFWORDS / 2u ) ? ( written - RING_HALFWORDS / 2u ) : 0u;
}

uint16_t ring_avail( void )
{
    uint32_t avail = s_written - s_read;
    if( avail > RING_HALFWORDS ) avail = RING_HALFWORDS;
    return (uint16_t)avail;
}

uint8_t ring_level_pct( void )
{
    return (uint8_t)( ( (uint32_t)ring_avail() * 100u ) / RING_HALFWORDS );
}

bool ring_is_active( void )
{
    /* Signed comparison so the tick wraparound is handled: (int32_t)(a - b)
     * is positive iff a is "after" b within half the 32-bit range. */
    return (int32_t)( s_active_until - s_tick ) > 0;
}

void ring_tick( void )
{
    s_tick++;
}

uint32_t ring_ms( void )
{
    /* RING_HALFWORDS halfwords = RING_HALFWORDS/2 stereo frames, at 44100. */
    return (uint32_t)( ( (uint64_t)( RING_HALFWORDS / 2u ) * 1000u ) / 44100u );
}

void ring_get_stats( ring_stats_t *out )
{
    if( !out ) return;
    out->underrun = s_underrun;
    out->overrun  = s_overrun;
    out->level_pct = ring_level_pct();
}

uint32_t ring_frames_consumed( void )
{
    /* Advances by the full REQUESTED amount on every read, including the part
     * that had to be zero-filled. That is deliberate: the producer needs to
     * know how much the consumer asked for, not how much the ring happened to
     * have. Using s_read here instead would stall the producer exactly during
     * an underrun -- s_read only advances by n_avail, so a starved consumer
     * would report "no progress" and the producer would never catch up. */
    return s_consumed_frames;
}
