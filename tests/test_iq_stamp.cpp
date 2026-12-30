/*
 The sound stream is the only place a TDoA service can get a time stamp for the
 samples it is cross-correlating, and it reads exactly three fields of it:
 gpssec, gpsnsec and last_gps_solution (snd_pkt_iq_t.h in rx/rx_sound.h). Until
 now nothing in the tree checked what goes into them, so the mistakes that
 silently cost distance accuracy -- an out-of-range second cast to an unsigned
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
    iq_stamp_t stamp = iq_stamp_header(-1.0, 0.2, false);
    REQUIRE(stamp.gpssec == 0);
    REQUIRE(stamp.gpsnsec == 0);
    REQUIRE(stamp.last_gps_solution == IQ_STAMP_NO_SOLUTION);

    // a second outside the GPS week is the same case: the caller owns the fmod()
    // that keeps it inside one, and the helper refuses to cast it into an
    // unsigned field
    stamp = iq_stamp_header(IQ_STAMP_WEEK_SEC, 0.2, false);
    REQUIRE(stamp.last_gps_solution == IQ_STAMP_NO_SOLUTION);
    stamp = iq_stamp_header(1e12, 0.2, false);
    REQUIRE(stamp.gpssec == 0 && stamp.gpsnsec == 0);
    REQUIRE(stamp.last_gps_solution == IQ_STAMP_NO_SOLUTION);

    // the second is only ever in the GPS week, so a negative one is the other way
    // the caller can hand over something that is not a stamp
    stamp = iq_stamp_header(-0.5, 0.2, false);
    REQUIRE(stamp.gpssec == 0);
    REQUIRE(stamp.last_gps_solution == IQ_STAMP_NO_SOLUTION);

    // There is no case for a second that is not a number. This tree compiles the
    // tests with -ffast-math, under which the compiler assumes none can exist:
    // sqrt(-1.0) in a test like this one reports is_nan 0 and reaches the helper
    // as whatever the host library returns, so an assertion about it would be
    // testing the optimizer. The range test above is on values, which is what the
    // caller can produce from a tick difference that went wrong.

    // ---- a stamped block: whole second, and a fraction that stays inside it ----
    stamp = iq_stamp_header(123456.25, 0.2, false);
    REQUIRE(stamp.gpssec == 123456);
    REQUIRE(stamp.gpsnsec == 250000000);
    REQUIRE(stamp.last_gps_solution == 0);

    // the last half second of the week is still a stamp; the week boundary is not
    stamp = iq_stamp_header(IQ_STAMP_WEEK_SEC - 1.5, 0.2, false);
    REQUIRE(stamp.gpssec == (u4_t)(IQ_STAMP_WEEK_SEC - 2.0));
    REQUIRE(stamp.gpsnsec == 500000000);

    stamp = iq_stamp_header(IQ_STAMP_WEEK_SEC, 0.2, false);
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
        stamp = iq_stamp_header(block_sec, 0.2, false);
        REQUIRE(stamp.gpssec == 123456);
        REQUIRE(stamp.gpsnsec < (u4_t)NS_PER_SEC);
        unsigned long long expected = (1000000000ULL * (unsigned long long)k) / 64ULL;
        REQUIRE((long long)stamp.gpsnsec - (long long)expected <= 1);
        REQUIRE((long long)expected - (long long)stamp.gpsnsec <= 1);
    }

    // ---- the distance from the last position solution ----
    // measured in the sample clock's ticks, so the normal direction is negative:
    // a block in the pipeline sits behind the PPS edge the solution names. The
    // byte carries the distance, not the sign.
    stamp = iq_stamp_header(123456.0, -4.0, false);
    REQUIRE(stamp.gpssec == 123456);
    REQUIRE(stamp.last_gps_solution == 4);

    stamp = iq_stamp_header(123456.0, 4.0, false);
    REQUIRE(stamp.last_gps_solution == 4);

    // a block less than a second from the solution is zero seconds old; the value
    // is a whole number of seconds, so truncating is the honest answer
    stamp = iq_stamp_header(123456.0, -0.4, false);
    REQUIRE(stamp.last_gps_solution == 0);

    // clamped at 254 so it can never collide with the reserved 255 = no solution.
    // The clamp is not hypothetical: while the reference second was counted from
    // the Unix epoch and the block's second from the GPS one, every block the
    // receiver stamped was more than 500 million seconds from its own solution.
    stamp = iq_stamp_header(123456.0, -1.7e9, false);
    REQUIRE(stamp.last_gps_solution == IQ_STAMP_MAX_SOLUTION_AGE);
    REQUIRE(stamp.last_gps_solution != IQ_STAMP_NO_SOLUTION);

    stamp = iq_stamp_header(123456.0, IQ_STAMP_WEEK_SEC, false);
    REQUIRE(stamp.gpssec == 123456);
    REQUIRE(stamp.last_gps_solution == IQ_STAMP_MAX_SOLUTION_AGE);

    // ---- the first stamped packet of a channel ----
    // there is no previous packet to take a fraction from, and the solution is by
    // definition the one just applied
    stamp = iq_stamp_header(123456.75, -0.4, true);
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
        stamp = iq_stamp_header(block_sec, 0.0, false);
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


    // ---- how many channels this receiver offers to be sampled ----
    //
    // tdoa_ch on /status is what the TDoA service decides with, and the same
    // number support/stats.cpp uses to refuse a service connection. It used to be
    // read out of the configuration alone, which cannot see whether this receiver
    // is stamping anything: an HF receiver whose PPS stopped arriving, or any VHF
    // receiver at all, offered its channels and shipped IQ whose second measured
    // nothing. The offer now comes from the clock state as well.
    int chans;

    // everything green: an unset limit means every channel, an explicit one means
    // exactly that many
    chans = iq_stamp_tdoa_channels(-1, 12, true, SAMPLE_CLOCK_OK, SAMPLE_CLOCK_OK);
    REQUIRE(chans == 12);
    chans = iq_stamp_tdoa_channels(3, 12, true, SAMPLE_CLOCK_OK, SAMPLE_CLOCK_OK);
    REQUIRE(chans == 3);
    chans = iq_stamp_tdoa_channels(0, 12, true, SAMPLE_CLOCK_OK, SAMPLE_CLOCK_OK);
    REQUIRE(chans == 0);

    // the admin switch that turns the stamp off takes the receiver out of TDoA
    // whatever the clock says
    chans = iq_stamp_tdoa_channels(-1, 12, false, SAMPLE_CLOCK_OK, SAMPLE_CLOCK_OK);
    REQUIRE(chans == -1);

    // the case the configuration could not see: a bitstream with no anchor at all,
    // and a receiver that had the anchor and lost it mid-run
    chans = iq_stamp_tdoa_channels(-1, 12, true, SAMPLE_CLOCK_NO_SUPPORT, SAMPLE_CLOCK_NO_SUPPORT);
    REQUIRE(chans == -1);
    chans = iq_stamp_tdoa_channels(6, 12, true, SAMPLE_CLOCK_NO_ANCHOR, SAMPLE_CLOCK_NO_ANCHOR);
    REQUIRE(chans == -1);
    chans = iq_stamp_tdoa_channels(-1, 12, true, SAMPLE_CLOCK_RESET, SAMPLE_CLOCK_OK);
    REQUIRE(chans == -1);

    // and the other half: the ticks are on a grid but no second can be attached to
    // them, which is exactly as useless to a cross-correlator (init/sample_clock.h)
    chans = iq_stamp_tdoa_channels(-1, 12, true, SAMPLE_CLOCK_OK, SAMPLE_CLOCK_NO_PPS_TIME);
    REQUIRE(chans == -1);
    chans = iq_stamp_tdoa_channels(-1, 12, true, SAMPLE_CLOCK_OK, SAMPLE_CLOCK_CLOCK_STEP);
    REQUIRE(chans == -1);
    chans = iq_stamp_tdoa_channels(-1, 12, true, SAMPLE_CLOCK_OK, SAMPLE_CLOCK_PPS_SKIP);
    REQUIRE(chans == -1);


    // ---- which connections that offer is enforced against ----
    //
    // A connection is treated as a TDoA sampler, and limited to tdoa_nchans, only
    // if its "SET ident_user=" name is recognised as one. The browser panel opens
    // its own sound streams and names itself, so if the rule only matched the
    // external service's name the panel could take channel after channel and each
    // would be counted as an ordinary listener. An unrecognised name is not a
    // loophole in the other direction either: it just means an ordinary listener.
    REQUIRE(iq_stamp_tdoa_ident("TDoA_service"));
    REQUIRE(iq_stamp_tdoa_ident("TDoA_service/1.2"));
    REQUIRE(iq_stamp_tdoa_ident("TDoA-panel"));
    REQUIRE(iq_stamp_tdoa_ident("TDoA"));

    REQUIRE(!iq_stamp_tdoa_ident(NULL));
    REQUIRE(!iq_stamp_tdoa_ident(""));
    // not a prefix match in the wrong direction, and the name is case-sensitive
    REQUIRE(!iq_stamp_tdoa_ident("My TDoA panel"));
    REQUIRE(!iq_stamp_tdoa_ident("panel TDoA"));
    REQUIRE(!iq_stamp_tdoa_ident("tdoa_service"));
    REQUIRE(!iq_stamp_tdoa_ident("kiwirecorder"));

    printf("PASS iq_stamp\n");
    return 0;
}
