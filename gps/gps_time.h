#pragma once

#include "types.h"

#include <math.h>
#include <stdio.h>

// What "the second this sample belongs to" means on the receiver.
//
// gpsd reports a solution time as Unix seconds, while the GPS module's PPS edge
// and the FPGA counters that measure the interval between them count whole
// seconds of the GPS timescale. Those two grids do not start together: the Unix
// epoch is a Thursday, the GPS epoch a Sunday, and they are separated by the leap
// seconds. A receiver that mixes them names one instant by two numbers that
// differ by three days and the leap offset, and the difference is not visible
// until something tries to use the second -- a sample picked from the stream
// looks correctly spaced whatever base it is measured in.
//
// So name the grid once, in terms of the two numbers gpsd supplies, and let the
// GPS page, the ADC clock correction and the timestamp put on the IQ samples all
// read the same one.

// seconds in a GPS week
#define GPS_WEEK_SEC 604800.0

// Unix seconds at 1980-01-06 00:00 UTC, the start of GPS week 0
#define GPS_UNIX_EPOCH 315964800.0

// The GPS-UTC offset in force at a Unix second, from the published leap-second
// table, or -1 for an instant the table does not cover.
//
// This cannot be taken from gpsd alone. The daemon knows the offset: it converts
// the receiver's time of week to UTC with it, and seeds itself from a constant
// compiled into the daemon. What it does not always do is pass it on -- the
// "leapseconds" member of a TPV report is only sent when a device driver decoded
// it from that particular receiver, and the sentences an NMEA-configured receiver
// emits carry it nowhere. A client then reads zero from a daemon that is applying
// the current offset, and a second built with that zero is short by exactly that
// offset. So the server keeps its own copy of the table, and uses the receiver's
// number only when the receiver actually supplied one.
//
// The table is https://data.iana.org/time-zones/tzdb/leap-seconds.list, whose
// column is TAI-UTC and whose seconds are counted from 1900; GPS-UTC is that
// column minus 19, the fixed TAI-GPS difference, because the scales were aligned
// at the GPS epoch. Each row is the instant an offset starts at. Leap seconds fall
// mid-GPS-week as often as not, so the rows are keyed by Unix second and not by
// GPS week number. It starts at the row covering the GPS epoch; earlier rows would
// only describe instants gps_sec_since_epoch() already refuses.
//
// A future leap second means appending one row:
//
//   curl -s https://data.iana.org/time-zones/tzdb/leap-seconds.list |
//   awk '$1 ~ /^[0-9]+$/ && $1-2208988800 >= 315532800 {
//          print "    { " $1-2208988800 ".0, " $2-19 " }," }'
//
// tests/test_gps_time.cpp pins the offsets around the boundaries below, so a row
// mistyped there is a failing test rather than a receiver that is quietly seconds
// away from its neighbours.
typedef struct {
    double unix_sec;        // the instant the offset starts at
    int leap_sec;           // GPS-UTC from that instant
} gps_leap_t;

static const gps_leap_t gps_leap_sec_table[] = {
    { 315532800.0,  0 },   // 1980-01-01, covers the 1980-01-06 GPS epoch
    { 362793600.0,  1 },   // 1981-07-01
    { 394329600.0,  2 },   // 1982-07-01
    { 425865600.0,  3 },   // 1983-07-01
    { 489024000.0,  4 },   // 1985-07-01
    { 567993600.0,  5 },   // 1988-01-01
    { 631152000.0,  6 },   // 1990-01-01
    { 662688000.0,  7 },   // 1991-01-01
    { 709948800.0,  8 },   // 1992-07-01
    { 741484800.0,  9 },   // 1993-07-01
    { 773020800.0, 10 },   // 1994-07-01
    { 820454400.0, 11 },   // 1996-01-01
    { 867715200.0, 12 },   // 1997-07-01
    { 915148800.0, 13 },   // 1999-01-01
    { 1136073600.0, 14 },  // 2006-01-01
    { 1230768000.0, 15 },  // 2009-01-01
    { 1341100800.0, 16 },  // 2012-07-01
    { 1435708800.0, 17 },  // 2015-07-01
    { 1483228800.0, 18 }   // 2017-01-01
};

static inline int gps_leap_sec(double unix_sec) {
    // from the end: a live fix is at or near the last row, so this is one
    // comparison in the normal case and a short scan when it is not
    for (int i = (int)(sizeof(gps_leap_sec_table) / sizeof(gps_leap_sec_table[0])) - 1; i >= 0; i--)
        if (unix_sec >= gps_leap_sec_table[i].unix_sec)
            return gps_leap_sec_table[i].leap_sec;

    // not a fix time at all, or predates the GPS epoch
    return -1;
}

// The offset to name a second with: what the receiver reported if it reported
// one, otherwise the table. -1 only when neither can answer, which is a time the
// caller must not stamp.
static inline int gps_leap_sec_used(int reported, double unix_sec) {
    if (reported != 0)
        return reported;

    return gps_leap_sec(unix_sec);
}

// Seconds since the GPS epoch, from the UTC time gpsd reports and the offset
// gps_leap_sec_used() chose to name it with. -1 when the time is not a solution
// time at all: a zeroed fix, a time before the GPS epoch, or a non-number.
static inline double gps_sec_since_epoch(double unix_sec, int leap_sec) {
    double s = unix_sec - GPS_UNIX_EPOCH + (double)leap_sec;

    // a time before the epoch, or a zeroed fix, cannot be placed in a GPS week
    if (!(s >= 0.0))
        return -1.0;

    return s;
}

// Second within the GPS week the solution belongs to: 0 .. GPS_WEEK_SEC-1, or -1.
static inline double gps_sec_in_week(double unix_sec, int leap_sec) {
    double s = gps_sec_since_epoch(unix_sec, leap_sec);
    if (s < 0.0)
        return -1.0;

    return s - GPS_WEEK_SEC * floor(s / GPS_WEEK_SEC);
}

// Day of that GPS week, 0 = Sunday, or -1. Matches the order of gps_t's Week[].
static inline int gps_day_in_week(double unix_sec, int leap_sec) {
    double s = gps_sec_since_epoch(unix_sec, leap_sec);
    if (s < 0.0)
        return -1;

    return (int)(s / 86400.0) % 7;
}

// Second within that day: 0 .. 86399, or -1.
static inline double gps_sec_in_day(double unix_sec, int leap_sec) {
    double s = gps_sec_since_epoch(unix_sec, leap_sec);
    if (s < 0.0)
        return -1.0;

    return s - 86400.0 * floor(s / 86400.0);
}

// The UTC hour and minute a report's own seconds name, which is what the fixes
// per minute and per hour and the az/el sample period are keyed by. Kept in
// whole seconds of the Unix clock, because the DX schedule lookup and these
// counters both want UTC time of day and nothing to do with the GPS timescale.
//
// 64-bit on purpose. These seconds are a Unix time, and a Unix time truncated
// through an int is correct only until 2038-01-19 and undefined after it. The
// failure is silent and it is not a date anyone is thinking about when the
// arithmetic is written: the hour and minute become whatever a wrapped negative
// number divided by 3600 is, so the counters stop rolling over and the satellite
// readings stop being cleared as the periods change.
static inline bool gps_utc_time_of_day(double unix_sec, int* hour, int* minute) {
    // not a fix time at all, or a number too large to be a date: the same
    // rejection the other helpers apply, so a zeroed or absurd fix cannot key a
    // sample period either
    if (!(unix_sec >= GPS_UNIX_EPOCH && unix_sec < 1e15) || hour == NULL || minute == NULL)
        return false;

    s64_t sec = (s64_t)unix_sec;

    *hour = (int)((sec / 3600) % 24);
    *minute = (int)((sec / 60) % 60);
    return true;
}

// ---- the 1PPS edge as the kernel timestamped it ----
//
// The receiver's own 1PPS goes to the PPS subsystem, which stamps every edge
// with the system clock and counts them. /sys/class/pps/pps0/assert holds the
// last one as "<secs>.<nsecs>#<sequence>", and it is the same value chrony reads
// from /dev/pps0 to hold that clock to the edge. So the pair says, to the extent
// the clock is held at all, which UTC second an edge is at -- without waiting for
// a serial report to arrive.
//
// That matters because the other second available here is the one in a gpsd
// solution, which is only as current as the serial link that carried it. On a
// receiver whose receiver emits more sentences than the port can carry, the
// solution time lags by seconds (measured on the bench at 9600 baud: 5.2-6.4 s
// behind a PPS-disciplined clock, while the PPS timestamps themselves stayed
// within 3 us of the second boundary). Samples stamped with the serial second
// are then seconds away from the instants they were taken at, which no amount of
// careful tick arithmetic fixes. Stamp with the edge the kernel named, and keep
// the solution's second as the witness that the named second is the right one.
typedef struct {
    s64_t sec;        // assert timestamp, whole seconds
    long nsec;        // and its nanosecond part
    u4_t seq;         // one per edge, 0 until the first has been seen
    bool valid;       // the text parsed and the fields are in range
} pps_edge_t;

// Parse what the kernel printed. Strictly: the format above, nothing missing and
// nothing left over, because a partially read sysfs attribute is a read that has
// to be thrown away rather than believed.
static inline bool pps_edge_parse(const char* line, pps_edge_t* edge) {
    if (line == NULL || edge == NULL)
        return false;

    // fgets() leaves the newline in, and the parse below refuses trailing text
    char buf[64];
    size_t i = 0;
    while (line[i] != 0 && line[i] != '\n' && line[i] != '\r') {
        if (i == sizeof(buf) - 1)
            return false;       // longer than the kernel's own line
        buf[i] = line[i];
        i++;
    }
    buf[i] = 0;

    long long sec;
    unsigned long nsec, seq;
    char extra;

    // "%u.%09lu#%u": the fraction is required and is at most nine digits, so a
    // line that runs past them is not this attribute
    if (sscanf(buf, "%lld.%9lu#%lu%c", &sec, &nsec, &seq, &extra) != 3)
        return false;

    if (nsec >= 1000000000UL || sec <= 0)
        return false;

    edge->sec = (s64_t)sec;
    edge->nsec = (long)nsec;
    edge->seq = (u4_t)seq;
    edge->valid = true;
    return true;
}

// How far from a second boundary the assert timestamp of a held clock sits, in
// nanoseconds. A receiver locked to its own PPS is microseconds away; a clock
// nobody is holding is not naming a second at all, whatever its fraction says.
#define PPS_EDGE_MAX_RESIDUAL_NS 100000000L

// The whole UTC second an edge marks, and how far the timestamp was from it.
// FALSE when the edge cannot name one: nothing seen yet, or a timestamp too far
// from a second boundary for the nearest one to be that of the edge.
//
// Deliberately integer: the timestamp arrives as seconds and nanoseconds, so the
// nearest second and the distance to it are exact, while a double at 1.8e9
// seconds resolves to only ~0.24 us and would blur the microseconds a locked
// receiver actually has.
static inline bool pps_edge_second(const pps_edge_t* edge, s64_t* utc_sec, double* residual_sec) {
    if (edge == NULL || !edge->valid || edge->seq == 0 || utc_sec == NULL || residual_sec == NULL)
        return false;

    s64_t nearest = edge->sec;
    long residual_ns = edge->nsec;

    if (residual_ns > 500000000L) {
        nearest++;
        residual_ns -= 1000000000L;
    }

    // exclusive: exactly the limit is already too far to be a held clock
    if (residual_ns >= PPS_EDGE_MAX_RESIDUAL_NS || residual_ns <= -PPS_EDGE_MAX_RESIDUAL_NS)
        return false;

    *utc_sec = nearest;
    *residual_sec = (double)residual_ns / 1e9;
    return true;
}

// The signed distance between two seconds named within the same GPS week,
// folded into half a week so a pair that straddles the rollover reads as the
// small distance it is. FALSE when either is not a second at all.
static inline bool gps_sec_week_diff(double a, double b, double* diff) {
    if (!(a >= 0.0 && b >= 0.0) || diff == NULL)
        return false;

    double d = a - b;

    while (d > GPS_WEEK_SEC / 2) d -= GPS_WEEK_SEC;
    while (d < -GPS_WEEK_SEC / 2) d += GPS_WEEK_SEC;

    *diff = d;
    return true;
}

// Whether two reads of the same PPS device name consecutive edges: the count and
// the second the caller stamps with both have to move by exactly one. A count
// that skips is an edge the kernel did not see, and a second that moves by
// anything else is the system clock being stepped; either way the second the
// stamps were built from is no longer the one the caller has been tracking.
//
// The seconds compared are the ones the stamps are named in (within the GPS
// week), not the system clock's own. That is what makes an inserted leap second
// pass: the clock repeats a UTC second while the leap offset advances, so the
// GPS second still moves by one and the grid stays in step with the ticks.
// Comparing the UTC seconds instead would report the leap as a clock step.
static inline bool pps_edge_advance(u4_t prev_seq, double prev_sec, u4_t seq, double sec) {
    if ((u4_t)(seq - prev_seq) != 1)
        return false;

    double diff;
    return gps_sec_week_diff(sec, prev_sec, &diff) && diff == 1.0;
}


//////////////////////////////////////////////////////////////////////////////
// ---- the witness: how current the second a solution names actually is ----
//
// The IQ stamps are named from the PPS edges (pps_edge_second() above), so
// nothing inside the receiver can say whether that clock is at the right
// absolute second: the stamps stay in step with themselves whatever it reads.
// The one statement available that did not come from the operating system is the
// time the GPS module puts in its own solutions, which names the same second its
// 1PPS output is at and was computed from the satellites.
//
// The distance between the two has to be measured when a solution ARRIVES.
// Measured when the next edge is read instead, the number also carries the age
// of that solution: a module resolving once a second names second N, an edge read
// at N+1 can only compare against N, and interleaving a sentence with the edge
// after it makes two whole seconds the best a healthy link can do. Measured at
// arrival, what is left is the lag of the link that carried the report, which is
// the thing the number is for: the same receiver read 5.2-6.4 s of it with its
// 9600 port carrying 91-100 % of its own NMEA load (TODO.txt T37).
//
// The arrival instant is the operating system's clock at the moment the report
// was read off the wire. That is not the circularity it looks like: the kernel
// timestamps the PPS edges with the same clock, so the second the stamps are
// named in and the arrival instant are one grid, and it is that grid being
// compared with the satellites' statement of the same instant. What licenses
// treating the clock as the receiver's grid is exactly the test pps_task() makes
// every second -- the edge timestamp sits within PPS_EDGE_MAX_RESIDUAL_NS of a
// second boundary, and consecutive edges name consecutive seconds. A caller that
// has not just passed those tests must not publish a witness at all.
typedef struct {
    s64_t sec;        // CLOCK_REALTIME whole seconds at the arrival
    long nsec;        // and its nanosecond part
} gps_arrival_t;

// The second the receiver's grid names at an arrival instant, in the base the IQ
// stamps are named in (within the GPS week, sub-second kept, because what this
// is for is the fraction of a second a report is late by). FALSE when the instant
// is not one: a zeroed clock, a nanosecond part out of range, or a date the
// leap-second table does not cover.
static inline bool gps_arrival_sec(const gps_arrival_t* at, int reported_leap, double* grid_sec) {
    if (at == NULL || at->sec <= 0 || at->nsec < 0 || at->nsec >= 1000000000L || grid_sec == NULL)
        return false;

    // The 0.24 us a double resolves at 1.8e9 seconds is well below what this
    // number is read to, so the sub-second part can ride along with the whole
    // seconds here even though pps_edge_second() keeps them apart.
    double unix_sec = (double)at->sec + (double)at->nsec / 1e9;

    *grid_sec = gps_sec_in_week(unix_sec, gps_leap_sec_used(reported_leap, unix_sec));
    return *grid_sec >= 0.0;
}

// Counting the fixes the GPS reports contribute
//
// The counters published as fixes=, fixes_min= and fixes_hour= are meant to say
// how many position reports arrived. They did not count that. Every report
// incremented the running total -- including the ones an acquiring receiver
// makes when it has a mode but no position -- and any report carrying a skyview
// overwrote the total with satellites_used, so the published "fixes" was a
// satellite count that had subsequently been added to: a receiver with ten
// satellites in view reported about ten fixes whatever it had resolved.
//
// The rule lives here, and the only write of the total is the one below, so a
// number that is not a count of fixes cannot re-base it.

// What gpsd calls a report in which the receiver has not fixed: MODE_NO_FIX.
// Named here rather than taken from libgps so this header stays usable without
// it (tests/test_gps_time.cpp includes no GPS library).
#define GPS_FIX_MODE_NO_FIX 0

// Whether a report states a position. A report with a mode but no fix -- what an
// acquiring receiver sends -- is not one, and neither is a skyview on its own.
static inline bool gps_report_is_fix(int fix_mode, bool position_reported) {
    return position_reported && fix_mode > GPS_FIX_MODE_NO_FIX;
}

// Apply one report to the counters. A null pointer is a counter the caller does
// not keep. The per-minute and per-hour increments are counted with the total
// because a rate has to be a rate of the same thing the total counts.
static inline void gps_fix_counted(u4_t* total, u4_t* per_min_incr, u4_t* per_hour_incr, bool carried_fix) {
    if (!carried_fix)
        return;

    if (total != NULL)
        (*total)++;
    if (per_min_incr != NULL)
        (*per_min_incr)++;
    if (per_hour_incr != NULL)
        (*per_hour_incr)++;
}
