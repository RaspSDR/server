#include "types.h"
#include "config.h"
#include "kiwi.h"
#include "coroutines.h"
#include "peri.h"
#include "gps_.h"
#include "clk.h"
#include "sample_clock.h"
#include "gps_time.h"
#include "gps_link.h"
#include "non_block.h"

#include <gps.h>
#include <math.h>
#include <time.h>
#include <unistd.h>

gps_t gps;
lock_t gps_lock;
gps_link_t gps_link;
SATELLITE Sats[MAX_SATS];

extern int Sats_num;

const char* Week[] = {
    "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"
};

static struct gps_data_t gps_handle;

static void gps_task(void* param);
static void pps_task(void* param);
static void gps_link_task(void* param);

// A witness is a statement about the link as it was when the report arrived.
// Once nothing has arrived for this many seconds it describes a link that is no
// longer there, so the published distance is dropped and the page says "none to
// compare". Generous on purpose: it is tens of times the report period of any
// receiver this runs against, and dropping the number too early would hide the
// seconds of lag that are the reason for looking at it.
#define GPS_WITNESS_MAX_AGE_S 30.0

// Whether the handle below is usable. Only an open handle may be closed, and
// only a closed one may be opened again; the retry loop does both.
static bool gps_connected = false;

// Reconnect to the daemon -- do not restart it. gpsd is a supervised service,
// not something this process owns, and restarting it in order to get a reading
// throws away the fix the receiver already has. That was the retry path here, and
// when the reading kept failing it became the fault: measured on the bench, it
// ran "/etc/init.d/gpsd restart" once every five seconds for a quarter of an
// hour, handing the serial port from one instance to the next, while the PPS edge
// kept arriving on schedule and no solution ever came.
static void gps_connect() {
    if (gps_connected) {
        gps_close(&gps_handle);
        gps_connected = false;
    }

    if (0 != gps_open("localhost", "2947", &gps_handle))
        return;

    if (0 != gps_stream(&gps_handle, WATCH_ENABLE, NULL)) {
        gps_close(&gps_handle);
        return;
    }

    gps_connected = true;
}

// The state both tasks read. pps_task uses the solution's second only as the
// witness that the clock it timestamps with is at the right absolute second, and
// the admin GPS page reads all of it, so it has to be initialized whether or not
// there is a gpsd here to fill it in.
static void gps_state_init() {
    gps.start = timer_ms();

    // The serial link is unobserved until a task has read the port's counters.
    // "no counter" is what that has to read as, and not "silent": see
    // gps/gps_link.h for the difference the published words have to keep.
    gps_link_init(&gps_link);

    // no solution reported yet -- 0.0 would be a valid one, at the start of the
    // GPS week
    gps.StatWeekSec = -1.0;
    gps.last_samp_hour = -1;
    gps.last_samp = -1;

    // no edge named yet, and no solution to compare with one
    gps.pps_grid_valid = false;
    gps.witness_arrival_sec = -1.0;
    gps.witness_valid = false;

    memset(Sats, 0xff, sizeof(Sats));
    lock_init(&gps_lock);
}

// The PPS/anchor half by itself. This is the half that turns the tick the FPGA
// latched at an edge into the second an IQ block is stamped with, and it needs no
// serial receiver to do it: the second comes from the edge the kernel timestamped
// (gps/gps_time.h), not from a solution that is only as current as the link that
// carried it. A receiver with no antenna fix still stamps; a receiver with no PPS
// still says so.
void gps_pps_main() {
    gps_state_init();

    // No serial witness here on purpose. This is the native-harness entry point,
    // and the fake hardware has no GNSS uart: reading the host's /proc would
    // report some unrelated port as the receiver's link, or nothing at all, and
    // either answer would be a claim about hardware this build does not have.
    // gps_state_init() leaves it at "no counter", which is the truth.
    CreateTaskF(pps_task, 0, GPS_PRIORITY, CTF_NO_LOG);
}

void gps_main(int argc, char* argv[]) {
    gps_state_init();

    // create a task to pull gps
    CreateTaskF(gps_task, 0, GPS_PRIORITY, CTF_NO_LOG);
    CreateTaskF(gps_link_task, 0, GPS_PRIORITY, CTF_NO_LOG);
    CreateTaskF(pps_task, 0, GPS_PRIORITY, CTF_NO_LOG);
}

/* convert calendar day/time to time -------------------------------------------
 * convert calendar day/time to gtime_t struct
 * args   : double *ep       I   day/time {year,month,day,hour,min,sec}
 * return : gtime_t struct
 * notes  : proper in 1970-2037 or 1970-2099 (64bit time_t)
 *-----------------------------------------------------------------------------*/
gtime_t epoch2time(const double* ep) {
    const int doy[] = { 1, 32, 60, 91, 121, 152, 182, 213, 244, 274, 305, 335 };
    gtime_t time = { 0 };
    int days, sec, year = (int)ep[0], mon = (int)ep[1], day = (int)ep[2];

    if (year < 1970 || 2099 < year || mon < 1 || 12 < mon)
        return time;

    /* leap year if year%4==0 in 1901-2099 */
    days = (year - 1970) * 365 + (year - 1969) / 4 + doy[mon - 1] + day - 2 + (year % 4 == 0 && mon >= 3 ? 1 : 0);
    sec = (int)floor(ep[5]);
    time.time = (time_t)days * 86400 + (int)ep[3] * 3600 + (int)ep[4] * 60 + sec;
    time.sec = ep[5] - sec;
    return time;
}

const static double gpst0[] = { 1980, 1, 6, 0, 0, 0 }; /* gps time reference */

gtime_t gpst2time(int week, double sec) {
    gtime_t t = epoch2time(gpst0);

    if (sec < -1e9 || 1e9 < sec)
        sec = 0.0;
    t.time += 86400 * 7 * week + (int)sec;
    t.sec = sec - (int)sec;
    return t;
}

static const double _a = 6378137.0;
static const double _b = 6356752.31424518;
static const double a2 = _a * _a;
static const double b2 = _b * _b;
static const double e2 = 1.0 - b2 / a2;
static const double a = _a;

static double rc_normal(double phi) {
    double const sp = std::sin(phi);
    return a / std::sqrt(1.0 - e2 * sp * sp);
}

// LLH -> XYZ  (LLH = LonLatAlt)
static void LLH2XYZ(double lat, double lon, double alt, double* x, double* y) {
    double const cp = std::cos(lon), sp = std::sin(lon);
    double const cl = std::cos(lat), sl = std::sin(lat);
    double const nu = rc_normal(alt);
    *x = (nu + alt) * cp * cl;
    *y = (nu + alt) * sp * sl;
    // z = ((1-e2())*nu + llh.alt())*sp}});
}

static void update_gps_info_before(int samp_hour, int samp_min) {
    if (gps.last_samp_hour != samp_hour) {
        gps.fixes_hour = gps.fixes_hour_incr;
        gps.fixes_hour_incr = 0;
        gps.fixes_hour_samples++;
        gps.last_samp_hour = samp_hour;
    }

    // printf("GPS last_samp=%d samp_min=%d fixes_min=%d\n", gps.last_samp, samp_min, gps.fixes_min);
    if (gps.last_samp != samp_min) {
        // printf("GPS fixes_min=%d fixes_min_incr=%d\n", gps.fixes_min, gps.fixes_min_incr);
        gps.fixes_min = gps.fixes_min_incr;
        gps.fixes_min_incr = 0;

        // Clear the readings of the period that just ended -- but there is no
        // period that ended before the first timed report, and last_samp is still
        // the -1 it starts at. az[-1] and el[-1] are the last row of the table in
        // front of the one named, so this is where the first fix of every process
        // used to wipe a real row of readings that nothing had taken yet.
        if (gps_azel_row_valid(gps.last_samp, AZEL_NSAMP)) {
            for (int sat = 0; sat < MAX_SATS; sat++) {
                gps.az[gps.last_samp][sat] = 0;
                gps.el[gps.last_samp][sat] = 0;
            }
        }

        gps.last_samp = samp_min;
    }
}

// What the GNSS serial link is doing, read from the kernel's own count of the
// uart rather than from anything the receiver was asked.
//
// It has its own task because the two other GPS tasks are each gated on something
// arriving: gps_task() spends its life inside gps_mainloop() waiting for a report
// and retries the connection when none comes, and pps_task() is driven by PPS
// edges. The witness exists precisely for the case where nothing arrives, so it
// cannot live behind a read that is waiting for one -- on a bench whose module
// stopped talking, those two tasks say "no report from gpsd" over and over and
// nothing in the log or in /status says whether the port heard a single byte.
//
// The counter is readable while gpsd holds the port, which is the whole point:
// the alternative, opening /dev/ttyPS1 to look, splits the sentences between the
// two readers and breaks the link being diagnosed.
static void gps_link_task(void* param) {
    gps_link_init(&gps_link);

    // The denominator of the byte rate published below. One read, from the file
    // the image's gpsd start script sources; see GPS_LINK_RATE_FILE in
    // gps/gps_link.h for why the service order makes one read enough, and why a
    // rate published without a baud invites a reader to assume 9600 -- which is
    // exactly the assumption that made a 446 B/s link look half-saturated on a
    // receiver that had been moved to 115200.
    kstr_t* rate_file = read_file_string_reply(GPS_LINK_RATE_FILE);
    int baud = gps_link_parse_baud(rate_file != NULL ? kstr_sp(rate_file) : NULL);
    if (rate_file != NULL)
        kstr_free(rate_file);

    lock_enter(&gps_lock);
    gps_link.baud = baud;
    lock_leave(&gps_lock);

    double prev_ms = (double)timer_ms();
    const char* prev_state = NULL;

    for (;;) {
        TaskSleepSec(GPS_LINK_SAMPLE_SEC);

        kstr_t* text = read_file_string_reply(GPS_LINK_PROC);
        long long rx_bytes, tx_bytes;

        lock_enter(&gps_lock);
        if (gps_link_parse(kstr_sp(text), GPS_LINK_PORT, &rx_bytes, &tx_bytes))
            gps_link_update(&gps_link, rx_bytes, tx_bytes, ((double)timer_ms() - prev_ms) / 1000.0);
        else
            gps_link_unseen(&gps_link);
        const char* state = gps_link_state_name(&gps_link);
        lock_leave(&gps_lock);

        if (text != NULL)
            kstr_free(text);

        prev_ms = (double)timer_ms();

        // Say it once per change, not once per second: on the bench this state
        // held for hours, and a line per second would bury the rest of the log.
        // The bytes/s is in the message because it is the number that separates
        // a link that is quiet from one that is carrying everything its receiver
        // emits and cannot (960 B/s is all 9600 8N1 can do; see TODO T37).
        if (prev_state == NULL || strcmp(prev_state, state) != 0) {
            printf("GPS: serial link on ttyPS1 is %s", state);
            if (gps_link.rx_rate >= 0.0)
                printf(" (%.0f B/s, %lld bytes received)", gps_link.rx_rate, gps_link.rx_bytes);
            if (gps_link.baud > 0)
                printf(" at %d baud", gps_link.baud);
            printf("\n");
            prev_state = state;
        }
    }
}

gps_link_t gps_link_snapshot() {
    lock_enter(&gps_lock);
    gps_link_t copy = gps_link;
    lock_leave(&gps_lock);
    return copy;
}

static void pps_task(void* param) {
    fpga_start_pps();
    clock_reset_correction();

    // The edge the second was last named from, so the next one can be checked
    // against it instead of taken on trust.
    u4_t prev_seq = 0;
    double prev_sec = 0.0;
    bool have_prev = false;

    for (;;) {
        u64_t ticks, edge_tick;
        pps_edge_t before, after;

        // The ADC clocks the PPS counter measured across the last interval, the
        // RX sample clock tick of the edge that ended it, and the kernel's
        // timestamp of that edge. They all have to describe the same edge: an IQ
        // block is timestamped from the second and the tick together, and one
        // second of mismatch between them is not a small error.
        //
        // The two PPS reads bracket the driver read. If they name different
        // edges, an edge landed while the interval and anchor were being read and
        // the second on offer is not the one those ticks belong to.
        bool have_before = fpga_pps_edge(&before);
        bool have_interval = sample_clock_pps_read(&ticks, &edge_tick);
        bool have_after = fpga_pps_edge(&after);

        s64_t utc_sec = 0;
        double residual;
        sample_clock_reason_t state = SAMPLE_CLOCK_NO_PPS_TIME;

        // Not the interval's own edge: the driver read may have come a
        // fraction of a second later than the first read, so what matters is the
        // edge both PPS reads agree on.
        if (have_before && have_after && before.seq == after.seq &&
            pps_edge_second(&after, &utc_sec, &residual))
            state = SAMPLE_CLOCK_OK;

        // What the serial path reported last, read under the lock that writes
        // it: the offset the stamps' seconds are named with, which for the
        // reason above has to be looked up per edge rather than taken from the
        // instant a solution happened to be taken at.
        lock_enter(&gps_lock);
        int reported_leap = gps.leap_sec_reported;
        lock_leave(&gps_lock);

        // The receiver data path names seconds within the GPS week, so the leap
        // offset is looked up for the second just chosen rather than for the
        // instant the solution was taken at: on a receiver whose serial link
        // cannot carry its own sentences those are different seconds, and can sit
        // on opposite sides of a leap insertion.
        double t_rx = -1.0;
        if (state == SAMPLE_CLOCK_OK) {
            t_rx = gps_sec_in_week((double)utc_sec, gps_leap_sec_used(reported_leap, (double)utc_sec));
            if (!(t_rx >= 0.0))
                state = SAMPLE_CLOCK_TIME_RANGE;
        }

        // Consecutive edges have to advance the count and the stamped second by
        // one each. They do not when the PPS subsystem lost an edge, or when the
        // clock the kernel stamps with was stepped underneath us; either way the
        // running second is no longer the one the stamps are being measured from.
        // The stamped second, not the clock's own: an inserted leap second repeats
        // a clock second while the leap offset advances, and that pair is the grid
        // staying exactly in step rather than a fault.
        if (state == SAMPLE_CLOCK_OK && have_prev &&
            !pps_edge_advance(prev_seq, prev_sec, after.seq, t_rx))
            state = SAMPLE_CLOCK_CLOCK_STEP;

        // An edge whose tick paired but whose second cannot be named is no more
        // usable than one that did not pair.
        sample_clock_pps_time(state);

        // The solution's second is not used for the stamps -- it is only as
        // current as the serial link that carried it, and that is not something
        // the receiver can be assumed to guarantee. It is kept as the witness
        // that the clock the PPS timestamps come from is at the right absolute
        // second, and that distance is measured when a solution arrives
        // (gps_callback), not here.
        //
        // Measuring it here means comparing this edge's second with the second
        // the last solution named, which charges the age of that solution to the
        // serial link: a module resolving once a second names second N, an edge
        // read at N+1 can only compare against N, and interleaving a sentence
        // with the edge after it makes two whole seconds the best a perfectly
        // healthy link can read. That is what this field reported as -1.000,
        // which is why nothing could be concluded from it about a link that was
        // seconds late. What this loop does own is the two things that make the
        // arrival comparison mean anything: whether the grid is naming seconds at
        // all, and how old the published witness is.
        lock_enter(&gps_lock);
        gps.pps_grid_valid = (state == SAMPLE_CLOCK_OK);

        bool witness_ok = gps.witness_valid;
        double age;
        if (witness_ok)
            witness_ok = gps_sec_week_diff(t_rx, gps.witness_arrival_sec, &age) &&
                age <= GPS_WITNESS_MAX_AGE_S;

        if (!witness_ok)
            clk.gps_time_diff_valid = false;
        lock_leave(&gps_lock);

        if (state == SAMPLE_CLOCK_OK) {
            prev_seq = after.seq;
            prev_sec = t_rx;
            have_prev = true;

            if (have_interval)
                clock_correction(t_rx, ticks, edge_tick);
        }
        else {
            // Re-baseline, so one unusable second costs one second rather than
            // poisoning every later comparison.
            have_prev = false;
        }

        TaskSleepSec(1);
    }
}

static void gps_callback(struct gps_data_t* gpsdata);

static void gps_task(void* param) {
    const int GPS_TIMEOUT = 5000000; /* microseconds */
    const int GPS_POLL_SECS = GPS_TIMEOUT / 1000000;
    const int GPS_RETRY_MAX_SECS = 30;

    int retry_secs = GPS_POLL_SECS;
    bool reported = false;

    for (;;) {
        gps_connect();

        if (!gps_connected) {
            if (!reported) {
                lprintf("GPS: no gpsd on localhost:2947; retrying every %d s\n", retry_secs);
                reported = true;
            }
            TaskSleepSec(retry_secs);
            if (retry_secs < GPS_RETRY_MAX_SECS) retry_secs *= 2;
            continue;
        }

        if (gps_mainloop(&gps_handle, GPS_TIMEOUT, gps_callback) < 0) {
            // No report within the timeout is the ordinary state of a receiver
            // that is acquiring, or of a serial link too slow for what its GNSS
            // chip emits. It is not an error to be fixed by restarting anything:
            // say so once, back off until there is something to read, and
            // re-subscribe in case the daemon itself went away meanwhile.
            if (!reported) {
                lprintf("GPS: no report from gpsd; retrying every %d s\n", retry_secs);
                reported = true;
            }
            TaskSleepSec(retry_secs);
            if (retry_secs < GPS_RETRY_MAX_SECS) retry_secs *= 2;
            continue;
        }

        if (reported) {
            lprintf("GPS: reports resumed\n");
            reported = false;
        }
        retry_secs = GPS_POLL_SECS;
    }
}

static void gps_callback(struct gps_data_t* gpsdata) {
    // print_gps_data(&gps_handle);

    // The instant this report reached the receiver, taken before anything else
    // here runs. It is the arrival half of the witness below, so the only thing
    // between the read and this call is the time it took to read it.
    timespec arrival;
    clock_gettime(CLOCK_REALTIME, &arrival);

    if (MODE_SET != (MODE_SET & gps_handle.set)) {
        // did not even get mode, nothing to see here
        gps.acquiring = false;
        return;
    }
    else {
        gps.acquiring = true;
    }

    lock_enter(&gps_lock);
    // Check if the receiver has obtained a position fix
    if ((gps_handle.fix.mode > MODE_NO_FIX) && (gps.ttff == 0)) {
        gps.ttff = (timer_ms() - gps.start) / 1000;
    }

    if (TIME_SET == (TIME_SET & gps_handle.set)) {
        double d = gps_handle.fix.time.tv_sec;

        // The offset that turns gpsd's UTC second into the GPS second the receiver
        // counts. gpsd applies one whether or not it tells us, so a reported zero
        // means the driver never decoded it from this receiver, not that there is
        // no offset; fall back to the published table rather than stamping samples
        // against a second that is tens of seconds short.
        int leap_sec = gps_leap_sec_used(gps_handle.leap_seconds, d);

        if (d != 0) {
            // gpsd counts seconds from the Unix epoch, and the receiver counts
            // them from the GPS one, on a week that starts on a different day.
            // The DX schedule lookup wants the UTC time of day, which gpsd's own
            // seconds give directly, so it keeps them; everything that names a
            // place in the GPS week goes through gps_time.h instead.
            // The sample period is keyed on UTC time of day, read from the
            // report's own seconds. Kept 64-bit: (int)d is a Unix time and stops
            // fitting one in 2038.
            int samp_hour, samp_min;
            if (gps_utc_time_of_day(d, &samp_hour, &samp_min))
                update_gps_info_before(samp_hour, samp_min);

            gps.StatWeekSec = gps_sec_in_week(d, leap_sec);
            gps.StatDay = gps_day_in_week(d, leap_sec);
            gps.StatDaySec = gps_sec_in_day(d, leap_sec);

            // The IQ stamps used to be measured from this second. They are
            // measured from the kernel's timestamp of the PPS edge now
            // (pps_task below), because a solution second is only as current as
            // the serial link that carried it, and on a receiver that cannot
            // carry its own sentences it arrives seconds late. What is kept here
            // is the page's own answer, and the second the witness below is
            // measured against.
        }
        else {
            // A report with no time in it is not a solution at the start of the
            // GPS week. -1 is what the gps_time.h helpers already mean by that,
            // and it is what stops the stamp's witness comparing against a zero.
            gps.StatWeekSec = -1.0;
            gps.witness_valid = false;
            clk.gps_time_diff_valid = false;
        }

        // The witness, measured here rather than at the next PPS edge: how far
        // the second this solution names is behind the second the receiver's own
        // grid named at the instant the solution arrived (negative, the only
        // direction a link can push it). Nothing about this loop's timing is in
        // it, so unlike the comparison pps_task() used to make it says what it is
        // read for -- how late the serial path is -- and it can say so to better
        // than a whole second.
        //
        // Only for a report that carried a time of its own -- a skyview or a
        // mode-only report reuses the last solution's second, and measuring that
        // against this instant would put the age of the older solution back into
        // the number, which is the defect this replaces.
        //
        // And only while this second's grid is the one the stamps are being named
        // from: the grid is the reference, so if the edges have stopped naming
        // seconds the comparison has no reference and is dropped rather than
        // published as a distance measured against nothing.
        if (d != 0) {
            gps_arrival_t at = { arrival.tv_sec, arrival.tv_nsec };
            double grid_sec, witness;

            if (gps.pps_grid_valid &&
                gps_arrival_sec(&at, gps_handle.leap_seconds, &grid_sec) &&
                gps_sec_week_diff(gps.StatWeekSec, grid_sec, &witness)) {
                clk.gps_time_diff = witness;
                clk.gps_time_diff_valid = true;
                gps.witness_arrival_sec = grid_sec;
                gps.witness_valid = true;
            }
            else {
                gps.witness_valid = false;
                clk.gps_time_diff_valid = false;
            }
        }

        // The offset the solution's second was named with, so the GPS page shows
        // what named it rather than whether this receiver happens to broadcast
        // one. Zero only when there was no usable time at all.
        gps.delta_tLS = (leap_sec > 0) ? leap_sec : 0;
        gps.tLS_valid = leap_sec > 0;

        // And separately what the receiver itself said, which is what the stamps
        // are allowed to prefer: the offset for the second they name is looked up
        // per edge, and a value taken from a solution that is seconds away can
        // belong to the other side of a leap insertion.
        gps.leap_sec_reported = gps_handle.leap_seconds;
    }

    if (LATLON_SET == (LATLON_SET & gps_handle.set)) {
        gps.sgnLat = gps_handle.fix.latitude;
        gps.StatLat = fabs(gps_handle.fix.latitude);
        gps.StatNS = gps_handle.fix.latitude < 0 ? 'S' : 'N';

        gps.sgnLon = gps_handle.fix.longitude;
        gps.StatLon = fabs(gps_handle.fix.longitude);
        gps.StatEW = gps_handle.fix.longitude < 0 ? 'W' : 'E';
    }

    if (ALTITUDE_SET == (ALTITUDE_SET & gps_handle.set)) {
        gps.StatAlt = gps_handle.fix.altitude;
    }

    if (gps.sgnLon != 0) {
        double x, y;
        LLH2XYZ(gps.sgnLat, gps.sgnLon, gps.StatAlt, &x, &y);

        gps_pos_t* pos = &gps.POS_data[gps.POS_seq_w];

        pos->lat = gps.sgnLat;
        pos->lon = gps.sgnLon;
        pos->x = x;
        pos->y = y;

        gps.POS_seq_w = (gps.POS_seq_w + 1) % GPS_POS_SAMPS;
        if (gps.POS_len < GPS_POS_SAMPS) gps.POS_len++;
    }

    if (gps_handle.set & SATELLITE_SET) {
        gps.FFTch = gps_handle.satellites_visible;
        gps.tracking = gps_handle.satellites_visible;
        gps.good = gps_handle.satellites_visible;
        gps.sats_used = gps_handle.satellites_used;
        memset(gps.shadow_map, 0, sizeof(gps.shadow_map));
        memset(gps.ch, 0, sizeof(gps.ch));
        int i;
        for (i = 0; i < gps_handle.satellites_visible && i < GPS_MAX_CHANS; i++) {
            // The constellation id is passed as the integer the report carries:
            // the numbering gpsd documents for it covers one constellation more
            // than this tree has letters for, and its header warns that other
            // receivers use different mappings, so it is named only if it is one
            // sat_s() has an entry for.
            int sat = gps_sat_claim(Sats, MAX_SATS, gps_handle.skyview[i].gnssid, gps_handle.skyview[i].PRN);
            gps.ch[i].snr = gps_handle.skyview[i].ss;
            gps.ch[i].sat = sat;
            gps.ch[i].el = gps_handle.skyview[i].elevation;
            gps.ch[i].az = gps_handle.skyview[i].azimuth;

            gps.ch[i].has_soln = gps_handle.skyview[i].used;

            // The tables the rest of this writes into are indexed by the slot
            // and by the minute of the last timed solution, and either index can
            // mean "there is nothing to index": the table was full, the
            // constellation cannot be named, or no report with a time in it has
            // arrived yet. Both answers are -1, which is one before the start of
            // an array that is still mapped and still writable.
            if (!gps_sat_index_valid(sat, MAX_SATS) ||
                !gps_azel_row_valid(gps.last_samp, AZEL_NSAMP))
                continue;

            // already have az/el for this sat in this sample period?
            if (gps.el[gps.last_samp][sat])
                continue;

            const int el = std::round(gps.ch[i].el);
            const int az = std::round(gps.ch[i].az);

            // printf("%s NEW EL/AZ=%2d %3d\n", PRN(sat), el, az);
            if (az < 0 || az >= 360 || el <= 0 || el > 90)
                continue;

            gps.shadow_map[az] |= gps_shadow_bit(el);

            // special treatment for QZS_3
            SATELLITE* s = &Sats[sat];
            if (s->type == QZSS && s->prn == 199) {
                gps.qzs_3.az = az;
                gps.qzs_3.el = el;
            }

            gps.el[gps.last_samp][sat] = el;
            gps.az[gps.last_samp][sat] = az;
        }
        for (; i < GPS_MAX_CHANS; i++) {
            gps.ch[i].sat = -1;
        }
    }

    // What the published "fixes" counts: reports that stated a position. It used
    // to be incremented for every report that had a mode at all, and reassigned to
    // satellites_used by every report that had a skyview, so it was neither a count
    // nor the satellite count -- see gps/gps_time.h.
    gps_fix_counted(&gps.fixes, &gps.fixes_min_incr, &gps.fixes_hour_incr,
        gps_report_is_fix(gps_handle.fix.mode, LATLON_SET == (LATLON_SET & gps_handle.set)));

    // at startup immediately indicate first solution
    if (gps.fixes_min == 0) gps.fixes_min++;

    // at startup incrementally update until first hour sample period has ended
    if (gps.fixes_hour_samples <= 1) gps.fixes_hour++;

    lock_leave(&gps_lock);
}
