/*
 The receiver puts a GPS second on every IQ block, and the GPS page prints the
 day and time of the solution, so both have to say where in the GPS week an
 instant falls. gpsd reports that instant as Unix seconds, which are counted from
 a Thursday and from a different epoch, so folding them by modulo 604800 lands
 three days away from the GPS week the PPS edges actually fall on -- samples look
 perfectly spaced either way, and nothing short of an antenna shows the
 difference. This pins the conversion for the exact instant it was found at: a
 receiver that reported a gpssec of 523734 was reporting seconds since a Thursday.
*/

#include "gps/gps_time.h"
#include "test_assert.h"

#include <math.h>
#include <stdio.h>

#define SEC_DAY 86400.0

// 2026-12-30 01:24:50 UTC, the instant a stamped web-888 was read reporting
// gpssec=523734 for samples that were really at 264308 GPS seconds.
#define FIX_UNIX 1798593890.0
#define FIX_LEAP 18

// A Unix second needs 31 bits, and float values around 1.8e9 are 128 seconds
// apart, so an unsuffixed decimal literal of this size stops being the instant it
// names before the code under test ever sees it. That is what
// -fsingle-precision-constant does to every such literal; this tree no longer
// builds with it. The assert is here so that if the option comes back the build
// fails with this message instead of sending the failures below to the arithmetic
// they were about.
static_assert(sizeof(FIX_UNIX) == sizeof(double),
    "a Unix second is 31 bits and does not fit a float");

int main() {
    printf("gps_time: naming a second on the GPS week\n");

    // ---- the epoch itself ----
    REQUIRE(gps_sec_since_epoch(GPS_UNIX_EPOCH, 0) == 0.0);
    REQUIRE(gps_sec_in_week(GPS_UNIX_EPOCH, 0) == 0.0);
    REQUIRE(gps_day_in_week(GPS_UNIX_EPOCH, 0) == 0); // 1980-01-06 was a Sunday
    REQUIRE(gps_sec_in_day(GPS_UNIX_EPOCH, 0) == 0.0);

    // a whole week later is the same place in the week
    REQUIRE(gps_sec_in_week(GPS_UNIX_EPOCH + GPS_WEEK_SEC, 0) == 0.0);
    REQUIRE(gps_day_in_week(GPS_UNIX_EPOCH + GPS_WEEK_SEC, 0) == 0);

    // ---- the instant that was seen wrong ----
    double week_sec = gps_sec_in_week(FIX_UNIX, FIX_LEAP);
    REQUIRE(fabs(week_sec - 264308.0) < 1e-6);

    // the seconds gpsd was handing over, folded by the week length, are what the
    // receiver published: three days and the leap offset late
    double naive = FIX_UNIX - GPS_WEEK_SEC * floor(FIX_UNIX / GPS_WEEK_SEC);
    REQUIRE(fabs(naive - 523490.0) < 1e-6);
    REQUIRE(week_sec < GPS_WEEK_SEC / 2); // a Wednesday is in the first half of the week

    // Wednesday is the fourth day of a week that starts on Sunday
    REQUIRE(gps_day_in_week(FIX_UNIX, FIX_LEAP) == 3);
    REQUIRE(gps_sec_in_day(FIX_UNIX, FIX_LEAP) == 1 * 3600.0 + 24 * 60.0 + 50.0 + FIX_LEAP);

    // and the three views agree with each other
    REQUIRE(fabs(gps_sec_in_day(FIX_UNIX, FIX_LEAP) - (week_sec - 3 * SEC_DAY)) < 1e-6);

    // ---- the leap offset is applied exactly once ----
    double no_leap = gps_sec_in_week(FIX_UNIX, 0);
    REQUIRE(fabs((week_sec - no_leap) - (double)FIX_LEAP) < 1e-6);

    // ---- week rollover: the second wraps, the day wraps with it ----
    double just_before = gps_sec_in_week(GPS_UNIX_EPOCH + GPS_WEEK_SEC - 1.0, 0);
    REQUIRE(fabs(just_before - (GPS_WEEK_SEC - 1.0)) < 1e-6);
    REQUIRE(gps_day_in_week(GPS_UNIX_EPOCH + GPS_WEEK_SEC - 1.0, 0) == 6);
    REQUIRE(gps_day_in_week(GPS_UNIX_EPOCH + GPS_WEEK_SEC, 0) == 0);

    // ---- not every number is a solution time ----
    // a zeroed fix from gpsd
    REQUIRE(gps_sec_since_epoch(0.0, 0) < 0.0);
    REQUIRE(gps_sec_in_week(0.0, 0) < 0.0);
    REQUIRE(gps_day_in_week(0.0, 0) == -1);
    REQUIRE(gps_sec_in_day(0.0, 0) < 0.0);

    // a time before the GPS epoch cannot be placed in a GPS week
    REQUIRE(gps_day_in_week(GPS_UNIX_EPOCH - 1.0, 0) == -1);
    REQUIRE(gps_sec_in_week(GPS_UNIX_EPOCH - 1.0, 0) < 0.0);

    // and the invalid answer stays invalid when a leap offset is added to it
    REQUIRE(gps_day_in_week(0.0, FIX_LEAP) == -1);

    // Nothing is asserted about a NaN. The range test does refuse one in plain
    // C, but the tree builds with -ffast-math, which lets the compiler assume
    // there are none anywhere, so the behaviour is not something this build can
    // describe. What a caller can produce by mistake is out of range, and that is
    // what is pinned.

    // ---- the seconds have to be usable as the stamp base ----
    // a second in the week is what rx/iq_stamp.h accepts; the naive fold is too,
    // so the range alone is not enough to tell them apart -- only the day is
    REQUIRE(gps_day_in_week(FIX_UNIX, FIX_LEAP) == 3);

    printf("PASS gps_time\n");
    return 0;
}
