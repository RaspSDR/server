/*
 The IQ data stream carries a GPS timestamp per block, computed from a 48-bit
 tick counter read at the last GPS solution and a tick stamp for the block
 itself. Only the second one is missing (rx/data_pump.cpp stamps every block 0
 because nothing supplies it), and that is not a zero-length difference:
 time_diff48() measures across the wrap, so an absent stamp used to make the
 header claim a block was up to 2^48 ticks away from the solution. This pins
 both the wrap arithmetic and the rule that an unstamped block gets no offset.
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
    // the wrap the counter arithmetic relies on: a counter that has gone past
    // the solution value measures forward, one that has not measures the rest
    REQUIRE((time_diff48(1000ULL, 900ULL)) == (100ULL));
    REQUIRE((time_diff48(900ULL, 1000ULL)) == (TICK48_MAX - 100ULL));
    REQUIRE((time_diff48(0ULL, 0ULL)) == (0ULL));

    // a real tick pair around a PPS capture: 1 s of a 122.88 MHz clock
    const u64_t solution = 0x0000c0000000ULL;
    REQUIRE((time_diff48(solution + 122880000ULL, solution)) == (122880000ULL));
    REQUIRE((time_diff48_stamp(solution + 122880000ULL, solution)) == (122880000ULL));
    // the counter is monotonic, so a stamp that is *behind* the solution value
    // is not a negative distance: it reads as the rest of the 48-bit range
    REQUIRE((time_diff48_stamp(solution - 122880000ULL, solution)) == (TICK48_MAX - 122880000ULL));

    // an absent stamp is not a distance from zero. The old expression produced
    // 2^48 - solution ticks, which at an HF clock is days, and the caller wraps
    // it with fmod() into a plausible looking GPS second of the week.
    REQUIRE((time_diff48(0ULL, solution)) == (TICK48_MAX - solution));
    const double adc_base = 122880000.0;
    const double bogus_sec = (double)(TICK48_MAX - solution) / adc_base;
    REQUIRE((bogus_sec > (7 * 24 * 3600.0)));
    REQUIRE((time_diff48_stamp(0ULL, solution)) == (0ULL));

    // whatever the solution value, an unstamped block contributes nothing
    const u64_t cases[] = { 0ULL, 1ULL, 4096ULL, solution, TICK48_MAX, TICK48_MAX - 1ULL };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        REQUIRE((time_diff48_stamp(0ULL, cases[i])) == (0ULL));

    // and a stamp of 1 tick is still a real measurement, not "absent"
    REQUIRE((time_diff48_stamp(1ULL, 0ULL)) == (1ULL));

    printf("timing_ticks: OK\n");
    return 0;
}
