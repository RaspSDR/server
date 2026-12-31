/*
--------------------------------------------------------------------------------
This library is free software; you can redistribute it and/or
modify it under the terms of the GNU Library General Public
License as published by the Free Software Foundation; either
version 2 of the License, or (at your option) any later version.
This library is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
Library General Public License for more details.
You should have received a copy of the GNU Library General Public
License along with this library; if not, write to the
Free Software Foundation, Inc., 51 Franklin St, Fifth Floor,
Boston, MA  02110-1301, USA.
--------------------------------------------------------------------------------
*/

// Copyright (c) 2014-2016 John Seamons, ZL4VO/KF6VO

#pragma once

#include "types.h"
#include "config.h"
#include "kiwi.h"
#include "web.h"

extern double adc_clock_hz;

#define ADC_CLOCK_HF  (122.88 * MHz)

enum airband_adc_clock_e {
    AIRBAND_ADC_CLOCK_98_304 = 0,
    AIRBAND_ADC_CLOCK_110_592,
    AIRBAND_ADC_CLOCK_COUNT
};

enum airband_audio_rate_mask_e {
    AIRBAND_RATE_12K = 1 << 0,
    AIRBAND_RATE_24K = 1 << 1,
    AIRBAND_RATE_36K = 1 << 2
};

typedef struct {
    const char* name;
    u4_t adc_hz;
    u4_t pll_hz;
    u1_t multisynth_div;
    u1_t audio_rate_mask;
    u4_t coverage_lo_hz;
    u4_t coverage_hi_hz;
} airband_clock_profile_t;

// The audio rates the receiver can be asked for; kiwi.snd_rate indexes this.
// The FPGA decimates the ADC clock by an integer multiple of 256, so only the
// entries audio_rate_exact() accepts can be delivered without scaling the
// audio. init/audio_rate.cpp.
#define SND_RATE_COUNT 4
extern const u4_t audio_rate_hz[SND_RATE_COUNT];

// the FPGA decimation for a rate, or 0 if adc_hz cannot produce it exactly
u4_t audio_rate_decim(u4_t adc_hz, int rate_index);
bool audio_rate_exact(u4_t adc_hz, int rate_index);
// the largest index at or below rate_index that adc_hz produces exactly, or -1
int audio_rate_exact_index(u4_t adc_hz, int rate_index);

// ADC clk generated from FPGA via Si5351
#define ADC_CLOCK_NOM       adc_clock_hz // 66.6666 MHz 15.0 ns
#define ADC_CLOCK_TYP       adc_clock_hz // typical 20 degC value
#define ADC_CLOCK_PPM_TYP   100          // max auto adjustment we allow
#define ADC_CLOCK_PPM_LIMIT 100          // max manual adjustment we allow

// works with float or int args
// if using an int for clk_hz make it u64_t or constant ULL to prevent overflow
#define PPM_TO_HZ(clk_hz, ppm) ((clk_hz) * (ppm) / 1000000)

enum adc_clk2_corr_e {
    ADC_CLK_CORR_DISABLED = 0,
    ADC_CLK_CORR_CONTINUOUS = 1,
    ADC_CLK_CORR_EVEN_2_MIN = 2,
    ADC_CLK_CORR_5_MIN = 3,
    ADC_CLK_CORR_15_MIN = 4,
    ADC_CLK_CORR_30_MIN = 5
};

typedef struct {
    int do_corrections;
    bool is_corr;
    bool ext_ADC_clk;
    int adc_clk_corrections; // manual and GPS corrections
    int last_adc_clk_corrections;
    int adc_gps_clk_corrections; // GPS-derived corrections
    int temp_correct_offset;

    // The second the IQ stamps are measured from, counted within the GPS week,
    // and the tick of the PPS edge that second belongs to. Both name that edge:
    // the second comes from the kernel's timestamp of it, not from the instant a
    // solution was reported over the serial port (see gps/gps.cpp's pps_task()).
    double adc_clock_base, gps_secs;

    // How far the second a GPS solution names is behind the second the
    // receiver's own grid named at the instant that solution arrived, in seconds
    // (negative, because late is the only direction a link can push it). The
    // stamps do not use the solution's second, but it is the only witness here
    // that the clock the PPS timestamps come from is at the right absolute
    // second, so the difference is reported. Measured when the solution arrives
    // so that the age of the solution is not charged to the serial link (see
    // gps/gps_time.h); invalid when there is no timed solution, no PPS edge
    // naming the grid's second, or the last solution is too old to describe the
    // link.
    double gps_time_diff;
    bool gps_time_diff_valid;
    uint32_t gpsdo_ext_clk; // ext clock output
    uint32_t clock_ref;     // reference clock freq
    int manual_adj;
    // The sample clock tick at the PPS edge that gps_secs names, in the same
    // base the receiver data pump stamps its IQ blocks in. Set with gps_secs by
    // clock_correction() so the two always name the same edge. Zero when the
    // sample clock could not say which edge that interval belongs to, which is
    // what marks every block measured against it as unstamped.
    u64_t ticks;

    // What the FPGA's PPS counter measured across the interval the last GPS
    // solution was taken over, i.e. one raw sample of the ADC clock rate.
    u64_t pps_ticks;
    int airband_profile_requested;
    int airband_profile_effective;
    bool airband_profile_forced;
} clk_t;

extern clk_t clk;

const airband_clock_profile_t* airband_clock_profile(int profile);
bool airband_clock_supports_rate(int profile, int snd_rate_index);
int airband_clock_effective_profile(int requested_profile, int snd_rate_index);
bool airband_clock_migrate_offset(double current_offset_kHz, u4_t target_adc_hz,
    double* migrated_offset_kHz);
u4_t adc_clock_nominal_hz();
double adc_clock_system();
void clock_manual_adj(int manual_adj);
void clock_init();
void clock_conn_init(conn_t* conn);
// t_rx is the GPS second of the PPS edge the interval `pps_clocks` was measured
// across, and `edge_tick` the RX sample clock at that same edge (0 when the
// sample clock cannot name it, which leaves the IQ stream unstamped).
void clock_correction(double t_rx, u64_t pps_clocks, u64_t edge_tick);
void tod_correction(u4_t week, int sat);
