#pragma once

#include "types.h"

// The RX sample clock anchor the FPGA latches at each PPS edge, as reported by
// the kernel driver (struct rx_stamp_op in zynq/ioctl.h).
//
// The RX chain decimates by a fixed integer, so a frame of words_per_frame
// words starts exactly rx_decim ADC clocks after the previous one. One anchor
// therefore places every frame of the stream in the sample clock domain:
//
//   tick(frame) = lat_tick - delta + (frame - (lat_frames - 1)) * rx_decim
//
// sample_clock_t keeps that relation across the 32-bit tick counter and tells
// the caller when it no longer holds.
//
// tick(frame) names the CIC strobe that completed the frame, not the instant the
// first word of the frame was sampled. The two differ by a fixed amount (the CIC
// latency and the position of the strobe within the frame), which is the same
// for every receiver and so cancels in any comparison between them.
typedef struct {
    bool unstable;     // the driver's read straddled a PPS edge: fields may mix
    u4_t seq;          // anchor sequence number, one per PPS edge
    u4_t lat_tick;     // free-running ADC clock counter at the PPS edge
    u4_t lat_frames;   // frames the CIC completed since the RX chain reset
    u4_t lat_words;    // words the DMA FIFO accepted since that reset
    u4_t delta;        // clocks from the lat_frames strobe to the edge
    u4_t phase;        // words of that frame the FIFO had already accepted
    u4_t lost;         // RX words the DMA FIFO refused since that reset
    u4_t live_words;   // RX words accepted so far
    u4_t write_words;  // RX words the DMA has written into its ring
    u4_t lag_words;    // live_words - read_words: samples still in the ring
    u64_t read_words;  // RX words the driver has copied out since RX_START
} sample_stamp_t;

// Why the sample clock is not currently placing samples on the GPS grid. Kept
// distinct from a plain bool so the admin page and the log can say what is
// wrong rather than only that something is.
typedef enum {
    SAMPLE_CLOCK_OK = 0,
    SAMPLE_CLOCK_NO_ANCHOR,   // no anchor reported yet (no PPS, or older driver)
    SAMPLE_CLOCK_UNSTABLE,    // the FPGA words could not be read coherently
    SAMPLE_CLOCK_NO_FRAME,    // no frame had completed at the anchor edge
    SAMPLE_CLOCK_LOST,        // the DMA FIFO refused RX words
    SAMPLE_CLOCK_LAG,         // the reader left the ring: samples overwritten
    SAMPLE_CLOCK_RANGE,       // fields outside the range the FPGA can produce
    SAMPLE_CLOCK_GRID,        // ticks and frames do not agree with rx_decim
    SAMPLE_CLOCK_RESET,       // the FPGA counters restarted (RX chain reset)
    SAMPLE_CLOCK_PPS_SKIP,    // a PPS edge came and went without being paired
    // The loaded bitstream has no anchor to read: it is in the HF build only, so
    // a VHF receiver never stamps. An older kernel driver says the same thing.
    SAMPLE_CLOCK_NO_SUPPORT,
    // The edge is paired with a tick but cannot be named: the kernel has not
    // timestamped one, its timestamp sits too far off a second boundary for the
    // nearest one to be that edge's, or consecutive edges do not advance the
    // second by one (an edge the PPS subsystem lost, or a stepped clock). A tick
    // grid that is not attached to a second is not a timestamp grid.
    SAMPLE_CLOCK_NO_PPS_TIME,
    SAMPLE_CLOCK_CLOCK_STEP,
    // The second is known but the GPS week it belongs to cannot be named, which
    // means the clock is not reading a date the leap-second table covers.
    SAMPLE_CLOCK_TIME_RANGE,
} sample_clock_reason_t;

typedef struct {
    // configuration
    u4_t rx_decim;        // ADC clocks per RX frame
    u4_t words_per_frame; // RX words per frame (2 * rx_chans)
    u4_t max_lag_words;   // ring plus the words in flight in front of it

    bool anchored;
    sample_clock_reason_t reason;

    // the accepted anchor: tick_ext is the 32-bit lat_tick extended past its
    // wrap, so it names one instant of the sample clock in a base of the
    // model's own choosing
    u64_t tick_ext;
    u4_t seq;
    u4_t lat_frames;
    u4_t lat_tick;
    u4_t delta;
    u4_t live_words;

    // the anchor sequence number accepted as the edge of the previous
    // PPS-interval read, and whether one has been accepted since the model
    // last had to be re-based (see sample_clock_pps_edge())
    u4_t pps_seq;
    bool pps_seq_valid;
    sample_clock_reason_t pps_reason;

    // diagnostics
    u4_t anchors;    // anchors accepted
    u4_t resyncs;    // anchors accepted after discarding the model
    u4_t pps_pairs;  // PPS intervals tied to an anchor
    u4_t pps_skips;  // PPS intervals that could not be
} sample_clock_t;

void sample_clock_init(sample_clock_t* sc, u4_t rx_decim, u4_t words_per_frame, u4_t max_lag_words);

// Whether an anchor is one this model could use at all: the FPGA counters are
// consistent with each other and with the decimation ratio. Returns FALSE and
// the reason it is not, which is how the caller distinguishes "no anchor" from
// "an anchor that cannot be believed".
bool sample_clock_anchor_valid(const sample_clock_t* sc, const sample_stamp_t* st, sample_clock_reason_t* reason);

// Fold the latest driver snapshot into the model. Returns the reason the sample
// clock is or is not usable afterwards.
sample_clock_reason_t sample_clock_update(sample_clock_t* sc, const sample_stamp_t* st);

// The extended sample clock tick at the start of `frame`, or 0 when no stamp
// can be derived (the convention the receiver data path already uses for
// "unstamped").
u64_t sample_clock_tick(const sample_clock_t* sc, u64_t frame);

// The frame index an absolute RX word count corresponds to, or FALSE when the
// count does not land on a frame boundary.
bool sample_clock_frame(const sample_clock_t* sc, u64_t read_words, u64_t* frame);

// Place another anchor's 32-bit tick in the model's unwrapped base, using the
// frame counter to pick which wrap it is in. The two counters are latched
// together, so they can only disagree with the grid by the position of the edge
// inside its frame period; a pair that disagrees by more than that is not on the
// grid the model was built from. FALSE leaves *tick_ext alone.
bool sample_clock_extend_tick(const sample_clock_t* sc, u4_t lat_tick, u4_t lat_frames, u64_t* tick_ext);

// Combine the anchors read immediately before and after a PPS-interval read into
// the anchor that edge produced. The interval and the anchor are only the same
// second of the sample clock if no other PPS edge landed between the reads.
sample_clock_reason_t sample_pps_anchor(bool have_before, const sample_stamp_t* before,
    bool have_after, const sample_stamp_t* after, sample_stamp_t* edge);

// The extended tick of the PPS edge an interval was measured across, and
// SAMPLE_CLOCK_OK when the model can name it. Each call has to see the anchor
// sequence advance by exactly one, so an edge that was missed or read twice
// shows up as a gap instead of quietly relabelling a later edge.
sample_clock_reason_t sample_clock_pps_edge(sample_clock_t* sc, const sample_stamp_t* edge, u64_t* tick_ext);

const char* sample_clock_reason_name(sample_clock_reason_t reason);

// ---- the receiver-wide instance these calls run against ----
//
// One model for the whole receiver: the DMA stream is shared by all channels, so
// every channel's block sits on the same grid. data_pump polls it while reading
// the stream, gps.cpp pairs it with the PPS interval; both are tasks, so the
// module owns the locking.

void sample_clock_setup(u4_t rx_decim, u4_t words_per_frame, u4_t max_lag_words);

// The tick at the start of the block the data pump has just read: call after
// fpga_read_rx() has copied nrx_samps samples per channel out of the DMA ring.
// 0 when the block cannot be stamped.
u64_t sample_clock_block_tick(u4_t nrx_samps);

// Read the ADC clocks the FPGA's PPS counter measured across the last PPS
// interval, and the sample clock tick of that edge. FALSE when the counter
// reported nothing this second (then *interval and *edge_tick are 0); TRUE with
// *edge_tick 0 when the interval is real but the sample clock cannot say which
// edge it belongs to.
bool sample_clock_pps_read(u64_t* interval, u64_t* edge_tick);

// The reason of the current state, and of the last PPS pairing attempt.
sample_clock_reason_t sample_clock_state();
sample_clock_reason_t sample_clock_pps_state();

// Fold the outcome of naming the second of the last PPS edge into the reported
// pairing state. An edge whose tick paired but whose second could not be named
// is no more usable than one that did not pair, so anything other than
// SAMPLE_CLOCK_OK replaces the reason the pairing itself reported; OK leaves it
// alone, since the pairing may have failed for its own reason.
void sample_clock_pps_time(sample_clock_reason_t reason);
