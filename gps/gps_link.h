#pragma once

#include "types.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// What the serial link from the GNSS module to the PS uart is actually carrying.
//
// Every consumer of GPS here asks the daemon for a solution, and when the answer
// is "none" there is nothing left to say: it could be the module, its supply, the
// connector, the port settings, or the sentences the module emits. Only one of
// those is observable without taking the port away from gpsd, and that is the
// kernel's own byte count for the uart, in /proc/tty/driver/xuartps. It is the
// difference between "no solution" and "no bytes", and on the bench it was the
// only thing that said which: the module delivered 10190 bytes in the ~11 s after
// one power-on and then fell silent within 2.5 min, and in the next boot the port
// counted rx:0 for five minutes while a direct read of /dev/ttyPS1 with gpsd
// stopped also returned nothing.
//
// It is also the only way to see the 9600-baud saturation tracked as TODO T37.
// NMEA on this link is 8N1, so ten bits per character, so 9600 baud carries at
// most 960 B/s: the 926 B/s measured in those first 11 s is 96 % of the port,
// which is why a solution can be seconds late while the receiver itself is
// resolving once a second. Any change to the configured rate has to be shown
// against that number, because nothing else published here distinguishes a late
// solution from a missing one -- sample_clock_gps_diff= says how far behind the
// arriving report is, and a report that never arrives leaves it at "none".

// The port the image puts the receiver on: DEVICES="/dev/ttyPS1 /dev/pps0" in
// /etc/conf.d/gpsd. The xuartps driver numbers its ports in the order the device
// tree declares them, so the count below is the ttyPS1 line, the one at mmio
// 0xE0001000. Port 0 is ttyPS0, the console: reading its counter instead would
// report the operator's typing as the state of the GPS link.
#define GPS_LINK_PORT 1

#define GPS_LINK_PROC "/proc/tty/driver/xuartps"

// How often the counter is read, and how many reads without a received byte
// before the link is called silent. A module with any fix emits at 1 Hz, and even
// the quietest NMEA set is tens of bytes per second, so this is many times the
// gap a healthy link leaves -- and short enough to be worth looking at.
#define GPS_LINK_SAMPLE_SEC 1
#define GPS_LINK_SILENT_READS 5

// The four things the counter can say.
//
// "no counter" is not "silent": a build with no such driver in front of it (the
// native harness) cannot report anything about a link it cannot see, and saying
// "silent" there would send someone to look at an antenna that is not connected
// to anything.
//
// "active" means bytes arrived in the interval just measured, and nothing less.
// That is why "measuring" covers more than the first read: an interval that
// counted no bytes has not yet shown the link to be dead, but it certainly has
// not shown it to be alive, and calling a 0 B/s reading "active" for a few
// seconds is the sort of reassuring word that gets believed.
//
// "silent" is reached after GPS_LINK_SILENT_READS intervals with no byte at all.
#define GPS_LINK_NO_COUNTER "no counter"
#define GPS_LINK_MEASURING "measuring"
#define GPS_LINK_SILENT "silent"
#define GPS_LINK_ACTIVE "active"

typedef struct {
    // Cumulative bytes the kernel counted on the port, as of the last accepted
    // read; -1 = never read. The kernel counts since the port was registered, not
    // since the server started, so these are never a server-lifetime total.
    long long rx_bytes, tx_bytes;

    // Bytes/s between the last two accepted reads of the counter; -1 = no
    // interval taken yet.
    double rx_rate;

    // Accepted reads in a row that showed no received byte.
    int stalled;

    // Whether the last read found a line for GPS_LINK_PORT at all.
    int seen;
} gps_link_t;

// Characters/s a serial link at `baud` can carry. Ten bits per character is the
// 8N1 the module and the port both use here, and it is where the 960 B/s ceiling
// of the image's 9600 comes from.
static inline double gps_link_ceiling(int baud) {
    return (double)baud / 10.0;
}

// Read one /proc/tty/driver/xuartps body. The lines are
//
//   serinfo:1.0 driver revision:
//   0: uart:xuartps mmio:0xE0000000 irq:26 tx:17366 rx:0 RTS|CTS|DTR|DSR|CD
//   1: uart:xuartps mmio:0xE0001000 irq:27 tx:69757 rx:0 RTS|CTS|DTR|DSR|CD
//
// which is verbatim from web-888 with a dead module: tx advancing (gpsd writing
// to the port) while rx stays at zero. Returns 1 and fills in the counters when
// a line for `port` was found. The search for the counters is bounded to that
// line, so a port with no counters at all cannot be matched by the next port's.
static inline int gps_link_parse(const char* text, int port, long long* rx_bytes, long long* tx_bytes) {
    if (text == NULL || rx_bytes == NULL || tx_bytes == NULL)
        return 0;

    const char* p = text;
    while (p != NULL && *p != '\0') {
        const char* nl = strchr(p, '\n');
        const char* line_end = (nl != NULL) ? nl : p + strlen(p);

        char* end;
        long idx = strtol(p, &end, 10);

        if (end != p && end < line_end && *end == ':' && idx == port) {
            const char* rx = NULL;
            const char* tx = NULL;

            for (const char* q = p; q + 3 < line_end; q++) {
                if (q[0] != ' ')
                    continue;
                if (q[1] == 'r' && q[2] == 'x' && q[3] == ':')
                    rx = q + 4;
                else if (q[1] == 't' && q[2] == 'x' && q[3] == ':')
                    tx = q + 4;
            }

            if (rx != NULL && tx != NULL) {
                long long parsed_rx, parsed_tx;
                if (sscanf(rx, "%lld", &parsed_rx) == 1 && sscanf(tx, "%lld", &parsed_tx) == 1) {
                    // only written once both are known, so a caller that ignores
                    // the return value cannot see one counter from this line and
                    // the other from somewhere else
                    *rx_bytes = parsed_rx;
                    *tx_bytes = parsed_tx;
                    return 1;
                }
            }
        }

        if (nl == NULL)
            break;
        p = nl + 1;
    }

    return 0;
}

// Fold one counter read into the state. `dt_sec` is the elapsed time since the
// previous accepted read, measured rather than assumed: this is read from a task
// competing with the receiver data path, so the interval is whatever actually
// passed. The rate is per second for that reason -- dividing by an assumed 1 s
// would report the bytes that arrived during a long stall as a lower rate, and
// the rate is the quantity that decides whether a link is saturated.
//
// A counter that goes backwards is not negative traffic: the driver was reloaded
// or the board rebooted into a fresh counter. The only honest response is to
// re-baseline and say nothing about that interval.
static inline void gps_link_update(gps_link_t* link, long long rx_bytes, long long tx_bytes, double dt_sec) {
    link->seen = 1;

    if (dt_sec > 0.0 && link->rx_bytes >= 0 && rx_bytes >= link->rx_bytes) {
        long long delta = rx_bytes - link->rx_bytes;
        link->rx_rate = (double)delta / dt_sec;
        link->stalled = (delta == 0) ? link->stalled + 1 : 0;
    }
    else {
        link->rx_rate = -1.0;
        link->stalled = 0;
    }

    link->rx_bytes = rx_bytes;
    link->tx_bytes = tx_bytes;
}

// The counter was not there to read. Not folded into `stalled`: a link that
// cannot be observed has not been shown to be silent.
static inline void gps_link_unseen(gps_link_t* link) {
    link->seen = 0;
    link->rx_rate = -1.0;
    link->stalled = 0;
}

static inline void gps_link_init(gps_link_t* link) {
    link->rx_bytes = link->tx_bytes = -1;
    link->rx_rate = -1.0;
    link->stalled = 0;
    link->seen = 0;
}

static inline const char* gps_link_state_name(const gps_link_t* link) {
    if (!link->seen)
        return GPS_LINK_NO_COUNTER;
    if (link->rx_rate > 0.0)
        return GPS_LINK_ACTIVE;
    if (link->stalled >= GPS_LINK_SILENT_READS)
        return GPS_LINK_SILENT;
    return GPS_LINK_MEASURING;
}

extern gps_link_t gps_link;

// A copy of the link state taken under the lock the sampler writes it under.
// The published word and the published rate have to describe the same interval:
// a state from one reading beside a byte count from the next is a contradiction
// no reader can tell apart from a defect, and /status, the GPS page and the bench
// check all show the two together.
gps_link_t gps_link_snapshot();
