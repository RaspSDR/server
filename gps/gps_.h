//////////////////////////////////////////////////////////////////////////
// Homemade GPS Receiver
// Copyright (C) 2013 Andrew Holme
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <http://www.gnu.org/licenses/>.
//
// http://www.holmea.demon.co.uk/GPS/Main.htm
//////////////////////////////////////////////////////////////////////////

#pragma once

#include "types.h"
#include "kiwi.h"
#include "config.h"
#include "printf.h"
#include "coroutines.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>

// select debugging
//#define TEST_VECTOR
#define QUIET

void gps_main(int argc, char* argv[]);

// The PPS half on its own: the task that names the second the IQ stamps are
// measured from, without the gpsd connection that fills in a position. The
// native harness runs this, because its fake hardware reports a sample anchor and
// a PPS edge, and without the task pairing them nothing downstream of the IQ
// header can be exercised.
void gps_pps_main();


///////////////////////////////////////////////////////////////////////////////
// Official GPS constants

const double PI = 3.1415926535898;

const double MU = 3.986005e14;          // WGS 84: earth's gravitational constant for GPS user
const double OMEGA_E = 7.2921151467e-5; // WGS 84: earth's rotation rate

const double C = 2.99792458e8; // Speed of light

const double F = -4.442807633e-10; // -2*sqrt(MU)/pow(C,2)

///////////////////////////////////////////////////////////////////////////////

typedef enum { Navstar,
               SBAS,
               E1B,
               BeiDou,
               IMESS,
               QZSS,
               GLONASS } sat_e;
const char sat_s[] = { 'N', 'S', 'E', 'B', 'I', 'Q', 'G' };
const int sat_base[] = { 0, 0, 0, 400, 0, 102, 64 };

typedef struct {
    int prn;
    sat_e type;

    int sat;
    char prn_s[10];
    bool busy;
} SATELLITE;

extern SATELLITE Sats[];

#define MAX_SATS 156

// A slot of the table that names no satellite yet. It is what the 0xff memset
// gps.cpp does at startup leaves behind (-1 for an int), and the table has no
// other empty marker.
#define SAT_SLOT_FREE -1

// The number of constellations the naming table above covers. gpsd's satellite
// reports carry a constellation id of their own, whose published encoding runs
// past this: the u-blox numbering it mostly uses has room for NavIC/IRNSS, and
// its own header says other receivers use different mappings.
#define SAT_TYPE_COUNT ((int)(sizeof(sat_s) / sizeof(sat_s[0])))

// Whether a constellation id names one of the constellations above, i.e. one this
// tree has a letter and a PRN base for. See SAT_TYPE_COUNT for why the id from a
// satellite report has to be asked rather than assumed.
static inline bool gps_sat_type_valid(int type, int n) {
    return type >= 0 && type < n;
}

// The slot of a satellite table that names this satellite: the existing one if
// the table already has it, otherwise the first free one (which the caller
// claims by writing it). Neither, when the table is full.
//
// Returning -1 rather than one-past-the-end is the point. The value comes back
// as the index of this table again, and as the column of the per-satellite az/el
// tables of gps_t, so an out-of-range answer is not a miss but a write outside
// all of them -- and one no caller could see, because a slot that far is still
// readable memory.
//
// MAX_SATS is reachable in normal service. A slot is kept per constellation and
// PRN and is never released, so what accumulates over a receiver's uptime is
// every PRN it has ever reported in every constellation: the PRN ranges gpsd
// documents for a u-blox-numbered skyview are 32 for GPS, 36 for Galileo, 37 for
// BeiDou, 32 for GLONASS and up to 39 for SBAS, which is 176 before QZSS, IMES or
// NavIC are counted.
static inline int gps_sat_slot(SATELLITE* table, int n, sat_e type, int prn) {
    int free_slot = SAT_SLOT_FREE;

    for (int i = 0; i < n; i++) {
        if (table[i].prn == prn && table[i].type == type)
            return i;

        if (free_slot == SAT_SLOT_FREE && table[i].prn == SAT_SLOT_FREE)
            free_slot = i;
    }

    return free_slot;
}

// The slot of a satellite table that names this satellite, claiming and naming a
// free one the first time it is seen. `type` is the constellation id from a
// satellite report, kept as the integer it arrives as rather than cast to sat_e:
// it is checked against the naming table before it is allowed to index it, and
// SAT_SLOT_FREE is the answer for an id this tree has no name for as well as for
// a table with nothing left.
//
// Both answers have to be refused rather than written: the index comes back as
// the column of the az/el tables of gps_t as well, so a slot outside this table
// is outside those too.
static inline int gps_sat_claim(SATELLITE* table, int n, int type, int prn) {
    if (!gps_sat_type_valid(type, SAT_TYPE_COUNT))
        return SAT_SLOT_FREE;

    int slot = gps_sat_slot(table, n, (sat_e)type, prn);
    if (slot == SAT_SLOT_FREE)
        return SAT_SLOT_FREE;

    if (table[slot].prn == SAT_SLOT_FREE) {
        table[slot].prn = prn;
        table[slot].type = (sat_e)type;
        snprintf(table[slot].prn_s, sizeof(table[slot].prn_s), "%c%d", sat_s[type], prn);
    }

    return slot;
}

// Whether an index from gps_sat_slot() may be used against the satellite tables.
// The -1 says the table was full, and the channels report it as a satellite that
// has no slot: gps_chan_t.sat is published to the admin page with this same
// guard, because a channel naming nothing must not be rendered as if it named
// something.
static inline bool gps_sat_index_valid(int slot, int n) {
    return slot >= 0 && slot < n;
}

// Whether the minute an az/el reading is filed under names a row of gps_t's
// az/el tables. It is set from a timed solution (update_gps_info_before), so it
// is still the -1 "not set yet" for every report that arrives before the first
// one -- which is what an acquiring receiver sends, since a report with no fix
// carries no time. az[-1] is not a row that does not exist: it is the last row of
// the table that happens to sit in front of el[], so the reading is filed where
// nothing reads it back and an earlier row is overwritten.
static inline bool gps_azel_row_valid(int row, int n) {
    return row >= 0 && row < n;
}

// Which bit of the shadow map an elevation lights. gps_t::shadow_map is one u4_t
// per azimuth degree, and elevation 0..90 is quantized onto its 32 bits, so a
// satellite at the zenith lights bit 31 -- the sign bit of int. `1 << 31` is
// undefined for a signed shift, and nothing in the build says so: measured here,
// clang and gcc are both silent with -Wall -Wextra -Wconversion, and clang's
// -fsanitize=undefined,shift does not flag it either. The value the codegen
// happened to produce (-2147483648 as int, 0x80000000 once widened) is all that
// kept the top of the sky drawn, so the literal has to be unsigned for that to be
// a rule rather than luck.
//
// The caller bounds el (gps.cpp skips el <= 0 || el > 90 first) and the shift
// would be undefined again at 32 or more, so that bound is part of the contract.
static inline u4_t gps_shadow_bit(int el) {
    return 1u << (int)round(el / 90.0 * 31.0);
}

//////////////////////////////////////////////////////////////
// User interface

typedef enum {
    STAT_SAT,
    STAT_POWER,
    STAT_WDOG,
    STAT_SUB,
    STAT_LAT,
    STAT_LON,
    STAT_ALT,
    STAT_TIME,
    STAT_DOP,
    STAT_LO,
    STAT_CA,
    STAT_PARAMS,
    STAT_ACQUIRE,
    STAT_EPL,
    STAT_NOVFL,
    STAT_DEBUG,
    STAT_SOLN
} STAT;

#define GPS_ERR_SLIP  1
#define GPS_ERR_CRC   2
#define GPS_ERR_ALERT 3
#define GPS_ERR_OOS   4
#define GPS_ERR_PAGE  5

typedef struct {
    int az, el;
} azel_t;

typedef struct {
    int sat;
    int snr;
    int rssi, gain;

#define GPS_N_AGE (8 + SPACE_FOR_NULL)
    char age[GPS_N_AGE];
    bool too_old;
    int wdog;
    int hold, ca_unlocked, parity, alert;
    int sub, sub_renew;
    int novfl, frames, par_errs;
    int az, el;
    int has_soln;
    int ACF_mode;
} gps_chan_t;

typedef struct {
    int x, y;
    float lat, lon;
} gps_pos_t;

typedef struct {
    float lat, lon;
} gps_map_t;

typedef struct {
    int n_Navstar, n_QZSS, n_E1B;
    bool acquiring, tLS_valid;

    // Satellites the last solution actually used, which is a different number from
    // the fixes= counter and is published separately: one is the quality of the
    // last solution, the other how many solutions arrived.
    int sats_used;
    unsigned start, ttff;
    int tracking, good, FFTch;

    int last_samp_hour;
    u4_t fixes, fixes_min, fixes_min_incr;
    u4_t fixes_hour, fixes_hour_incr, fixes_hour_samples;

    double StatWeekSec, StatDaySec;
    int StatDay; // 0 = Sunday

    // Whether the grid the IQ stamps are named in can be believed as of the last
    // PPS edge pps_task() looked at: that edge's timestamp sat near a second
    // boundary, and consecutive edges have been naming consecutive seconds.
    // Written by pps_task, read by the witness the solution reports are compared
    // with below -- the witness is measured against this grid, so without it
    // there is nothing to measure against.
    bool pps_grid_valid;

    // The last witness: the grid second the solution arrived at, and whether
    // anything has published a distance for it. pps_task() drops the published
    // number once this is older than GPS_WITNESS_MAX_AGE_S, so a link that has
    // gone silent says "none to compare" rather than showing a distance that
    // grows by one second for every second nobody listens.
    double witness_arrival_sec;
    bool witness_valid;
    double StatLat, StatLon, StatAlt, sgnLat, sgnLon;
    char StatNS, StatEW;
    signed delta_tLS, delta_tLSF;

    // The leap offset this receiver decoded for itself, or 0 when its sentences
    // carry none. Not the same thing as delta_tLS, which is the offset the
    // solution's second was named with and may have come from the published
    // table. The PPS edge the samples are stamped against picks its own offset
    // from the same table (gps/gps_time.h), and this is the only input that can
    // say the receiver knows better.
    signed leap_sec_reported;
    int soln_type;
    gps_chan_t ch[GPS_MAX_CHANS];

//#define AZEL_NSAMP (4*60)
#define AZEL_NSAMP 60
    int az[AZEL_NSAMP][MAX_SATS];
    int el[AZEL_NSAMP][MAX_SATS];
    int last_samp;

    u4_t shadow_map[360];
    azel_t qzs_3;

#define GPS_POS_SAMPS 64
    gps_pos_t POS_data[GPS_POS_SAMPS];
    u4_t POS_seq, POS_len, POS_seq_w, POS_seq_r;

#define GPS_MAP_SAMPS 16
    gps_map_t MAP_data_seq[GPS_MAP_SAMPS];
    u4_t MAP_next, MAP_len, MAP_seq_w, MAP_seq_r;

} gps_t;

extern gps_t gps;

extern const char* Week[];

struct UMS {
    int u, m;
    double fm, s;
    UMS(double x) {
        u = trunc(x);
        x = (x - u) * 60;
        fm = x;
        m = trunc(x);
        s = (x - m) * 60;
    }
};

typedef struct { /* time struct */
    time_t time; /* time (s) expressed by standard time_t */
    double sec;  /* fraction of second under 1 s */
} gtime_t;

extern lock_t gps_lock;