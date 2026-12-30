/*
 The sound stream is the only place a TDoA service can get a time stamp for the
 samples it is cross-correlating, and it reads exactly three bytes/words of it:
 gpssec, gpsnsec and last_gps_solution (snd_pkt_iq_t.h in rx/rx_sound.h). Until
 now nothing in the tree checked what goes into them, so the one mistake that
 silently costs distance accuracy -- an out-of-range second cast to an unsigned
 int, a fraction that spills past the next second, an age truncated into the
 reserved 255 -- would only have shown up as a receiver whose TDoA results were
 subtly wrong. This pins the wire contract of rx/iq_stamp.h.
*/

#include "rx/iq_stamp.h"
#include "types.h"
#include "test_assert.h"

#include <math.h>
#include <stdio.h>

#define NS_PER_SEC 1000000000.0

int main() {
    printf("iq_stamp: the per-block GPS stamp a TDoA consumer reads\n");

    // ---- a block with no stamp is reported, never guessed ----
    iq_stamp_t stamp = iq_stamp_header(-1.0, 100000.0, false);
    REQUIRE(stamp.gpssec == 0);
    REQUIRE(stamp.gpsnsec == 0);
    REQUIRE(stamp.last_gps_solution == IQ_STAMP_NO_SOLUTION);

    // a second outside the GPS week is the same case: the caller owns the fmod(),
    // and the helper refuses to cast it into an unsigned field
    stamp = iq_stamp_header(IQ_STAMP_WEEK_SEC, 100000.0, false);
    REQUIRE(stamp.last_gps_solution == IQ_STAMP_NO_SOLUTION);
    stamp = iq_stamp_header(1e12, 100000.0, false);
    REQUIRE(stamp.gpssec == 0 && stamp.gpsnsec == 0);
    REQUIRE(stamp.last_gps_solution == IQ_STAMP_NO_SOLUTION);

    // the second is only ever in the GPS week, so a negative one is the other way
    // the caller can hand over something that is not a stamp
    stamp = iq_stamp_header(-0.5, 100000.0, false);
    REQUIRE(stamp.gpssec == 0);
    REQUIRE(stamp.last_gps_solution == IQ_STAMP_NO_SOLUTION);

    // ---- a stamped block: whole second, and a fraction that stays inside it ----
    stamp = iq_stamp_header(123456.25, 123456.0, false);
    REQUIRE(stamp.gpssec == 123456);
    REQUIRE(stamp.gpsnsec == 250000000);
    REQUIRE(stamp.last_gps_solution == 0);

    // the last second of the week is still a stamp; the week boundary itself is not
    // the last half second of the week is still a stamp, and the boundary is not
    stamp = iq_stamp_header(IQ_STAMP_WEEK_SEC - 1.5, 100000.0, false);
    REQUIRE(stamp.gpssec == (u4_t)(IQ_STAMP_WEEK_SEC - 2.0));
    REQUIRE(stamp.gpsnsec == 500000000);

    stamp = iq_stamp_header(IQ_STAMP_WEEK_SEC, 100000.0, false);
    REQUIRE(stamp.gpssec == 0);
    REQUIRE(stamp.last_gps_solution == IQ_STAMP_NO_SOLUTION);

    // The fraction has to survive the round trip a consumer does, and stay inside
    // the second it belongs to. Sixty-fourths are exact in binary at this
    // magnitude, which matters: a GCC build of this tree compiles with
    // -fsingle-precision-constant, and a decimal fraction like 0.001 added to a
    // GPS second is not the number the test then expects. The expectation here is
    // integer arithmetic.
    for (int k = 0; k < 64; k++) {
        double block_sec = 123456.0 + (double)k / 64.0;
        stamp = iq_stamp_header(block_sec, 123456.0, false);
        REQUIRE(stamp.gpssec == 123456);
        REQUIRE(stamp.gpsnsec < (u4_t)NS_PER_SEC);
        unsigned long long expected = (1000000000ULL * (unsigned long long)k) / 64ULL;
        REQUIRE((long long)stamp.gpsnsec - (long long)expected <= 1);
        REQUIRE((long long)expected - (long long)stamp.gpsnsec <= 1);
    }

    // ---- the age of the position solution ----
    // a block in the pipeline sits behind the edge the solution names, which is a
    // negative difference; the byte carries the distance, not the sign
    stamp = iq_stamp_header(123456.0, 123460.0, false);
    REQUIRE(stamp.gpssec == 123456);
    REQUIRE(stamp.last_gps_solution == 4);

    stamp = iq_stamp_header(123460.0, 123456.0, false);
    REQUIRE(stamp.last_gps_solution == 4);

    // clamped at 254 so it can never collide with the reserved 255 = no solution
    stamp = iq_stamp_header(123456.0, 123456.0 - 5000.0, false);
    REQUIRE(stamp.last_gps_solution == IQ_STAMP_MAX_SOLUTION_AGE);
    REQUIRE(stamp.last_gps_solution != IQ_STAMP_NO_SOLUTION);

    // a solution a whole week away is a lost solution, not an unstamped block
    stamp = iq_stamp_header(123456.0, 123456.0 - IQ_STAMP_WEEK_SEC, false);
    REQUIRE(stamp.gpssec == 123456);
    REQUIRE(stamp.last_gps_solution == IQ_STAMP_MAX_SOLUTION_AGE);

    // ---- the first stamped packet of a channel ----
    // there is no previous packet to take a fraction from, and the solution is by
    // definition the one just applied
    stamp = iq_stamp_header(123456.75, 123456.0, true);
    REQUIRE(stamp.gpssec == 123456);
    REQUIRE(stamp.gpsnsec == 0);
    REQUIRE(stamp.last_gps_solution == 0);

    // ---- a stream of blocks: what a correlator actually sees ----
    // 512 samples at 12 kHz is 42.666... ms, so the stamps have to advance by
    // exactly that: never backwards, never a whole second jump, and the seconds
    // and nanoseconds have to agree with each other all the way across a second
    // boundary
    double block_period = 512.0 / 12000.0;
    double prev = 0.0;
    u4_t prev_sec = 0;
    int second_changes = 0;

    for (int i = 0; i < 2500; i++) {
        double block_sec = fmod(599000.0 + i * block_period, IQ_STAMP_WEEK_SEC);
        stamp = iq_stamp_header(block_sec, block_sec, false);
        REQUIRE(stamp.last_gps_solution == 0);

        double reconstructed = (double)stamp.gpssec + (double)stamp.gpsnsec / NS_PER_SEC;
        if (i != 0) {
            double elapsed = reconstructed - prev;
            REQUIRE(elapsed > block_period - 1e-6 && elapsed < block_period + 1e-6);
            REQUIRE(stamp.gpssec == prev_sec || stamp.gpssec == prev_sec + 1);
            if (stamp.gpssec != prev_sec)
                second_changes++;
        }
        prev = reconstructed;
        prev_sec = stamp.gpssec;
    }

    // 2500 blocks of 42.67 ms is 106.7 s, so the second counter has to have moved
    // about that many times -- a stamp that froze or jumped would fail here
    printf("iq_stamp: %d second boundaries crossed over 2500 blocks\n", second_changes);
    REQUIRE(second_changes > 100 && second_changes < 115);

    printf("PASS iq_stamp\n");
    return 0;
}
