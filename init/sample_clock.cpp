#include "sample_clock.h"
#include "coroutines.h"
#include "peri.h"

#include <string.h>

void sample_clock_init(sample_clock_t* sc, u4_t rx_decim, u4_t words_per_frame, u4_t max_lag_words) {
    memset(sc, 0, sizeof(*sc));
    sc->rx_decim = rx_decim;
    sc->words_per_frame = words_per_frame;
    sc->max_lag_words = max_lag_words;
    sc->reason = SAMPLE_CLOCK_NO_ANCHOR;
    sc->pps_reason = SAMPLE_CLOCK_NO_ANCHOR;
}

// The anchor words are latched as one snapshot, so the only thing that can be
// wrong with them on their own is that they do not describe a completed frame of
// the grid this model counts: no frame at all since the chain reset, or a delta
// or phase wider than one frame period, which the FPGA cannot produce.
//
// The other conditions that stop the timestamps (lost words, a reader that fell
// behind the ring) are about the stream rather than the anchor, and are dealt
// with in sample_clock_update().
bool sample_clock_anchor_valid(const sample_clock_t* sc, const sample_stamp_t* st, sample_clock_reason_t* reason) {
    // The FPGA starts the anchor words and the sequence number at zero and
    // advances the sequence at each PPS edge, so an all-zero anchor with no
    // sequence number says no edge has been seen at all (no PPS input, or a
    // bitstream whose anchor is idle). That is a different thing to report from
    // a PPS edge that landed before the first frame had completed.
    //
    // The sequence number is 16 bits and does come back to zero after about 18 h
    // of PPS edges, so it is only decisive together with lat_frames.
    if (st->seq == 0 && st->lat_frames == 0) {
        *reason = SAMPLE_CLOCK_NO_ANCHOR;
        return false;
    }

    if (st->lat_frames == 0) {
        *reason = SAMPLE_CLOCK_NO_FRAME;
        return false;
    }

    // delta is measured inside one frame period and phase inside one frame of
    // words, so anything larger is not a value the FPGA can produce.
    if (st->delta == 0 || st->delta > sc->rx_decim || st->phase > sc->words_per_frame) {
        *reason = SAMPLE_CLOCK_RANGE;
        return false;
    }

    return true;
}

// Take this snapshot as the reference the frames are counted from. The absolute
// value of the sample clock does not matter, only that the anchor and the blocks
// stamped against it use the same one. The FPGA reports the tick in 32 bits, so
// pick the wrap that is consistent with the frame counter: the chain cannot have
// run for fewer clocks than the frames it has completed, and 0 is the smallest
// extension that satisfies that.
static void sample_clock_anchor(sample_clock_t* sc, const sample_stamp_t* st) {
    u64_t tick = st->lat_tick;
    u64_t min_tick = (u64_t)st->lat_frames * sc->rx_decim;

    while (tick < min_tick)
        tick += 0x0000000100000000ULL;

    sc->anchored = true;
    sc->tick_ext = tick;
    sc->seq = st->seq;
    sc->lat_frames = st->lat_frames;
    sc->lat_tick = st->lat_tick;
    sc->delta = st->delta;
    sc->live_words = st->live_words;

    // A re-based model has not seen the edge before this one, so the count that
    // tells a PPS interval from a stale one starts again here.
    sc->pps_seq_valid = false;
    sc->pps_reason = SAMPLE_CLOCK_NO_ANCHOR;
}

static sample_clock_reason_t sample_clock_give_up(sample_clock_t* sc, sample_clock_reason_t reason) {
    sc->anchored = false;
    sc->reason = reason;
    sc->pps_seq_valid = false;
    sc->pps_reason = reason;
    return reason;
}

sample_clock_reason_t sample_clock_update(sample_clock_t* sc, const sample_stamp_t* st) {
    // The DMA word the samples the reader holds came from is only identifiable
    // by counting from the start of the stream. Both of these break that count
    // for good, so the model is dropped until the FPGA counters restart.
    if (st->lost != 0)
        return sample_clock_give_up(sc, SAMPLE_CLOCK_LOST);

    if (st->lag_words > sc->max_lag_words)
        return sample_clock_give_up(sc, SAMPLE_CLOCK_LAG);

    // A snapshot that mixed two anchors says nothing; keep using the last one
    // that did not.
    if (st->unstable) {
        sc->reason = SAMPLE_CLOCK_UNSTABLE;
        return sc->reason;
    }

    // An RX chain reset restarts the frame and word counters (and, with them,
    // the driver's count of what it has read) while the anchor sequence keeps
    // running. Anything that looks like it went backwards is such a restart, so
    // the model starts again from the new counters instead of carrying the old
    // grid across them.
    bool restarted = sc->anchored &&
        (st->lat_frames < sc->lat_frames || (u4_t)(st->live_words - sc->live_words) >= 0x80000000);

    if (restarted)
        sc->anchored = false;

    sample_clock_reason_t invalid;
    if (!sample_clock_anchor_valid(sc, st, &invalid))
        return sample_clock_give_up(sc, invalid);

    if (!sc->anchored) {
        sample_clock_anchor(sc, st);
        sc->anchors++;

        if (restarted)
            sc->resyncs++;

        sc->reason = restarted ? SAMPLE_CLOCK_RESET : SAMPLE_CLOCK_OK;
        return sc->reason;
    }

    if (st->seq == sc->seq) {
        // no new PPS edge since the last read; the checks above are what this
        // poll contributes
        sc->reason = SAMPLE_CLOCK_OK;
        return SAMPLE_CLOCK_OK;
    }

    // Both differences are modulo the counters' 32 bits. The tick counter wraps
    // every 35 s, so the difference is the true elapsed count as long as no
    // anchor was skipped for longer than that; the grid check below is what
    // notices a wrap that was missed.
    u64_t dframes = (u64_t)((u4_t)(st->lat_frames - sc->lat_frames));
    u64_t dtick = (u64_t)((u4_t)(st->lat_tick - sc->lat_tick));
    u64_t expect = dframes * (u64_t)sc->rx_decim;
    u64_t off = (dtick > expect) ? (dtick - expect) : (expect - dtick);

    // Frames complete exactly rx_decim clocks apart, so the ticks between two
    // anchors can only differ from frames * rx_decim by the position of the two
    // PPS edges inside their frames.
    if (off > sc->rx_decim) {
        sample_clock_anchor(sc, st);
        sc->resyncs++;
        sc->reason = SAMPLE_CLOCK_GRID;
        return SAMPLE_CLOCK_GRID;
    }

    sc->tick_ext += dtick;
    sc->seq = st->seq;
    sc->lat_frames = st->lat_frames;
    sc->lat_tick = st->lat_tick;
    sc->delta = st->delta;
    sc->live_words = st->live_words;
    sc->anchors++;
    sc->reason = SAMPLE_CLOCK_OK;

    return SAMPLE_CLOCK_OK;
}

u64_t sample_clock_tick(const sample_clock_t* sc, u64_t frame) {
    if (!sc->anchored)
        return 0;

    // frame 0 is the one the first frame strobe after an RX chain reset marked,
    // i.e. index lat_frames - 1 for the accepted anchor
    s64_t d = (s64_t)frame - (s64_t)(sc->lat_frames - 1);
    s64_t tick = (s64_t)sc->tick_ext - (s64_t)sc->delta + d * (s64_t)sc->rx_decim;

    if (tick <= 0)
        return 0;

    return (u64_t)tick;
}

bool sample_clock_frame(const sample_clock_t* sc, u64_t read_words, u64_t* frame) {
    if (sc->words_per_frame == 0 || (read_words % sc->words_per_frame) != 0)
        return false;

    *frame = read_words / sc->words_per_frame;
    return true;
}

bool sample_clock_extend_tick(const sample_clock_t* sc, u4_t lat_tick, u4_t lat_frames, u64_t* tick_ext) {
    if (!sc->anchored)
        return false;

    // The frame counter is 32 bits too, so the distance to it is taken modulo
    // its width: the model has not been running long enough for the difference
    // to be ambiguous.
    u4_t d32 = lat_frames - sc->lat_frames;
    s64_t dframes = (s64_t)d32;
    if (dframes >= (s64_t)0x80000000ULL)
        dframes -= (s64_t)0x100000000ULL;

    s64_t pred = (s64_t)sc->tick_ext + dframes * (s64_t)sc->rx_decim;

    // Which wrap of the reported tick is nearest that prediction. pred is a
    // positive tick count, so the dividend stays positive for every difference
    // the model can be asked about.
    s64_t diff = pred - (s64_t)lat_tick;
    if (diff <= -(s64_t)0x80000000LL)
        return false;

    s64_t k = (diff + (s64_t)0x7fffffffLL) / (s64_t)0x100000000LL;
    s64_t ext = (s64_t)lat_tick + k * (s64_t)0x100000000LL;

    // Both anchors measure delta from the frame strobe to the edge, so their
    // ticks can sit at most one frame period apart from each other's prediction.
    s64_t off = ext - pred;
    if (off < 0)
        off = -off;

    if (ext <= 0 || (u64_t)off > (u64_t)sc->rx_decim)
        return false;

    *tick_ext = (u64_t)ext;
    return true;
}

sample_clock_reason_t sample_pps_anchor(bool have_before, const sample_stamp_t* before,
    bool have_after, const sample_stamp_t* after, sample_stamp_t* edge) {
    if (!have_before || !have_after)
        return SAMPLE_CLOCK_NO_ANCHOR;

    // The PPS interval was read between the two anchors. If they are not the
    // same edge, an edge landed inside the read and the interval cannot be said
    // to belong to either of them.
    if (before->unstable || after->unstable || before->seq != after->seq)
        return SAMPLE_CLOCK_UNSTABLE;

    *edge = *after;
    return SAMPLE_CLOCK_OK;
}

sample_clock_reason_t sample_clock_pps_edge(sample_clock_t* sc, const sample_stamp_t* edge, u64_t* tick_ext) {
    *tick_ext = 0;

    sample_clock_reason_t invalid;
    if (!sample_clock_anchor_valid(sc, edge, &invalid)) {
        sc->pps_reason = invalid;
        sc->pps_skips++;
        sc->pps_seq = edge->seq;         // count from here again next second
        sc->pps_seq_valid = true;
        return invalid;
    }

    // With no model there is nothing to place the edge on yet; leave the count
    // unset so the first pairing after the model anchors is not compared against
    // an edge from before it.
    if (!sc->anchored) {
        sc->pps_reason = SAMPLE_CLOCK_NO_ANCHOR;
        sc->pps_skips++;
        return SAMPLE_CLOCK_NO_ANCHOR;
    }

    // Every edge from here on re-syncs the count, so losing one second costs one
    // second. The sequence number is 16 bits in the FPGA and the difference is
    // taken in the same width, so its wrap is not a gap.
    if (sc->pps_seq_valid && (u2_t)(edge->seq - sc->pps_seq) != 1) {
        sc->pps_reason = SAMPLE_CLOCK_PPS_SKIP;
        sc->pps_skips++;
        sc->pps_seq = edge->seq;
        sc->pps_seq_valid = true;
        return SAMPLE_CLOCK_PPS_SKIP;
    }

    if (!sample_clock_extend_tick(sc, edge->lat_tick, edge->lat_frames, tick_ext)) {
        sc->pps_reason = SAMPLE_CLOCK_GRID;
        sc->pps_skips++;
        sc->pps_seq = edge->seq;
        sc->pps_seq_valid = true;
        return SAMPLE_CLOCK_GRID;
    }

    sc->pps_seq = edge->seq;
    sc->pps_seq_valid = true;
    sc->pps_pairs++;
    sc->pps_reason = SAMPLE_CLOCK_OK;
    return SAMPLE_CLOCK_OK;
}

const char* sample_clock_reason_name(sample_clock_reason_t reason) {
    switch (reason) {
        case SAMPLE_CLOCK_OK:        return "locked";
        case SAMPLE_CLOCK_NO_ANCHOR: return "no anchor";
        case SAMPLE_CLOCK_UNSTABLE:  return "anchor read collided";
        case SAMPLE_CLOCK_NO_FRAME:  return "no frame at the PPS edge";
        case SAMPLE_CLOCK_LOST:      return "RX words lost";
        case SAMPLE_CLOCK_LAG:       return "reader fell behind the DMA ring";
        case SAMPLE_CLOCK_RANGE:     return "anchor out of range";
        case SAMPLE_CLOCK_GRID:      return "tick and frame counters disagree";
        case SAMPLE_CLOCK_RESET:     return "RX chain reset";
        case SAMPLE_CLOCK_PPS_SKIP:  return "PPS edge not paired";
        case SAMPLE_CLOCK_NO_SUPPORT: return "no sample anchor in this bitstream or driver";
        case SAMPLE_CLOCK_NO_PPS_TIME: return "no PPS timestamp";
        case SAMPLE_CLOCK_CLOCK_STEP: return "PPS edges and system clock disagree";
        case SAMPLE_CLOCK_TIME_RANGE: return "system clock is not a date the leap table covers";
    }
    return "unknown";
}

/*-----------------------------------------------------------------------------*/
// The instance the receiver runs against, and the two ways it is read. Neither
// holds the lock across more than the model update, so the data pump never waits
// behind another task's device access.

static sample_clock_t sc;
static lock_t sc_lock;

void sample_clock_setup(u4_t rx_decim, u4_t words_per_frame, u4_t max_lag_words) {
    lock_init(&sc_lock);
    sample_clock_init(&sc, rx_decim, words_per_frame, max_lag_words);
}

sample_clock_reason_t sample_clock_state() {
    return sc.reason;
}

void sample_clock_pps_time(sample_clock_reason_t reason) {
    if (reason != SAMPLE_CLOCK_OK)
        sc.pps_reason = reason;
}

sample_clock_reason_t sample_clock_pps_state() {
    return sc.pps_reason;
}

// The anchor is in the HF bitstream only, so a VHF receiver (and a driver that
// predates RX_GET_STAMP) has nothing to read. Record that as the reason, so the
// log says what is missing rather than waiting for a GPS antenna that would not
// help, and leave the FPGA counters alone.
static bool sample_clock_no_support() {
    if (fpga_sample_stamp_available())
        return false;

    lock_enter(&sc_lock);
    sample_clock_give_up(&sc, SAMPLE_CLOCK_NO_SUPPORT);
    lock_leave(&sc_lock);

    return true;
}

u64_t sample_clock_block_tick(u4_t nrx_samps) {
    sample_stamp_t st;

    if (sample_clock_no_support() || !fpga_sample_stamp(&st))
        return 0;

    lock_enter(&sc_lock);

    sample_clock_update(&sc, &st);

    // The DMA writes every word it accepts into its ring in order, so the
    // driver's count of what it has handed out says which frames this block is;
    // the anchor says where those frames are in the ADC clock. Asking right
    // after the read is what makes the two refer to the same bytes.
    u64_t tick = 0, frames;
    if (sc.anchored && sample_clock_frame(&sc, st.read_words, &frames) && frames >= nrx_samps)
        tick = sample_clock_tick(&sc, frames - nrx_samps);

    lock_leave(&sc_lock);
    return tick;
}

bool sample_clock_pps_read(u64_t* interval, u64_t* edge_tick) {
    bool no_support = sample_clock_no_support();
    sample_stamp_t before, after, edge;

    *interval = 0;
    *edge_tick = 0;

    // The anchor before and after the counter read: the FPGA latches an anchor at
    // every PPS edge, so a pair that names the same edge brackets the interval
    // that edge produced.
    bool have_before = fpga_sample_stamp(&before);
    u64_t clocks = fpga_read_pps();
    bool have_after = fpga_sample_stamp(&after);

    if (clocks == 0)
        return false;

    *interval = clocks;

    // The PPS counter exists in both bitstream builds, so the interval is still
    // measured and still corrects the ADC clock; only the tick of the edge it
    // belongs to is missing, which is what leaves the IQ stream unstamped.
    sample_clock_reason_t reason =
        no_support ? SAMPLE_CLOCK_NO_SUPPORT
                   : sample_pps_anchor(have_before, &before, have_after, &after, &edge);

    if (reason == SAMPLE_CLOCK_OK) {
        lock_enter(&sc_lock);
        reason = sample_clock_pps_edge(&sc, &edge, edge_tick);
        lock_leave(&sc_lock);
    } else {
        lock_enter(&sc_lock);
        sc.pps_reason = reason;
        sc.pps_skips++;
        lock_leave(&sc_lock);
    }

    return true;
}
