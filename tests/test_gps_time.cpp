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

    // ---- the offset in force at a Unix second ----
    // The receiver on the bench reported leap_seconds 0 while naming samples
    // eighteen seconds from the wrong second, because the offset gpsd applies and
    // the offset gpsd passes to a client are not the same thing: an NMEA receiver
    // never broadcasts it. So the offset has to come from the published table.
    REQUIRE(gps_leap_sec(FIX_UNIX) == 18);
    REQUIRE(gps_leap_sec(1483228800.0) == 18);      // 2017-01-01 00:00:00
    REQUIRE(gps_leap_sec(1483228799.0) == 17);      // the second before it

    // 2015-07-01 is mid-GPS-week, which is why the table is keyed by the Unix
    // second; a table keyed by week number would be wrong for two of that week
    REQUIRE(gps_leap_sec(1435708800.0) == 17);
    REQUIRE(gps_leap_sec(1435708799.0) == 16);

    // the GPS epoch, the first row that covers it, and the instant before that
    REQUIRE(gps_leap_sec(GPS_UNIX_EPOCH) == 0);
    REQUIRE(gps_leap_sec(315532800.0) == 0);        // 1980-01-01
    REQUIRE(gps_leap_sec(315532799.0) == -1);       // not covered by the table
    REQUIRE(gps_leap_sec(0.0) == -1);               // a zeroed fix
    REQUIRE(gps_leap_sec(-1.0) == -1);

    // the table names the second that was missing on the bench
    REQUIRE(fabs(gps_sec_in_week(FIX_UNIX, gps_leap_sec(FIX_UNIX)) - 264308.0) < 1e-6);

    // what the same fix looked like with the zero gpsd reported: the same
    // plausible range, eighteen seconds away, which is the whole defect
    REQUIRE(fabs(gps_sec_in_week(FIX_UNIX, 0) - 264290.0) < 1e-6);

    // a receiver that did report an offset is believed; the table is the fallback
    REQUIRE(gps_leap_sec_used(17, FIX_UNIX) == 17);
    REQUIRE(gps_leap_sec_used(0, FIX_UNIX) == 18);
    // and a time the table cannot name stays unnameable
    REQUIRE(gps_leap_sec_used(0, 0.0) == -1);

    // ---- the table itself ----
    // Rows are the instants an offset starts at, so they have to run forward and
    // step by exactly one second each: a mistyped value or a skipped row shows up
    // here as well as at the boundaries above.
    int table_n = (int)(sizeof(gps_leap_sec_table) / sizeof(gps_leap_sec_table[0]));
    REQUIRE(table_n > 1);
    for (int i = 0; i < table_n; i++) {
        REQUIRE(gps_leap_sec(gps_leap_sec_table[i].unix_sec) == gps_leap_sec_table[i].leap_sec);
        if (i > 0) {
            REQUIRE(gps_leap_sec_table[i].unix_sec > gps_leap_sec_table[i - 1].unix_sec);
            REQUIRE(gps_leap_sec_table[i].leap_sec == gps_leap_sec_table[i - 1].leap_sec + 1);
        }
    }
    // the table has to reach the instant the tests above are pinned at
    REQUIRE(gps_leap_sec_table[table_n - 1].unix_sec <= FIX_UNIX);

    // Crossing a leap second moves the GPS second by two, because Unix counts that
    // UTC day 86400 seconds while the day really had 86401. The tick grid the
    // stamps are measured on does not move that way, so a receiver that runs across
    // a leap second has to re-anchor rather than assume the two keep step.
    double across = gps_sec_in_week(1435708800.0, gps_leap_sec(1435708800.0)) -
                    gps_sec_in_week(1435708799.0, gps_leap_sec(1435708799.0));
    REQUIRE(fabs(across - 2.0) < 1e-6);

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

    // ---- the second the kernel timestamped a PPS edge at ----
    //
    // Measured on the bench: /sys/class/pps/pps0/assert holds
    // "1798624828.999998020#298", i.e. the edge lands 2 us before the second
    // boundary the disciplined clock counts, and the count moves by one per edge.
    pps_edge_t edge;

    REQUIRE(pps_edge_parse("1798624828.999998020#298\n", &edge));
    REQUIRE(edge.sec == 1798624828LL);
    REQUIRE(edge.nsec == 999998020L);
    REQUIRE(edge.seq == 298);
    REQUIRE(edge.valid);

    // the same line without the trailing newline
    REQUIRE(pps_edge_parse("1798624828.999998020#298", &edge));

    // what a caller can actually name from it: the nearest second, which is the
    // one the edge is at, and the residual
    s64_t utc_sec;
    double residual;
    REQUIRE(pps_edge_second(&edge, &utc_sec, &residual));
    REQUIRE(utc_sec == 1798624829LL);
    REQUIRE(fabs(residual + 0.000001980) < 1e-12);

    // an edge a hair the other side of the boundary names that other second
    REQUIRE(pps_edge_parse("1798624829.000002400#298\n", &edge));
    REQUIRE(pps_edge_second(&edge, &utc_sec, &residual));
    REQUIRE(utc_sec == 1798624829LL);
    REQUIRE(fabs(residual - 0.000002400) < 1e-12);

    // ---- the attribute has to be the whole attribute ----
    // A short read of a sysfs file is not a truncated timestamp to be
    // interpreted; it is a read to throw away.
    REQUIRE(!pps_edge_parse(NULL, &edge));
    REQUIRE(!pps_edge_parse("", &edge));
    REQUIRE(!pps_edge_parse("garbage\n", &edge));
    edge.valid = false;
    REQUIRE(!pps_edge_parse("1798624828#298\n", &edge));         // no fraction
    REQUIRE(!pps_edge_parse("1798624828.#298\n", &edge));        // empty fraction
    REQUIRE(!pps_edge_parse("1798624828.999998020\n", &edge));   // no sequence number
    REQUIRE(!pps_edge_parse("1798624828.999998020#\n", &edge));  // empty sequence number
    REQUIRE(!pps_edge_parse("1798624828.9999980201234#298\n", &edge));  // fraction runs past 9 digits
    REQUIRE(!pps_edge_parse("1798624828.999998020#298 trailing\n", &edge));
    REQUIRE(!pps_edge_parse("1798624828.999998020#298#9\n", &edge));
    REQUIRE(!pps_edge_parse("-1798624828.5#298\n", &edge));      // not a Unix time
    edge.valid = false;
    REQUIRE(!pps_edge_parse("0.000000000#0\n", &edge));          // no edge has been seen

    // the seconds do not fit a 32-bit signed counter
    REQUIRE(pps_edge_parse("9999999999.000000001#7\n", &edge));
    REQUIRE(edge.sec == 9999999999LL);

    // ---- a timestamp that is not near a second boundary names no second ----
    // Only a clock held to the PPS puts an edge at a boundary. 50 ms away is a
    // clock nobody is disciplining, and guessing which second the edge was in
    // from that is worse than refusing.
    REQUIRE(pps_edge_parse("1798624828.050000000#298\n", &edge));
    REQUIRE(pps_edge_second(&edge, &utc_sec, &residual));
    REQUIRE(utc_sec == 1798624828LL);

    REQUIRE(pps_edge_parse("1798624828.200000000#298\n", &edge));
    REQUIRE(!pps_edge_second(&edge, &utc_sec, &residual));
    REQUIRE(pps_edge_parse("1798624828.900000000#298\n", &edge));
    REQUIRE(!pps_edge_second(&edge, &utc_sec, &residual));

    // an edge record that did not parse, or that the kernel has not filled in
    // yet, cannot name a second either
    edge.valid = false;
    REQUIRE(!pps_edge_second(&edge, &utc_sec, &residual));
    REQUIRE(pps_edge_parse("1798624828.000000001#0\n", &edge));
    REQUIRE(!pps_edge_second(&edge, &utc_sec, &residual));
    REQUIRE(!pps_edge_second(NULL, &utc_sec, &residual));
    REQUIRE(pps_edge_parse("1798624828.000000001#1\n", &edge));
    REQUIRE(!pps_edge_second(&edge, NULL, &residual));

    // ---- consecutive edges ----
    // The count and the second have to move together: a count that skips is an
    // edge the PPS subsystem missed, and a second that jumps further is the
    // system clock being stepped. Both mean the running second is not the one the
    // stamps were being measured from.
    REQUIRE(pps_edge_advance(298, 1000.0, 299, 1001.0));
    REQUIRE(!pps_edge_advance(298, 1000.0, 300, 1001.0));   // edge lost
    REQUIRE(!pps_edge_advance(298, 1000.0, 299, 1002.0));   // clock stepped
    REQUIRE(!pps_edge_advance(298, 1000.0, 299, 1000.0));   // the same edge read twice
    REQUIRE(!pps_edge_advance(298, 1000.0, 298, 1001.0));   // no edge between the reads
    REQUIRE(!pps_edge_advance(298, 1000.0, 299, -1.0));     // a second that does not exist
    // and the count wraps without a false gap
    REQUIRE(pps_edge_advance(0xffffffffU, 1000.0, 0, 1001.0));

    // across the week boundary the seconds still read as consecutive
    REQUIRE(pps_edge_advance(298, GPS_WEEK_SEC - 1.0, 299, 0.0));

    // ---- the witness: solution second vs. edge second ----
    // Measured on the bench: with the port running at 91-100% of its capacity the
    // solution time reached gpsd 5.2-6.4 s after the instant it described, while
    // the PPS timestamps of the same instants stayed microseconds off the
    // boundary. Stamping with the first puts samples seconds away from when they
    // were sampled; the difference below is what /status publishes.
    double edge_sec = gps_sec_in_week((double)1798624829LL, FIX_LEAP);
    double stale_sec = gps_sec_in_week((double)1798624829LL - 5.4, FIX_LEAP);
    double diff;
    REQUIRE(gps_sec_week_diff(stale_sec, edge_sec, &diff));
    REQUIRE(fabs(diff + 5.4) < 1e-6);
    REQUIRE(gps_sec_week_diff(edge_sec, stale_sec, &diff));
    REQUIRE(fabs(diff - 5.4) < 1e-6);

    // across the week boundary the same pair still reads as a small distance
    double a = 1.0, b = GPS_WEEK_SEC - 1.0;
    REQUIRE(gps_sec_week_diff(a, b, &diff));
    REQUIRE(fabs(diff - 2.0) < 1e-9);
    REQUIRE(gps_sec_week_diff(b, a, &diff));
    REQUIRE(fabs(diff + 2.0) < 1e-9);

    // a second that does not exist cannot be compared
    REQUIRE(!gps_sec_week_diff(-1.0, a, &diff));
    REQUIRE(!gps_sec_week_diff(a, -1.0, &diff));
    REQUIRE(!gps_sec_week_diff(a, b, NULL));

    // ---- and the leap offset used is the one for the edge's own second ----
    // 2017-01-01 00:00:00 UTC is where the current offset starts, and 19:59:59
    // of the day before is where the previous one still applies. An edge named at
    // the boundary has to get the new one, whatever second a solution reported.
    REQUIRE(gps_leap_sec(1483228800.0) == 18);
    REQUIRE(gps_leap_sec(1483228800.0 - 1.0) == 17);

    // 2017-01-01 is the current offset's first instant, and one UTC second before
    // it is named with the previous one. Two clock seconds advancing normally
    // therefore move the GPS second by two: the inserted second is invisible in
    // UTC, and this is the one place where the two grids are expected to differ.
    double before = gps_sec_in_week(1483228799.0, gps_leap_sec(1483228799.0));
    double after = gps_sec_in_week(1483228800.0, gps_leap_sec(1483228800.0));
    REQUIRE(gps_sec_week_diff(after, before, &diff));
    REQUIRE(diff == 2.0);

    // A clock that holds to the PPS repeats the UTC second across the insertion
    // and the offset advances, so the GPS seconds the edges name stay one per
    // edge -- the grid stays in step with the ticks, and the advance check has to
    // agree. A clock that steps over the insertion is the one that breaks step.
    double repeated = gps_sec_in_week(1483228799.0, gps_leap_sec(1483228800.0));
    REQUIRE(gps_sec_week_diff(repeated, before, &diff));
    REQUIRE(diff == 1.0);
    REQUIRE(pps_edge_advance(298, before, 299, repeated));
    REQUIRE(!pps_edge_advance(298, before, 299, after));

    // ---- the sample period the fixes rates are keyed by ----
    //
    // fixes_min=, fixes_hour= and the az/el satellite history are filed by the
    // UTC hour and minute of the report's own seconds. Those seconds were cast
    // through an int, which is a Unix time that stops fitting one on 2038-01-19.
    int hour, minute;

    // 2026-12-30 01:24:50 UTC, the instant the wrong seconds were seen at
    REQUIRE(gps_utc_time_of_day(FIX_UNIX, &hour, &minute));
    REQUIRE(hour == 1 && minute == 24);

    // 2038-01-19 03:14:07 and :08 UTC, either side of the last instant a signed
    // 32-bit count of seconds can hold. Nothing is asserted about what the cast
    // did -- it is undefined, and on ARM it lands wherever the conversion
    // instruction puts it -- only that these two instants name the same minute,
    // which is the answer the period keys have to be.
    REQUIRE(gps_utc_time_of_day(2147483647.0, &hour, &minute));
    REQUIRE(hour == 3 && minute == 14);
    REQUIRE(gps_utc_time_of_day(2147483648.0, &hour, &minute));
    REQUIRE(hour == 3 && minute == 14);

    // an hour later, and across midnight of the next day
    REQUIRE(gps_utc_time_of_day(2147487247.0, &hour, &minute)); // 2038-01-19 04:14:07
    REQUIRE(hour == 4 && minute == 14);
    REQUIRE(gps_utc_time_of_day(2147558399.0, &hour, &minute)); // 2038-01-19 23:59:59
    REQUIRE(hour == 23 && minute == 59);
    REQUIRE(gps_utc_time_of_day(2147558400.0, &hour, &minute)); // 2038-01-20 00:00:00
    REQUIRE(hour == 0 && minute == 0);

    // and well past it, where a wrapped value would have been a different minute
    // of a different day and the counters would never have rolled
    REQUIRE(gps_utc_time_of_day(2223357753.0, &hour, &minute)); // 2040-06-15 07:22:33
    REQUIRE(hour == 7 && minute == 22);

    // the GPS epoch itself is the first instant that can name a period
    REQUIRE(gps_utc_time_of_day(GPS_UNIX_EPOCH, &hour, &minute));
    REQUIRE(hour == 0 && minute == 0);

    // A time that is not a fix time cannot key a period either: a zeroed fix, a
    // date before the GPS epoch, and a number too large to be a date at all.
    REQUIRE(!gps_utc_time_of_day(0.0, &hour, &minute));
    REQUIRE(!gps_utc_time_of_day(-1.0, &hour, &minute));
    REQUIRE(!gps_utc_time_of_day(100000000.0, &hour, &minute));
    REQUIRE(!gps_utc_time_of_day(1e18, &hour, &minute));
    REQUIRE(!gps_utc_time_of_day(FIX_UNIX, NULL, &minute));
    REQUIRE(!gps_utc_time_of_day(FIX_UNIX, &hour, NULL));

    // ---- the witness: how late a GPS solution is when it arrives ----
    //
    // sample_clock_gps_diff= is the only outside statement that the second the
    // IQ stamps are named in is the right one, and it is measured when a solution
    // arrives. Before that it was measured when the next PPS edge was read, which
    // put the age of the solution into the number: both cases are pinned here,
    // because the second is what made a healthy receiver look seconds behind.
    double sol_grid = gps_sec_in_week(FIX_UNIX, FIX_LEAP);
    double grid_sec, witness;

    // A report naming second N that reaches the receiver 0.2 s after the instant
    // it names: a link doing its job, and readable as such.
    gps_arrival_t quick = { (s64_t) FIX_UNIX, 200000000L };
    REQUIRE(gps_arrival_sec(&quick, FIX_LEAP, &grid_sec));
    REQUIRE(gps_sec_week_diff(sol_grid, grid_sec, &witness));
    REQUIRE(fabs(witness + 0.2) < 1e-6);

    // ... and one 5.2 s late, which is what this bench's 9600 port delivered while
    // it carried 91-100 % of its own NMEA load (TODO.txt T37). The two readings are
    // 26 times apart, which is the point of measuring at arrival.
    gps_arrival_t slow = { (s64_t)(FIX_UNIX + 5.0), 200000000L };
    REQUIRE(gps_arrival_sec(&slow, FIX_LEAP, &grid_sec));
    REQUIRE(gps_sec_week_diff(sol_grid, grid_sec, &witness));
    REQUIRE(fabs(witness + 5.2) < 1e-6);

    // What the old comparison could not tell apart. It named the edge that
    // followed the solution, so a solution one epoch old read -1.000 however
    // quickly it had arrived, and a sentence landing between two edges read
    // -2.000 on a link that was working.
    double edge_next = gps_sec_in_week(FIX_UNIX + 1.0, FIX_LEAP);
    double edge_after_that = gps_sec_in_week(FIX_UNIX + 2.0, FIX_LEAP);
    REQUIRE(gps_sec_week_diff(sol_grid, edge_next, &witness));
    REQUIRE(witness == -1.0);
    REQUIRE(gps_sec_week_diff(sol_grid, edge_after_that, &witness));
    REQUIRE(witness == -2.0);

    // The age the staleness rule is applied to, on the same grid: how long ago
    // the arrival was, measured against a later edge. It grows by one per edge and
    // is what lets a published number be dropped once the report behind it has
    // stopped being current, instead of showing a distance that grows forever.
    double age;
    REQUIRE(gps_sec_week_diff(edge_next, grid_sec, &age));
    REQUIRE(fabs(age + 4.2) < 1e-6);

    // A date the leap-second table does not cover, a zeroed clock, or a
    // nanosecond part out of range is not an arrival instant, and no witness may
    // be published from one.
    gps_arrival_t zeroed = { 0, 0 };
    REQUIRE(!gps_arrival_sec(&zeroed, FIX_LEAP, &grid_sec));
    gps_arrival_t before_epoch = { 100000000, 0 };
    REQUIRE(!gps_arrival_sec(&before_epoch, FIX_LEAP, &grid_sec));
    gps_arrival_t bad_nsec = { (s64_t) FIX_UNIX, 1000000000L };
    REQUIRE(!gps_arrival_sec(&bad_nsec, FIX_LEAP, &grid_sec));
    gps_arrival_t neg_nsec = { (s64_t) FIX_UNIX, -1 };
    REQUIRE(!gps_arrival_sec(&neg_nsec, FIX_LEAP, &grid_sec));
    REQUIRE(!gps_arrival_sec(NULL, FIX_LEAP, &grid_sec));
    REQUIRE(!gps_arrival_sec(&quick, FIX_LEAP, NULL));

    // No solution is not a solution taken at the start of the week.
    REQUIRE(!gps_sec_week_diff(-1.0, grid_sec, &witness));
    REQUIRE(!gps_sec_week_diff(sol_grid, -1.0, &witness));

    // A solution taken just before the week rolls over and read 0.3 s later is
    // 0.3 s late, not 604799.7 s early.
    double rollover_unix = GPS_UNIX_EPOCH + 2 * GPS_WEEK_SEC - 0.3;
    double at_rollover = gps_sec_in_week(rollover_unix, gps_leap_sec(rollover_unix));
    gps_arrival_t crossing = { (s64_t)(rollover_unix + 0.3), 0 };
    REQUIRE(gps_arrival_sec(&crossing, 0, &grid_sec));
    REQUIRE(grid_sec < 1.0); // wrapped into the next week
    REQUIRE(gps_sec_week_diff(at_rollover, grid_sec, &witness));
    REQUIRE(fabs(witness + 0.3) < 1e-6);

    // Across an inserted leap second the two instants are named with different
    // offsets, and the distance must not come out as the 18 second step. The
    // inserted second itself is real, so the span reads one second longer than the
    // UTC numbers differ by: that is the leap, not drift, and it lasts one second
    // of one day.
    double leaping = 1483228799.5;
    double leap_sol = gps_sec_in_week(leaping, gps_leap_sec(leaping));
    gps_arrival_t leap_arrival = { 1483228800, 200000000L };
    REQUIRE(gps_arrival_sec(&leap_arrival, 0, &grid_sec));
    REQUIRE(gps_sec_week_diff(leap_sol, grid_sec, &witness));
    REQUIRE(fabs(witness + 1.7) < 1e-6);

    // It is meant to say how many position reports arrived. It used to be
    // incremented for every report that carried a mode, and reassigned to
    // satellites_used by every report that carried a skyview, so the number was
    // neither a count of fixes nor a satellite count: a receiver with ten
    // satellites in view reported about ten fixes however long it had been running.
    REQUIRE(!gps_report_is_fix(GPS_FIX_MODE_NO_FIX, true));   // mode, no position
    REQUIRE(!gps_report_is_fix(GPS_FIX_MODE_NO_FIX, false));  // a skyview on its own
    REQUIRE(gps_report_is_fix(GPS_FIX_MODE_NO_FIX + 1, true));
    REQUIRE(gps_report_is_fix(GPS_FIX_MODE_NO_FIX + 3, true));

    u4_t total = 0, min_incr = 0, hour_incr = 0;

    // an acquiring receiver: reports, modes, no position. Nothing counts.
    for (int i = 0; i < 60; i++)
        gps_fix_counted(&total, &min_incr, &hour_incr, gps_report_is_fix(GPS_FIX_MODE_NO_FIX, true));
    REQUIRE(total == 0);
    REQUIRE(min_incr == 0);
    REQUIRE(hour_incr == 0);

    // reports that do state a position, and the counters move together: the
    // per-minute and per-hour rates are rates of what the total counts
    for (int i = 0; i < 5; i++)
        gps_fix_counted(&total, &min_incr, &hour_incr, gps_report_is_fix(GPS_FIX_MODE_NO_FIX + 2, true));
    REQUIRE(total == 5);
    REQUIRE(min_incr == 5);
    REQUIRE(hour_incr == 5);

    // the total has no other writer: nothing a report carries besides a fix can
    // move it, and a caller that does not keep a rate can leave those out
    gps_fix_counted(&total, NULL, NULL, true);
    REQUIRE(total == 6);
    gps_fix_counted(&total, NULL, NULL, false);
    REQUIRE(total == 6);

    printf("PASS gps_time\n");
    return 0;
}
