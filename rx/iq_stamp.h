#pragma once

#include "types.h"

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
// The check is a range test rather than isfinite(): the tree is built with
// fast-math options, under which a NaN is not something the compiler has to
// preserve. A number that fails the range test -- including one that is not a
// number, which fails every comparison -- is refused here, and the tests pin
// that.

#define IQ_STAMP_WEEK_SEC 604800.0        // seconds in a GPS week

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

// `block_sec` is the GPS second of the block, `solution_sec` the second of the
// position solution the client is being told about, and `first_block` marks the
// first stamped packet of a channel, which has no previous packet to take a
// fraction from. Returns the header fields for the packet.
static inline iq_stamp_t iq_stamp_header(double block_sec, double solution_sec, bool first_block) {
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
    double age = block_sec - solution_sec;
    if (age < 0.0)
        age = -age;

    // clamped rather than cast: 255 is the "no solution" value, and a truncated
    // 255.5 or an absurd age must not reach the wire as a plausible byte
    if (!(age < (double)IQ_STAMP_MAX_SOLUTION_AGE))
        age = (double)IQ_STAMP_MAX_SOLUTION_AGE;

    stamp.last_gps_solution = first_block ? 0 : (u1_t)age;

    return stamp;
}
