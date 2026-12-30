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

// Seconds since the GPS epoch, from the UTC time gpsd reports and the leap
// seconds it has decoded. -1 when the time is not a solution time at all: a
// zeroed fix, a time before the GPS epoch, or anything not a number.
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
