#include "types.h"
#include "config.h"
#include "clk.h"
#include "peri.h"

#include <atomic>
#include <cmath>
#include <cstring>
#include <time.h>
#include <unistd.h>

namespace {

const int kFakeRxChannels = 4;
const int kFakeWaterfallChannels = 4;
const double kTwoPi = 6.28318530717958647692;

// How far past the second the fake kernel timestamps its PPS assert. A receiver
// whose clock is held to its own 1PPS sits a few microseconds off a boundary, and
// the server refuses an edge more than 100 ms from one (pps_edge_second(),
// gps/gps_time.h), so the value has to be small to be believed and nonzero to
// describe a held clock rather than a perfect one.
const long kFakePpsResidualNs = 2500;

std::atomic<u64_t> rx_sample_index(0);
std::atomic<u64_t> wf_sample_index[MAX_WF_CHANS];
std::atomic<int> wf_owner[MAX_WF_CHANS];

// The fake sample clock anchor (the interface init/sample_clock.cpp reads).
//
// The grid is exact here by construction: main.cpp refuses an audio rate that
// does not divide the ADC clock exactly, so rx_decim * snd_rate == the ADC clock
// and one PPS interval is exactly snd_rate frames. tick(frame) is then
// frame * rx_decim with no rounding at all, which is what lets the stamping path
// be checked without a receiver.
//
// The edge counter advances once per poll of the PPS edge, not on a wall clock.
// fpga_read_rx() paces itself with usleep(), so under load the fake produces
// frames more slowly than real time; an edge counter tied to the frame counter
// would then be read twice by the 1 s PPS task, and the server would report
// "PPS edge not paired" -- which on a receiver means a lost edge, a different
// fault from "the harness is busy". Naming the seconds from the poll keeps that
// state honest, at the cost that a starved generator can report an edge for a
// frame it has not reached yet. The tick grid stays exact either way.
//
// This is a fake anchor. It exercises the protocol and the stamp plumbing -- the
// IQ header, the offer rule, the client's axis checks -- and says nothing about
// PPS timing, ADC clock correction or an antenna: that is
// tests/receiver_device_check.js.
std::atomic<u64_t> fake_pps_seq(0);
std::atomic<u64_t> fake_pps_poll_us(0);
time_t fake_utc_base = 0;        // the second fake edge 0 would have been at
std::atomic<u64_t> fake_rx_start_us(0);   // when the fake RX started handing out frames

u64_t fake_now_us()
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64_t) ts.tv_sec * 1000000ULL + (u64_t)(ts.tv_nsec / 1000);
}

// ADC clocks in one PPS interval, or 0 until the audio rate has been chosen
u64_t fake_adc_clock()
{
    return (rx_decim > 0 && snd_rate > 0)? (u64_t) rx_decim * (u64_t) snd_rate : 0;
}

// Frames per PPS interval: fpga_read_rx() hands out one frame per audio sample
u64_t fake_frames_per_edge()
{
    return (u64_t) snd_rate;
}

}

void peri_init()
{
    printf("native harness: fake Zynq hardware enabled\n");
}

void peri_free()
{
}

void rf_enable_airband(bool enabled)
{
    (void) enabled;
}

void rf_attn_set(float attn_dB)
{
    (void) attn_dB;
}

void sd_enable(bool write)
{
    (void) write;
}

void clock_correction(float freq_error)
{
    (void) freq_error;
}

void clock_reset_correction()
{
}

u64_t fpga_dna()
{
    return 0x8880000000000001ULL;
}

void fpga_start_rx()
{
    rx_sample_index.store(0);
    fake_rx_start_us.store(fake_now_us());

    // One origin for the frame grid and for the seconds the edges name, taken
    // together: the anchor says edge k sits k * adc_clock ticks from the start of
    // the chain, so edge k is also k seconds after the instant the chain started.
    // Taking the UTC base somewhere else -- at process start, or at the first PPS
    // poll, which is what this used to do -- puts a constant offset of that much
    // between a block's stamp and the second its samples were taken in, and
    // tests/receiver_device_check.js measures exactly that offset.
    fake_utc_base = time(NULL);
}

void fpga_rxfreq(int rx_chan, uint64_t freq)
{
    (void) rx_chan;
    (void) freq;
}

void fpga_read_rx(void* buf, uint32_t size)
{
    s4_t* samples = static_cast<s4_t*>(buf);
    const int frame_size = 2 * rx_chans;
    const int frames = size / (sizeof(s4_t) * frame_size);
    const u64_t start = rx_sample_index.fetch_add(frames);
    const u64_t produced = start + (u64_t) frames;
    const double amplitude = 0.18 * 2147483647.0;

    for (int frame = 0; frame < frames; frame++) {
        for (int ch = 0; ch < rx_chans; ch++) {
            const double tone_hz = 700.0 + ch * 230.0;
            const double phase = kTwoPi * tone_hz * (start + frame) / snd_rate;
            samples[frame * frame_size + ch * 2] = static_cast<s4_t>(amplitude * std::cos(phase));
            samples[frame * frame_size + ch * 2 + 1] = static_cast<s4_t>(amplitude * std::sin(phase));
        }
    }

    // Pace against a deadline, not by a fixed sleep. Sleeping
    // frames/snd_rate_seconds per call adds the time spent generating and the time
    // spent in the DSP tasks on top, so the fake falls behind its own sample clock;
    // the anchor is defined in that clock's frames (fpga_sample_stamp() below), so
    // behind enough and the GPS second stamped onto a block stops being the second
    // the block was taken in. tests/receiver_device_check.js measures exactly that
    // and failed on the harness at ~1.4% (0.53 s over 40 s of uptime).
    const u64_t started = fake_rx_start_us.load();
    if (started != 0 && snd_rate > 0) {
        const u64_t due_us = started + (produced * 1000000ULL) / (u64_t) snd_rate;
        const u64_t now = fake_now_us();
        const useconds_t delay = (now < due_us)? (useconds_t)(due_us - now) : 1;
        usleep(delay);
    }
}

void fpga_start_pps()
{
}

// The harness reports an anchor, so the IQ path can be exercised with stamps in
// it. Both halves of the offer rule refuse a stream they cannot place on the
// sample clock (iq_stamp_tdoa_channels(), web/extensions/TDoA/tdoa_stamps.js), so
// with no anchor at all neither of them can be reached from a browser test at all.
// The HF bitstream is what makes this reachable on hardware; the fake here is the
// HF shape.
bool fpga_sample_stamp_available()
{
    return true;
}

bool fpga_sample_stamp(sample_stamp_t* stamp)
{
    if (rx_decim <= 0 || snd_rate <= 0 || rx_chans <= 0)
        return false;

    const u64_t frames = rx_sample_index.load();
    const u64_t seq = fake_pps_seq.load();
    const u64_t words = frames * (u64_t)(2 * rx_chans);

    memset(stamp, 0, sizeof(*stamp));

    // There is no DMA ring in the fake: the words the reader holds are the words
    // that were produced, so nothing is in flight and nothing has been refused.
    stamp->live_words = (u4_t) words;
    stamp->write_words = (u4_t) words;
    stamp->read_words = words;

    // Until the first edge the counters run with an all-zero anchor and no
    // sequence number, which is what a bitstream whose anchor is idle reports,
    // and what makes the server answer "no anchor" instead of inventing a second.
    if (seq == 0)
        return true;

    // Edge `seq` sits seq * adc_clock ticks from the start of the chain; the
    // frame strobe that brackets it is one frame period later, so delta is the
    // whole frame period (sample_clock_anchor_valid() accepts <= rx_decim).
    stamp->seq = (u4_t) seq;
    stamp->lat_frames = (u4_t)(seq * fake_frames_per_edge() + 1);
    stamp->lat_tick = (u4_t)(seq * fake_adc_clock());
    stamp->delta = (u4_t) rx_decim;
    return true;
}

u4_t fpga_rx_lag_limit()
{
    return 0;
}

// What /sys/class/pps/pps0/assert would have said for that edge: the fake clock
// is held to it, so the assert timestamp sits a few microseconds past the second
// it names, and consecutive edges name consecutive seconds -- which is what
// pps_edge_advance() checks, and what a stepped or slipping clock fails.
//
// One edge per poll: pps_task() reads the edge twice around its driver read, and
// the pair only names an interval when both reads agree on which edge they are
// bracketing, so the counter advances on the first read of a poll and not on the
// second. Polls are a second apart; the two reads of one poll are milliseconds.
bool fpga_pps_edge(pps_edge_t* edge)
{
    if (fake_adc_clock() == 0)
        return false;

    const u64_t now_us = fake_now_us();
    const u64_t last_us = fake_pps_poll_us.load();

    if (last_us == 0 || now_us - last_us >= 500000) {
        fake_pps_poll_us.store(now_us);
        fake_pps_seq.fetch_add(1);
    }

    const u64_t seq = fake_pps_seq.load();
    if (seq == 0)
        return false;

    edge->sec = (s64_t) fake_utc_base + (s64_t) seq;
    edge->nsec = kFakePpsResidualNs;
    edge->seq = (u4_t) seq;
    edge->valid = true;
    return true;
}

// The ADC clocks the fake counted across the interval its last edge ended. The
// grid is exact, so this is also exactly what clk.adc_clock_base says it is: the
// clock correction it produces is zero, as it is on a receiver already locked.
uint64_t fpga_read_pps()
{
    const u64_t clocks = fake_adc_clock();
    return clocks != 0? clocks : static_cast<uint64_t>(ADC_CLOCK_TYP);
}

int fpga_set_antenna(int mask)
{
    (void) mask;
    return 0;
}

int fpga_set_pga(bool enabled)
{
    (void) enabled;
    return 0;
}

int fpga_set_dither(bool enabled)
{
    (void) enabled;
    return 0;
}

int fpga_set_led(bool enabled)
{
    (void) enabled;
    return 0;
}

uint32_t fpga_signature()
{
    return kFakeRxChannels | (kFakeWaterfallChannels << 8);
}

void fpga_setovmask(uint32_t mask)
{
    (void) mask;
}

void fpga_setadclvl(uint32_t val)
{
    (void) val;
}

int fpga_reset_wf(int wf_chan, bool cont)
{
    (void) cont;
    wf_sample_index[wf_chan].store(0);
    return 0;
}

int fpga_wf_param(int wf_chan, int decimate, uint64_t freq)
{
    (void) wf_chan;
    (void) decimate;
    (void) freq;
    return 0;
}

int fpga_get_wf(int rx_chan)
{
    for (;;) {
        for (int wf_chan = 0; wf_chan < kFakeWaterfallChannels; wf_chan++) {
            int expected = 0;
            if (wf_owner[wf_chan].compare_exchange_strong(expected, rx_chan + 1))
                return wf_chan;
        }
        usleep(1000);
    }
}

void fpga_free_wf(int wf_chan, int rx_chan)
{
    (void) rx_chan;
    wf_owner[wf_chan].store(0);
}

void fpga_read_wf(int wf_chan, void* buf, uint32_t size)
{
    s2_t* samples = static_cast<s2_t*>(buf);
    const int frames = size / (sizeof(s2_t) * 2);
    const u64_t start = wf_sample_index[wf_chan].fetch_add(frames);

    for (int frame = 0; frame < frames; frame++) {
        const double n = static_cast<double>(start + frame);
        double i = 4500.0 * std::cos(kTwoPi * 0.037 * n);
        double q = 4500.0 * std::sin(kTwoPi * 0.037 * n);
        i += 2800.0 * std::cos(kTwoPi * 0.113 * n);
        q += 2800.0 * std::sin(kTwoPi * 0.113 * n);
        i += 1400.0 * std::cos(kTwoPi * 0.241 * n);
        q += 1400.0 * std::sin(kTwoPi * 0.241 * n);
        samples[frame * 2] = static_cast<s2_t>(i);
        samples[frame * 2 + 1] = static_cast<s2_t>(q);
    }
}
