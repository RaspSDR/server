#pragma once

#include <math.h>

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
