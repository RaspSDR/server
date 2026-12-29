/*
 The IQ data stream carries a GPS timestamp per block: the sample clock tick the
 block was sampled at, measured against the tick of the PPS edge the last GPS
 solution names (rx/rx_sound.cpp). The two halves come from different places, so
 the distance between them is not a counter subtraction: a block sits in the DMA
 pipeline *behind* that edge, and a missing half is not a distance at all. The
 wrap arithmetic this used to do (time_diff48) turned both of those into a large
 positive number of ticks, which fmod() folded into a plausible looking GPS
 second. This pins the signed rule and the "absent" convention.
*/

#include "timing.h"
#include "types.h"
#include "test_assert.h"

#include <stdarg.h>
#include <stdio.h>
#include <unistd.h>

#define TICK48_MAX 0x0000ffffffffffffULL

// the parts of the server support/timing.cpp needs for the spin helpers, none
// of which the checks below use
void* _TaskSleep(const char* reason, u64_t usec, u4_t* wakeup_test) {
    return NULL;
}

u4_t timer_ms() {
    return 0;
}

u4_t timer_us() {
    return 0;
}

void real_printf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

void _sys_panic(const char* str, const char* file, int line) {
    fprintf(stderr, "panic: %s (%s:%d)\n", str, file, line);
    _exit(1);
}

int main() {
    // the 48-bit counter arithmetic is kept for the tick counters that are that
    // wide: a counter that has gone past the previous value measures forward, one
    // that has not measures the rest of the range
    REQUIRE((time_diff48(1000ULL, 900ULL)) == (100ULL));
    REQUIRE((time_diff48(900ULL, 1000ULL)) == (TICK48_MAX - 100ULL));
    REQUIRE((time_diff48(0ULL, 0ULL)) == (0ULL));

    // The sample clock a block is stamped with is carried unwrapped
    // (init/sample_clock.cpp), so the distance from the GPS solution is just the
    // difference of the two, in the direction it falls.
    const u64_t solution = 0x0000c0000000ULL;
    const u64_t one_sec = 122880000ULL;

    REQUIRE(time_diff_stamp(solution + one_sec, solution) == (s64_t)one_sec);
    REQUIRE(time_diff_stamp(solution, solution) == 0);

    // the ordinary case: blocks are read out of the DMA pipeline behind the PPS
    // edge the last solution names, and the negative distance is what puts them
    // at the right second. Measuring that modulo a counter width would have made
    // the block look like it was sampled days earlier.
    REQUIRE(time_diff_stamp(solution - one_sec / 2, solution) == -(s64_t)(one_sec / 2));
    REQUIRE(time_diff_stamp(solution - one_sec, solution) == -(s64_t)one_sec);

    const double adc_base = 122880000.0;
    REQUIRE((double)time_diff_stamp(solution - one_sec / 2, solution) / adc_base == -0.5);

    // ... and a solution that has gone stale reads as the seconds it is stale by,
    // not as the rest of a counter range
    REQUIRE(time_diff_stamp(solution + 100 * one_sec, solution) == (s64_t)(100 * one_sec));

    // An absent half is not a small distance from zero: either the block carries
    // no tick (no anchor, an RX chain reset, a reader that fell behind the DMA
    // ring) or the GPS path has never named an edge. Both contribute nothing.
    REQUIRE(time_diff_stamp(0ULL, solution) == 0);
    REQUIRE(time_diff_stamp(solution, 0ULL) == 0);
    REQUIRE(time_diff_stamp(0ULL, 0ULL) == 0);

    const u64_t cases[] = { 0ULL, 1ULL, 4096ULL, solution, TICK48_MAX, TICK48_MAX - 1ULL };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        REQUIRE(time_diff_stamp(0ULL, cases[i]) == 0);
        REQUIRE(time_diff_stamp(cases[i], 0ULL) == 0);
    }

    // and a stamp of 1 tick is still a real measurement, not "absent"
    REQUIRE(time_diff_stamp(1ULL, 0ULL) == 0);
    REQUIRE(time_diff_stamp(1ULL, 2ULL) == -1);
    REQUIRE(time_diff_stamp(2ULL, 1ULL) == 1);

    // what the old expression did with a missing stamp: 2^48 - solution ticks,
    // days at an HF clock, and the caller wrapped it with fmod() into a second
    // inside the current week
    REQUIRE((time_diff48(0ULL, solution)) == (TICK48_MAX - solution));
    const double bogus_sec = (double)(TICK48_MAX - solution) / adc_base;
    REQUIRE((bogus_sec > (7 * 24 * 3600.0)));

    printf("timing_ticks: OK\n");
    return 0;
}
