/*
 The receiver can only timestamp an IQ block if the sample clock the FPGA latched
 at a PPS edge can be carried forward to that block's place in the RX stream
 (init/sample_clock.cpp). Carrying it forward is where the failure modes are: the
 tick counter is 32 bits and wraps every 35 s, an RX chain reset restarts the
 frame counters under a sequence number that keeps running, the DMA ring silently
 overwrites a reader that falls behind, and a full FIFO drops words without
 moving the frame counter.

 The scenario modelled here is the HF configuration (122.88 MHz, rx_decim 10240,
 24 words per frame) with the RX chain reset at a known tick, so the frame
 strobes land at known ticks and the model's answer can be stated absolutely
 instead of being replayed from its own arithmetic. What is pinned is that the
 grid stays exactly where the first anchor put it, and that each of those failure
 modes stops the timestamps rather than silently moving them, because a block
 given a wrong timestamp is worse for TDoA than a block admitted to have none.

 A GPS second needs a second thing on top of the grid: the interval the FPGA's
 PPS counter measured has to be tied to the anchor that edge produced, which is
 what sample_pps_anchor() and sample_clock_pps_edge() decide. The receiver-wide
 calls at the bottom of init/sample_clock.cpp are checked against a scripted
 driver here too, because the step from "the driver's word count" to "this
 block's first sample" is exactly where an off-by-one-block error would hide.
*/

#include "coroutines.h"
#include "peri.h"
#include "sample_clock.h"
#include "test_assert.h"

#include <stdio.h>
#include <string.h>

// the scripted driver behind the receiver-wide calls
typedef struct {
    bool have;
    sample_stamp_t st;
} hw_read_t;

static hw_read_t hw_q[8];
static int hw_qn, hw_qi;
static u64_t hw_pps_clocks;
static bool hw_support = true;   // whether this bitstream has the anchor at all

static void hw_clear() {
    hw_qn = 0;
    hw_qi = 0;
}

static void hw_push(bool have, const sample_stamp_t* st) {
    REQUIRE(hw_qn < (int)(sizeof(hw_q) / sizeof(hw_q[0])));
    hw_q[hw_qn].have = have;
    hw_q[hw_qn].st = *st;
    hw_qn++;
}

// Reads past the script repeat the last entry: the data pump polls the anchor
// many times between PPS edges, and that is the ordinary case.
// The HF bitstream implements the anchor; the VHF build does not, and neither
// does a driver predating RX_GET_STAMP. The scripted hardware says which.
bool fpga_sample_stamp_available() {
    return hw_support;
}

bool fpga_sample_stamp(sample_stamp_t* st) {
    if (!hw_support || hw_qn == 0)
        return false;

    hw_read_t* r = (hw_qi < hw_qn) ? &hw_q[hw_qi] : &hw_q[hw_qn - 1];
    hw_qi++;

    if (!r->have)
        return false;

    *st = r->st;
    return true;
}

uint64_t fpga_read_pps() {
    return hw_pps_clocks;
}

// The module serialises its model against the two tasks that reach it; the test
// is single threaded, so the locks only have to be the shape they are used with.
void _lock_init(lock_t* lock, const char* name, bool recursive) {
    REQUIRE(recursive == false);
    lock->magic_b = LOCK_MAGIC_B;
    lock->name = name;
    lock->magic_e = LOCK_MAGIC_E;
}

void lock_enter(lock_t* lock) {
    REQUIRE(lock->magic_b == LOCK_MAGIC_B);
    REQUIRE(lock->magic_e == LOCK_MAGIC_E);
}

void lock_leave(lock_t* lock) {
    REQUIRE(lock->magic_b == LOCK_MAGIC_B);
    REQUIRE(lock->magic_e == LOCK_MAGIC_E);
}

void lock_dump() {}
bool lock_check() { return true; }

static const u4_t ADC_HZ = 122880000U;      // HF ADC clock
static const u4_t RX_DECIM = 10240U;        // 256 * fpga_rx_decim(40)
static const u4_t WPF = 24U;                // 2 * rx_chans(12)
static const u4_t MAX_LAG = 131000U;
static const u64_t RESET_TICK = 5000U;      // free-running tick of the chain reset
static const u4_t NRX_SAMPS = 120U;         // samples per channel per DMA block

static sample_clock_t sc;

// An anchor taken `clocks` after the RX chain reset, `phase` clocks into a frame
// period. A frame completes RX_DECIM clocks after the previous one, so the
// strobe of frame f is at RESET_TICK + (f + 1) * RX_DECIM.
static void stamp_at(sample_stamp_t* st, u4_t seq, u64_t clocks, u4_t phase) {
    u64_t edge = RESET_TICK + clocks + phase;

    memset(st, 0, sizeof(*st));
    st->seq = seq;
    st->lat_tick = (u4_t)edge; // the FPGA reports 32 bits
    st->lat_frames = (u4_t)((clocks + phase - 1) / RX_DECIM);
    // the strobe of frame lat_frames-1 is the last one strictly before the edge
    st->delta = (u4_t)(clocks + phase - (u64_t)st->lat_frames * RX_DECIM);
    st->lat_words = (u64_t)st->lat_frames * WPF;
    st->live_words = st->lat_words;
    st->write_words = st->lat_words;
    st->lag_words = 1000;
    st->read_words = st->lat_words - 1000;
}

// seconds of the free-running clock, without overflowing a 32-bit multiply
#define SECS(n) ((u64_t)(n) * ADC_HZ)

static u64_t expect_tick(u64_t frame) {
    return RESET_TICK + (frame + 1) * RX_DECIM;
}

// the whole point of the model: any frame on the grid maps to the tick the
// hardware produced it at, not just the one the anchor names
static void check_grid(u64_t from, u64_t to) {
    for (u64_t f = from; f <= to; f++)
        REQUIRE(sample_clock_tick(&sc, f) == expect_tick(f));
}

int main() {
    sample_clock_init(&sc, RX_DECIM, WPF, MAX_LAG);

    sample_stamp_t st;

    // nothing read yet: no stamps, and the reason says why
    REQUIRE(!sc.anchored);
    REQUIRE(sc.reason == SAMPLE_CLOCK_NO_ANCHOR);
    REQUIRE(sample_clock_tick(&sc, 0) == 0);

    // an anchor the FPGA has never written: zero words and no sequence number is
    // the state a receiver with no PPS input sits in, and it has to be reported
    // as "no anchor" rather than as a broken edge
    memset(&st, 0, sizeof(st));
    REQUIRE(sample_clock_update(&sc, &st) == SAMPLE_CLOCK_NO_ANCHOR);
    REQUIRE(!sc.anchored);

    // The sequence number is 16 bits, so it does return to zero after roughly
    // 18 h of PPS edges. A zero sequence number with a frame count behind it is a
    // sequence number like any other, not the absence of an anchor.
    stamp_at(&st, 0, SECS(10), 5000);
    REQUIRE(sample_clock_update(&sc, &st) == SAMPLE_CLOCK_OK);
    REQUIRE(sc.anchored);
    sample_clock_init(&sc, RX_DECIM, WPF, MAX_LAG);

    // an anchor before the CIC had completed a frame cannot place anything
    stamp_at(&st, 1, SECS(10), 5000);
    st.lat_frames = 0;
    REQUIRE(sample_clock_update(&sc, &st) == SAMPLE_CLOCK_NO_FRAME);
    REQUIRE(!sc.anchored);

    // first usable anchor: 10 s of a free-running clock after the chain reset
    stamp_at(&st, 1, SECS(10), 5000);
    REQUIRE(st.lat_frames == (SECS(10) + 5000) / RX_DECIM);
    REQUIRE(st.delta == 5000);
    REQUIRE(sample_clock_update(&sc, &st) == SAMPLE_CLOCK_OK);
    REQUIRE(sc.anchored);
    check_grid(0, st.lat_frames + 4);

    // an absolute word count only names a frame when it lands on a boundary
    u64_t frame;
    REQUIRE(sample_clock_frame(&sc, (u64_t)st.lat_frames * WPF, &frame));
    REQUIRE(frame == st.lat_frames);
    REQUIRE(!sample_clock_frame(&sc, (u64_t)st.lat_frames * WPF + 1, &frame));
    REQUIRE(!sample_clock_frame(&sc, (u64_t)(st.lat_frames + 1) * WPF - 1, &frame));

    // re-reading the same anchor must not move the model
    u64_t tick_ext = sc.tick_ext;
    REQUIRE(sample_clock_update(&sc, &st) == SAMPLE_CLOCK_OK);
    REQUIRE(sc.tick_ext == tick_ext);
    check_grid(0, st.lat_frames + 4);

    // one second later: 122880000 ticks and 12000 frames, and the grid the
    // blocks are stamped on stays exactly where the first anchor put it
    stamp_at(&st, 2, SECS(11), 6000);
    REQUIRE(sample_clock_update(&sc, &st) == SAMPLE_CLOCK_OK);
    REQUIRE(sc.tick_ext == RESET_TICK + SECS(11) + 6000);
    check_grid(0, st.lat_frames + 4);

    // the oscillator is steered, not perfect: 3000 ticks of accumulated offset
    // over the second is a normal rate, not a broken grid
    stamp_at(&st, 3, SECS(12) + 3000, 7000);
    REQUIRE(sample_clock_update(&sc, &st) == SAMPLE_CLOCK_OK);
    check_grid(0, st.lat_frames + 4);

    // a snapshot the driver could not read coherently is skipped, not trusted
    stamp_at(&st, 4, SECS(13) + 3000, 7000);
    st.unstable = true;
    tick_ext = sc.tick_ext;
    REQUIRE(sample_clock_update(&sc, &st) == SAMPLE_CLOCK_UNSTABLE);
    REQUIRE(sc.anchored);
    REQUIRE(sc.tick_ext == tick_ext);

    // ... and the next coherent read of the same edge is used
    st.unstable = false;
    REQUIRE(sample_clock_update(&sc, &st) == SAMPLE_CLOCK_OK);
    REQUIRE(sc.tick_ext == RESET_TICK + SECS(13) + 3000 + 7000);

    // the tick counter wraps every 35 s: a chain that has run 200 s is the
    // ordinary case, not an edge one
    sample_clock_init(&sc, RX_DECIM, WPF, MAX_LAG);
    for (u64_t sec = 10; sec <= 200; sec += 10) {
        stamp_at(&st, (u4_t)sec, SECS(sec), 5000);
        REQUIRE(sample_clock_update(&sc, &st) == SAMPLE_CLOCK_OK);
        REQUIRE(sc.anchored);
    }
    REQUIRE(st.lat_tick == (u4_t)(RESET_TICK + SECS(200) + 5000));
    check_grid(st.lat_frames - 30, st.lat_frames + 4);

    // 42 s with no anchor read: the 32-bit difference cannot be unwrapped, so
    // the model says so and restarts from the new anchor on the same grid
    stamp_at(&st, 300, SECS(242), 5000);
    REQUIRE(sample_clock_update(&sc, &st) == SAMPLE_CLOCK_GRID);
    REQUIRE(sc.resyncs == 1);
    REQUIRE(sc.anchored);
    check_grid(st.lat_frames - 30, st.lat_frames + 4);

    // words the DMA FIFO refused break the frame -> buffer relation for good
    stamp_at(&st, 301, SECS(243), 5000);
    st.lost = 24;
    REQUIRE(sample_clock_update(&sc, &st) == SAMPLE_CLOCK_LOST);
    REQUIRE(!sc.anchored);
    REQUIRE(sample_clock_tick(&sc, st.lat_frames - 1) == 0);

    // a reader that left the ring had samples overwritten under it: same effect
    sample_clock_init(&sc, RX_DECIM, WPF, MAX_LAG);
    stamp_at(&st, 1, SECS(10), 5000);
    REQUIRE(sample_clock_update(&sc, &st) == SAMPLE_CLOCK_OK);
    stamp_at(&st, 2, SECS(11), 5000);
    st.lag_words = MAX_LAG + 1;
    REQUIRE(sample_clock_update(&sc, &st) == SAMPLE_CLOCK_LAG);
    REQUIRE(!sc.anchored);

    // an RX chain reset: frames and words restart under a running sequence
    sample_clock_init(&sc, RX_DECIM, WPF, MAX_LAG);
    stamp_at(&st, 5, SECS(10), 5000);
    REQUIRE(sample_clock_update(&sc, &st) == SAMPLE_CLOCK_OK);
    stamp_at(&st, 6, SECS(2), 4000); // counted from the reset again
    REQUIRE(sample_clock_update(&sc, &st) == SAMPLE_CLOCK_RESET);
    REQUIRE(sc.anchored);
    // the re-anchored model names the frame the new anchor was taken on
    REQUIRE(sc.tick_ext == RESET_TICK + SECS(2) + 4000);
    REQUIRE(sample_clock_tick(&sc, st.lat_frames - 1) == RESET_TICK + SECS(2) + 4000 - st.delta);
    REQUIRE(sample_clock_tick(&sc, st.lat_frames) == RESET_TICK + SECS(2) + 4000 - st.delta + RX_DECIM);

    // ... and the first snapshot after a reset, before anything has completed
    sample_clock_init(&sc, RX_DECIM, WPF, MAX_LAG);
    stamp_at(&st, 5, SECS(10), 5000);
    REQUIRE(sample_clock_update(&sc, &st) == SAMPLE_CLOCK_OK);
    st.seq = 6;
    st.lat_frames = 0;
    REQUIRE(sample_clock_update(&sc, &st) == SAMPLE_CLOCK_NO_FRAME);
    REQUIRE(!sc.anchored);

    // fields the FPGA cannot produce are rejected rather than folded into the
    // grid: delta lives inside one frame period, phase inside one frame
    const u4_t bad_delta[] = { 0, RX_DECIM + 1, 0xffffffffU };
    for (unsigned i = 0; i < sizeof(bad_delta) / sizeof(bad_delta[0]); i++) {
        sample_clock_init(&sc, RX_DECIM, WPF, MAX_LAG);
        stamp_at(&st, 1, SECS(10), 5000);
        st.delta = bad_delta[i];
        REQUIRE(sample_clock_update(&sc, &st) == SAMPLE_CLOCK_RANGE);
        REQUIRE(!sc.anchored);
    }

    sample_clock_init(&sc, RX_DECIM, WPF, MAX_LAG);
    stamp_at(&st, 1, SECS(10), 5000);
    st.phase = WPF + 1;
    REQUIRE(sample_clock_update(&sc, &st) == SAMPLE_CLOCK_RANGE);
    REQUIRE(!sc.anchored);

    // a PPS edge landing exactly on a frame strobe reports a full delta
    sample_clock_init(&sc, RX_DECIM, WPF, MAX_LAG);
    stamp_at(&st, 1, SECS(10), 0);
    REQUIRE(st.lat_frames == (SECS(10) - 1) / RX_DECIM);
    REQUIRE(st.delta == RX_DECIM);
    REQUIRE(sample_clock_update(&sc, &st) == SAMPLE_CLOCK_OK);
    check_grid(st.lat_frames - 5, st.lat_frames + 5);

    // ---- placing another anchor's tick in the model's base ----
    // a PPS interval is measured against an anchor the data pump read on a
    // different poll, so its 32-bit tick has to be put in the same base first
    sample_clock_init(&sc, RX_DECIM, WPF, MAX_LAG);
    stamp_at(&st, 1, SECS(10), 5000);
    REQUIRE(sample_clock_update(&sc, &st) == SAMPLE_CLOCK_OK);

    u64_t ext;
    REQUIRE(sample_clock_extend_tick(&sc, st.lat_tick, st.lat_frames, &ext));
    REQUIRE(ext == sc.tick_ext);

    sample_stamp_t other;
    stamp_at(&other, 2, SECS(11), 5000);
    REQUIRE(sample_clock_extend_tick(&sc, other.lat_tick, other.lat_frames, &ext));
    REQUIRE(ext == RESET_TICK + SECS(11) + 5000);

    // an edge before the model's anchor: the frame counter says how far back
    stamp_at(&other, 2, SECS(9), 4000);
    REQUIRE(sample_clock_extend_tick(&sc, other.lat_tick, other.lat_frames, &ext));
    REQUIRE(ext == RESET_TICK + SECS(9) + 4000);

    // past a tick wrap, where the raw word is not the answer
    sample_clock_init(&sc, RX_DECIM, WPF, MAX_LAG);
    for (u64_t sec = 10; sec <= 200; sec += 10) {
        stamp_at(&st, (u4_t)sec, SECS(sec), 5000);
        REQUIRE(sample_clock_update(&sc, &st) == SAMPLE_CLOCK_OK);
    }
    stamp_at(&other, 30, SECS(205), 6000);
    const u64_t wrapped = RESET_TICK + SECS(205) + 6000;
    REQUIRE((u64_t)other.lat_tick != wrapped);
    REQUIRE(sample_clock_extend_tick(&sc, other.lat_tick, other.lat_frames, &ext));
    REQUIRE(ext == wrapped);

    // a pair of counters that does not sit on this grid is not placeable on it.
    // The two words are latched together, so they can only be apart by the
    // position of the edge inside its own frame period: one frame period is the
    // boundary, and one tick past it is not a value the FPGA can produce.
    sample_clock_init(&sc, RX_DECIM, WPF, MAX_LAG);
    stamp_at(&st, 1, SECS(10), 5000);
    REQUIRE(sample_clock_update(&sc, &st) == SAMPLE_CLOCK_OK);
    stamp_at(&other, 2, SECS(11), 5000);
    other.lat_frames += 7;
    REQUIRE(!sample_clock_extend_tick(&sc, other.lat_tick, other.lat_frames, &ext));
    other.lat_frames -= 7;
    other.lat_tick += RX_DECIM + 1;
    REQUIRE(!sample_clock_extend_tick(&sc, other.lat_tick, other.lat_frames, &ext));
    other.lat_tick -= 1;
    REQUIRE(sample_clock_extend_tick(&sc, other.lat_tick, other.lat_frames, &ext));

    // no model, nothing to place it in
    sample_clock_init(&sc, RX_DECIM, WPF, MAX_LAG);
    stamp_at(&other, 2, SECS(11), 5000);
    REQUIRE(!sample_clock_extend_tick(&sc, other.lat_tick, other.lat_frames, &ext));

    // ---- the anchors that bracket a PPS-interval read ----
    sample_stamp_t before, after, edge;
    stamp_at(&before, 41, SECS(10), 5000);
    stamp_at(&after, 41, SECS(10), 5000);
    REQUIRE(sample_pps_anchor(true, &before, true, &after, &edge) == SAMPLE_CLOCK_OK);
    REQUIRE(edge.seq == 41);

    // a PPS edge landing inside the read: the interval belongs to neither anchor
    after.seq = 42;
    REQUIRE(sample_pps_anchor(true, &before, true, &after, &edge) == SAMPLE_CLOCK_UNSTABLE);
    after.seq = 41;
    after.unstable = true;
    REQUIRE(sample_pps_anchor(true, &before, true, &after, &edge) == SAMPLE_CLOCK_UNSTABLE);
    after.unstable = false;
    REQUIRE(sample_pps_anchor(false, &before, true, &after, &edge) == SAMPLE_CLOCK_NO_ANCHOR);
    REQUIRE(sample_pps_anchor(true, &before, false, &after, &edge) == SAMPLE_CLOCK_NO_ANCHOR);

    // ---- attaching a GPS second to an edge ----
    sample_clock_init(&sc, RX_DECIM, WPF, MAX_LAG);
    stamp_at(&st, 1, SECS(10), 5000);
    REQUIRE(sample_clock_update(&sc, &st) == SAMPLE_CLOCK_OK);
    REQUIRE(!sc.pps_seq_valid);

    u64_t tick;
    stamp_at(&edge, 2, SECS(11), 5000);
    REQUIRE(sample_clock_pps_edge(&sc, &edge, &tick) == SAMPLE_CLOCK_OK);
    REQUIRE(tick == RESET_TICK + SECS(11) + 5000);
    REQUIRE(sc.pps_pairs == 1);

    stamp_at(&edge, 3, SECS(12), 5000);
    REQUIRE(sample_clock_pps_edge(&sc, &edge, &tick) == SAMPLE_CLOCK_OK);
    REQUIRE(tick == RESET_TICK + SECS(12) + 5000);

    // a second the PPS task did not read: the interval on offer is older than the
    // anchor, so it gets no tick rather than one belonging to a later edge
    stamp_at(&edge, 5, SECS(14), 5000);
    REQUIRE(sample_clock_pps_edge(&sc, &edge, &tick) == SAMPLE_CLOCK_PPS_SKIP);
    REQUIRE(tick == 0);
    REQUIRE(sc.pps_skips == 1);

    // ... and costing one second, not every second after it
    stamp_at(&edge, 6, SECS(15), 5000);
    REQUIRE(sample_clock_pps_edge(&sc, &edge, &tick) == SAMPLE_CLOCK_OK);
    REQUIRE(tick == RESET_TICK + SECS(15) + 5000);

    // reading the same edge twice is not reading a new one
    REQUIRE(sample_clock_pps_edge(&sc, &edge, &tick) == SAMPLE_CLOCK_PPS_SKIP);
    REQUIRE(tick == 0);

    // an edge with no completed frame behind it cannot be paired either
    stamp_at(&edge, 7, SECS(16), 5000);
    edge.lat_frames = 0;
    REQUIRE(sample_clock_pps_edge(&sc, &edge, &tick) == SAMPLE_CLOCK_NO_FRAME);
    REQUIRE(tick == 0);
    stamp_at(&edge, 8, SECS(17), 5000);
    REQUIRE(sample_clock_pps_edge(&sc, &edge, &tick) == SAMPLE_CLOCK_OK);
    REQUIRE(tick == RESET_TICK + SECS(17) + 5000);

    // an edge counted from a newer chain reset: the frame counter starts over
    // there but the free-running tick does not, so the latched pair is not on
    // the grid this model was built from. The data pump re-bases on the same
    // snapshot; until it does, the interval gets no tick.
    memset(&edge, 0, sizeof(edge));
    edge.seq = 9;
    edge.lat_frames = 60000;                     // five seconds of frames since the reset
    u64_t reset_tick = RESET_TICK + SECS(200);   // where the newer reset landed
    edge.lat_tick = (u4_t)(reset_tick + (u64_t)edge.lat_frames * RX_DECIM + 4000);
    edge.delta = 4000;
    REQUIRE(sample_clock_pps_edge(&sc, &edge, &tick) == SAMPLE_CLOCK_GRID);
    REQUIRE(tick == 0);
    stamp_at(&edge, 10, SECS(19), 5000);
    REQUIRE(sample_clock_pps_edge(&sc, &edge, &tick) == SAMPLE_CLOCK_OK);

    // ---- the instance the receiver runs against ----
    // no anchor reported at all: an older driver or bitstream, nothing stamped
    sample_clock_setup(RX_DECIM, WPF, MAX_LAG);
    hw_clear();
    REQUIRE(sample_clock_block_tick(NRX_SAMPS) == 0);
    REQUIRE(sample_clock_state() == SAMPLE_CLOCK_NO_ANCHOR);

    // a block starts NRX_SAMPS frames before the last word the driver handed
    // out, not at the last one and not one block off
    sample_clock_setup(RX_DECIM, WPF, MAX_LAG);
    stamp_at(&st, 1, SECS(10), 5000);
    st.read_words = (u64_t)st.lat_frames * WPF;
    st.lag_words = 0;
    hw_clear();
    hw_push(true, &st);
    u64_t last_frame = st.read_words / WPF;
    REQUIRE(sample_clock_block_tick(NRX_SAMPS) == expect_tick(last_frame - NRX_SAMPS));
    REQUIRE(sample_clock_state() == SAMPLE_CLOCK_OK);

    // the next block, same anchor: the grid does not move
    st.read_words = (last_frame + NRX_SAMPS) * WPF;
    hw_clear();
    hw_push(true, &st);
    REQUIRE(sample_clock_block_tick(NRX_SAMPS) == expect_tick(last_frame));

    // a driver that stopped reporting whole frames (a failed read) leaves the
    // block unplaced rather than guessing which frame it ended on
    st.read_words = (last_frame + NRX_SAMPS) * WPF + 1;
    hw_clear();
    hw_push(true, &st);
    REQUIRE(sample_clock_block_tick(NRX_SAMPS) == 0);
    REQUIRE(sample_clock_state() == SAMPLE_CLOCK_OK);

    // the PPS counter had nothing this second
    stamp_at(&st, 1, SECS(10), 5000);
    st.read_words = (u64_t)st.lat_frames * WPF;
    st.lag_words = 0;
    sample_clock_setup(RX_DECIM, WPF, MAX_LAG);
    hw_clear();
    hw_push(true, &st);
    last_frame = st.read_words / WPF;
    REQUIRE(sample_clock_block_tick(NRX_SAMPS) == expect_tick(last_frame - NRX_SAMPS));

    hw_pps_clocks = 0;
    u64_t clocks, edge_tick;
    REQUIRE(!sample_clock_pps_read(&clocks, &edge_tick));
    REQUIRE(clocks == 0);
    REQUIRE(edge_tick == 0);

    // the interval bracketed by the anchor it was measured across
    hw_pps_clocks = ADC_HZ;
    stamp_at(&st, 2, SECS(11), 5000);
    hw_clear();
    hw_push(true, &st);
    hw_push(true, &st);
    REQUIRE(sample_clock_pps_read(&clocks, &edge_tick));
    REQUIRE(clocks == ADC_HZ);
    REQUIRE(edge_tick == RESET_TICK + SECS(11) + 5000);
    REQUIRE(sample_clock_pps_state() == SAMPLE_CLOCK_OK);

    // an edge landing inside the PPS read: the interval is real, but which edge
    // it belongs to is not knowable, so clk.ticks stays unstamped
    sample_stamp_t newer;
    stamp_at(&newer, 3, SECS(12), 5000);
    hw_clear();
    hw_push(true, &st);
    hw_push(true, &newer);
    REQUIRE(sample_clock_pps_read(&clocks, &edge_tick));
    REQUIRE(clocks == ADC_HZ);
    REQUIRE(edge_tick == 0);
    REQUIRE(sample_clock_pps_state() == SAMPLE_CLOCK_UNSTABLE);

    // the driver could not read any anchor coherently at all
    hw_clear();
    hw_push(false, &st);
    hw_push(false, &st);
    REQUIRE(sample_clock_pps_read(&clocks, &edge_tick));
    REQUIRE(edge_tick == 0);
    REQUIRE(sample_clock_pps_state() == SAMPLE_CLOCK_NO_ANCHOR);

    // ---- an edge that pairs but cannot be named ----
    //
    // The tick pairing comes from the FPGA's own counters; the second the edge
    // falls on comes from the kernel's timestamp of the same edge. They are
    // separate facts, and an edge can pair perfectly while its second is
    // unavailable or inconsistent. Reporting that as "locked" is the claim the
    // IQ stamps cannot support, so the naming step has to be able to override it.
    sample_clock_setup(RX_DECIM, WPF, MAX_LAG);
    stamp_at(&st, 5, SECS(14), 5000);
    st.read_words = (u64_t)st.lat_frames * WPF;
    st.lag_words = 0;
    hw_pps_clocks = ADC_HZ;
    hw_clear();
    hw_push(true, &st);
    REQUIRE(sample_clock_block_tick(NRX_SAMPS) != 0);

    hw_clear();
    hw_push(true, &st);
    hw_push(true, &st);
    REQUIRE(sample_clock_pps_read(&clocks, &edge_tick));
    REQUIRE(sample_clock_pps_state() == SAMPLE_CLOCK_OK);

    sample_clock_pps_time(SAMPLE_CLOCK_NO_PPS_TIME);
    REQUIRE(sample_clock_pps_state() == SAMPLE_CLOCK_NO_PPS_TIME);

    // a later "the second is fine" does not erase a state that is standing: only
    // the next read of the hardware does, so the report cannot be talked back
    // into being locked by the same pass that failed
    sample_clock_pps_time(SAMPLE_CLOCK_OK);
    REQUIRE(sample_clock_pps_state() == SAMPLE_CLOCK_NO_PPS_TIME);

    // and the next edge, named and paired, is what clears it
    stamp_at(&st, 6, SECS(15), 5000);
    hw_clear();
    hw_push(true, &st);
    hw_push(true, &st);
    REQUIRE(sample_clock_pps_read(&clocks, &edge_tick));
    sample_clock_pps_time(SAMPLE_CLOCK_OK);
    REQUIRE(sample_clock_pps_state() == SAMPLE_CLOCK_OK);

    // ---- a bitstream with no anchor at all ----
    //
    // The anchor is in the HF build only: the 13 channel VHF bitstream has no
    // room for it. There is then nothing that will ever stamp a block, so the
    // state has to name that rather than wait for a GPS antenna, and the FPGA
    // counters must not be polled for words that do not exist.
    hw_support = false;
    sample_clock_setup(RX_DECIM, WPF, MAX_LAG);
    stamp_at(&st, 4, SECS(13), 5000);
    st.read_words = (u64_t)st.lat_frames * WPF;
    st.lag_words = 0;
    hw_clear();
    hw_push(true, &st);
    REQUIRE(sample_clock_block_tick(NRX_SAMPS) == 0);
    REQUIRE(sample_clock_state() == SAMPLE_CLOCK_NO_SUPPORT);
    REQUIRE(sample_clock_pps_state() == SAMPLE_CLOCK_NO_SUPPORT);

    // the PPS counter is in both builds, so the interval the ADC clock is
    // corrected from is still measured: only the tick of its edge is missing
    hw_pps_clocks = ADC_HZ;
    REQUIRE(sample_clock_pps_read(&clocks, &edge_tick));
    REQUIRE(clocks == ADC_HZ);
    REQUIRE(edge_tick == 0);
    REQUIRE(sample_clock_pps_state() == SAMPLE_CLOCK_NO_SUPPORT);

    // and it stays that way: no later read turns the anchor on
    hw_pps_clocks = 0;
    REQUIRE(!sample_clock_pps_read(&clocks, &edge_tick));
    hw_clear();
    hw_push(true, &st);
    REQUIRE(sample_clock_block_tick(NRX_SAMPS) == 0);
    REQUIRE(sample_clock_state() == SAMPLE_CLOCK_NO_SUPPORT);

    // the reason names go on /status verbatim, so they are something a consumer
    // parses rather than only prose for the log
    REQUIRE(strcmp(sample_clock_reason_name(SAMPLE_CLOCK_OK), "locked") == 0);
    REQUIRE(strcmp(sample_clock_reason_name(SAMPLE_CLOCK_NO_SUPPORT),
        "no sample anchor in this bitstream or driver") == 0);
    REQUIRE(strcmp(sample_clock_reason_name(SAMPLE_CLOCK_NO_ANCHOR), "no anchor") == 0);
    REQUIRE(strcmp(sample_clock_reason_name(SAMPLE_CLOCK_NO_PPS_TIME), "no PPS timestamp") == 0);
    REQUIRE(strcmp(sample_clock_reason_name(SAMPLE_CLOCK_CLOCK_STEP), "PPS edges and system clock disagree") == 0);
    REQUIRE(strcmp(sample_clock_reason_name(SAMPLE_CLOCK_TIME_RANGE), "system clock is not a date the leap table covers") == 0);

    // back to a bitstream that has it: the same scenario stamps again
    hw_support = true;
    sample_clock_setup(RX_DECIM, WPF, MAX_LAG);
    hw_clear();
    hw_push(true, &st);
    REQUIRE(sample_clock_block_tick(NRX_SAMPS) == expect_tick(st.read_words / WPF - NRX_SAMPS));
    REQUIRE(sample_clock_state() == SAMPLE_CLOCK_OK);

    printf("sample_clock: OK\n");
    return 0;
}
