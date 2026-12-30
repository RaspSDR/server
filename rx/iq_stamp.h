#pragma once

#include "types.h"
#include "gps/gps_time.h"
#include "sample_clock.h"

#include <string.h>

// The GPS stamp the server puts in each sound-stream IQ packet, as a TDoA
// consumer reads it (snd_pkt_iq_t.h in rx/rx_sound.h).
//
// A block carries a second only when both halves of the reference are present:
// the sample clock tick of the block itself (init/sample_clock.cpp, from the
// anchor the FPGA latched at a PPS edge) and the tick of the last GPS solution.
// Without either one there is nothing to measure the block against, so the
// packet says so instead of reporting a second computed from an absent anchor.
//
// The fields are one byte and two 32-bit words, so a value outside what they can
// name has to be turned into the "no stamp" answer rather than wrapped: casting
// a negative or out-of-range double to an unsigned integer is undefined, and on
// ARM it would land on the wire as an apparently valid timestamp.
//
// The check is a range test rather than isfinite(). This tree is built with
// -ffast-math, under which the compiler is entitled to assume no NaN or infinity
// appears at all -- measured in this build, sqrt(-1.0) reports is_nan 0 -- so a
// NaN cannot be reasoned about, or asserted on, here. What is refused on its
// value is anything outside a GPS week, and the tests pin that.

#define IQ_STAMP_WEEK_SEC GPS_WEEK_SEC   // seconds in a GPS week (gps/gps_time.h)

// last_gps_solution is the age of the position solution in seconds; 255 is the
// "there is none" the receiver already uses, and a solution older than that is
// reported as 254 rather than truncated into the reserved value.
#define IQ_STAMP_NO_SOLUTION 255
#define IQ_STAMP_MAX_SOLUTION_AGE 254

typedef struct {
    u4_t gpssec;              // whole GPS seconds of the block, 0 when unstamped
    u4_t gpsnsec;             // fractional part, in ns
    u1_t last_gps_solution;   // seconds since the position solution, 255 = none
} iq_stamp_t;

// `block_sec` is the GPS second of the block, `solution_age` how many seconds
// that block sits from the position solution the client is being told about
// (negative when the block is behind it, which is the normal direction), and
// `first_block` marks the first stamped packet of a channel, which has no
// previous packet to take a fraction from. Returns the header fields.
//
// The age is a distance in the sample clock's own ticks rather than a difference
// of two seconds: the ticks come from the same anchor the second was measured
// from, and a difference of seconds has to be thrown away at the week boundary
// where it reads almost a whole week.
static inline iq_stamp_t iq_stamp_header(double block_sec, double solution_age, bool first_block) {
    iq_stamp_t stamp;

    // A second outside the GPS week is not a stamp: the caller owns the fmod()
    // that keeps it inside one, and the block is reported as unstamped.
    if (!(block_sec >= 0.0 && block_sec < IQ_STAMP_WEEK_SEC)) {
        stamp.gpssec = 0;
        stamp.gpsnsec = 0;
        stamp.last_gps_solution = IQ_STAMP_NO_SOLUTION;
        return stamp;
    }

    stamp.gpssec = (u4_t)block_sec;

    // The fraction of the second the block starts at, relative to the whole
    // second just published.
    double fraction = block_sec - (double)stamp.gpssec;
    stamp.gpsnsec = first_block ? 0 : (u4_t)(fraction * 1e9);

    // How old the solution is. The distance is what matters, not which side of
    // the solution the block is on: a block in the pipeline normally sits behind
    // it, which would be negative and would not fit the byte.
    double age = solution_age;
    if (age < 0.0)
        age = -age;

    // clamped rather than cast: 255 is the "no solution" value, and a truncated
    // 255.5 or an absurd age must not reach the wire as a plausible byte
    if (!(age < (double)IQ_STAMP_MAX_SOLUTION_AGE))
        age = (double)IQ_STAMP_MAX_SOLUTION_AGE;

    stamp.last_gps_solution = first_block ? 0 : (u1_t)age;

    return stamp;
}

// How many channels this receiver offers to be TDoA sampled, or -1 for "do not
// sample me".
//
// The number is what the TDoA service decides with, and what this server enforces
// against a connection that identifies itself as the service, so both places have
// to answer from the same rule -- which is why it is here rather than open-coded
// at each call site.
//
// `configured` is tdoa_nchans as the operator set it (-1 meaning "never set", i.e.
// offer every channel), `gps_tstamp` is the admin switch that puts a GPS stamp on
// the sound stream at all, and the two sample clock states are the live answer to
// "are the samples on the GPS grid" and "can a GPS second be attached to them".
//
// The states are part of the rule because the offer is a promise about the data.
// A receiver whose anchor is missing (the VHF bitstream has no room for it), or
// whose PPS edge has stopped arriving, ships unstamped IQ: the packets are still
// monotonic and still carry a plausible second, so a service that sampled one of
// those channels during that window would cross-correlate timestamps that measure
// nothing and would have no way to know. The config switch cannot see that state;
// only the clock can. Advertising -1 for the length of an RX chain reset costs the
// service one polling round, which is the correct price.
static inline int iq_stamp_tdoa_channels(int configured, int rx_chans, bool gps_tstamp,
        sample_clock_reason_t stamp_state, sample_clock_reason_t edge_state) {
    if (!gps_tstamp)
        return -1;

    if (configured == -1)
        configured = rx_chans;

    if (stamp_state != SAMPLE_CLOCK_OK || edge_state != SAMPLE_CLOCK_OK)
        return -1;

    return configured;
}

// Which connections the offer above applies to.
//
// A sampler says who it is with "SET ident_user=", and that name is the only
// thing that separates it from an ordinary listener: it is what makes the
// tdoa_nchans limit bind on it, and what makes it show up in the owner's TDoA
// user count. So the rule has to cover every caller that samples -- the external
// service ("TDoA_service") and the browser panel ("TDoA-panel") -- or a panel
// taking several channels of a receiver looks, to that receiver's owner, like a
// handful of ordinary listeners.
//
// A prefix match, deliberately: anyone who names themselves TDoA is claiming to
// be a sampler, and the effect of believing them is that the TDoA limit binds
// them. It is not a way around the limit.
#define IQ_STAMP_TDOA_IDENT "TDoA"

static inline bool iq_stamp_tdoa_ident(const char* ident_user) {
    return ident_user &&
        strncmp(ident_user, IQ_STAMP_TDOA_IDENT, sizeof(IQ_STAMP_TDOA_IDENT) - 1) == 0;
}
