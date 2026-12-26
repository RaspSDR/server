/*
 Regression coverage for the spectral-subtraction denoiser in
 rx/Teensy/NR_spectral.cpp, which runs a 512-point FFT/iFFT pair for each half
 of every 512-sample sound frame.

 The pinned frame energies and samples below were captured when the transform
 moved from the vendored CMSIS cfft to FFTW. Any other kernel has to reproduce
 them: the forward transform is bit identical, and the inverse has to keep the
 1/N normalization the CMSIS code applied, because the reconstructed level is
 what the surrounding gain smoothing is tuned for.

 Run with --dump to print the current energies/samples when the algorithm is
 intentionally changed.
*/

#include "types.h"
#include "kiwi.h"
#include "rx.h"
#include "rx_sound.h"
#include "rx_noise.h"
#include "noise_filter.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define REQUIRE(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        _exit(1); \
    } \
} while (0)

// normally supplied by main.cpp and rx_sound.cpp
int snd_rate;
snd_t snd_inst[MAX_RX_CHANS];

void lprintf(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

void _panic(const char* str, bool core_file, const char* file, int line)
{
    fprintf(stderr, "panic: %s at %s:%d\n", str, file, line);
    _exit(2);
}

void nr_spectral_init(int rx_chan, TYPEREAL nr_param[NOISE_PARAMS]);
void nr_spectral_process(int rx_chan, int nsamps, TYPEMONO16* inputsamples, TYPEMONO16* outputsamples);

static const int NR_FRAME = 512;
static const int NR_FRAMES = 40;

// the denoiser keeps no reset entry point, so each check uses its own channel
static const int CH_PINNED = 0, CH_WARMUP = 1, CH_SOLO = 2, CH_INTERLEAVED = 3,
                 CH_OTHER = 4, CH_GAIN_LOW = 5, CH_GAIN_HIGH = 6, CH_NOISE = 7,
                 CH_OUT_OF_BAND = 8, CH_UNINITIALIZED = 9;

// sum of the absolute output samples of each frame
static const long long PINNED_FRAME_ENERGY[NR_FRAMES] = {
    743829, 1518615, 1455669, 1506145, 1496276,
    1440275, 1449186, 1464646, 1509539, 1433861,
    1058870, 879289, 814618, 715573, 712466,
    672050, 619609, 651462, 568366, 653614,
    566721, 614054, 609763, 630147, 632748,
    609527, 584878, 603623, 594403, 610277,
    590241, 578999, 572028, 612015, 620346,
    588227, 584955, 614163, 584448, 574800
};

// one sample per frame, pinned alongside the frame energies
static const int PINNED_SAMPLE_AT[NR_FRAMES] = {
    256, 768, 1280, 1792, 2304, 2816, 3328, 3840,
    4352, 4864, 5376, 5888, 6400, 6912, 7424, 7936,
    8448, 8960, 9472, 9984, 10496, 11008, 11520, 12032,
    12544, 13056, 13568, 14080, 14592, 15104, 15616, 16128,
    16640, 17152, 17664, 18176, 18688, 19200, 19712, 20224
};
static const int PINNED_SAMPLE_VALUE[NR_FRAMES] = {
    -2607, 971, 2786, 2841, 1133,
    3662, -1573, 3429, 667, 2139,
    1365, -274, 888, 981, -25,
    638, 1976, 980, -701, 285,
    1490, -598, 1329, 1654, -729,
    -1849, 306, -208, 3340, -1048,
    -644, -908, -626, 1350, 221,
    -911, -48, -354, -2001, 159
};

static unsigned nr_seed(unsigned sequence)
{
    return 0x12345u + sequence * 0x9e3779b9u;
}

// deterministic noisy tone; the same sequence for every run
static void nr_fill(unsigned* state, int frame, TYPEMONO16* samples, double amplitude)
{
    for (int i = 0; i < NR_FRAME; i++) {
        *state = *state * 1103515245u + 12345u;
        double noise = ((*state >> 16) & 0x7fff) / 16384.0 - 1.0;
        double tone = 0.35 * sin(i * 0.11 + frame * 0.05);
        long value = lround((noise * 0.25 + tone) * amplitude);
        samples[i] = (TYPEMONO16) (value > 32767 ? 32767 : (value < -32768 ? -32768 : value));
    }
}

static void nr_set_params(int rx_chan, float locut, float hicut, float gain, float alpha, float asnr)
{
    snd_inst[rx_chan].norm_locut = locut;
    snd_inst[rx_chan].norm_hicut = hicut;

    TYPEREAL nr_param[NOISE_PARAMS] = {};
    nr_param[NR_S_GAIN] = gain;
    nr_param[NR_ALPHA] = alpha;
    nr_param[NR_ASNR] = asnr;
    nr_spectral_init(rx_chan, nr_param);
}

// 12 kHz audio, 200..3000 Hz passband, mid-range denoise settings
static void nr_reference_run(int rx_chan, TYPEMONO16* output)
{
    nr_set_params(rx_chan, 200.0, 3000.0, 1.0, 0.95, 30.0);

    unsigned state = nr_seed(1);
    static TYPEMONO16 samples[NR_FRAME];

    for (int frame = 0; frame < NR_FRAMES; frame++) {
        nr_fill(&state, frame, samples, 12000.0);
        nr_spectral_process(rx_chan, NR_FRAME, samples, &output[frame * NR_FRAME]);
    }
}

static long long frame_energy(const TYPEMONO16* output, int frame)
{
    long long energy = 0;
    for (int i = 0; i < NR_FRAME; i++) {
        int value = output[frame * NR_FRAME + i];
        energy += value < 0 ? -value : value;
    }
    return energy;
}

static void dump_pinned(const TYPEMONO16* output)
{
    printf("energy:");
    for (int frame = 0; frame < NR_FRAMES; frame++)
        printf(" %lld", frame_energy(output, frame));
    printf("\nsamples:");
    for (unsigned i = 0; i < sizeof(PINNED_SAMPLE_AT) / sizeof(PINNED_SAMPLE_AT[0]); i++)
        printf(" %d", output[PINNED_SAMPLE_AT[i]]);
    printf("\n");
}

// the denoiser has to reproduce the pinned output of the FFT/iFFT chain
static void test_pinned_output(const TYPEMONO16* output)
{
    for (int frame = 0; frame < NR_FRAMES; frame++) {
        long long energy = frame_energy(output, frame), pinned = PINNED_FRAME_ENERGY[frame];
        // 0.2% covers rounding differences between FFTW plans, hosts and -ffast-math
        REQUIRE(llabs(energy - pinned) <= pinned / 500 + 8);
    }

    for (unsigned i = 0; i < sizeof(PINNED_SAMPLE_AT) / sizeof(PINNED_SAMPLE_AT[0]); i++)
        REQUIRE(abs(output[PINNED_SAMPLE_AT[i]] - PINNED_SAMPLE_VALUE[i]) <= 2);
}

// the first frames only estimate the noise floor, reduction starts afterwards
static void test_warmup_then_reduction(const TYPEMONO16* output)
{
    long long first_half = 0, second_half = 0;
    for (int i = 0; i < NR_FRAME / 2; i++) {
        first_half += abs(output[i]);
        second_half += abs(output[NR_FRAME / 2 + i]);
    }
    // the first overlap-add half of the first frame has no previous-frame history
    REQUIRE(first_half < second_half / 100);
    REQUIRE(second_half > 0);

    REQUIRE(frame_energy(output, 9) > frame_energy(output, 12));
    REQUIRE(frame_energy(output, NR_FRAMES - 1) < frame_energy(output, 4));
}

// plans and buffers are per channel: feeding another channel must not change
// what this one produces
static void test_channels_are_independent()
{
    static TYPEMONO16 solo[NR_FRAMES * NR_FRAME], interleaved[NR_FRAMES * NR_FRAME];
    nr_reference_run(CH_SOLO, solo);

    nr_set_params(CH_INTERLEAVED, 200.0, 3000.0, 1.0, 0.95, 30.0);
    nr_set_params(CH_OTHER, 500.0, 2500.0, 0.5, 0.4, 10.0);

    unsigned first = nr_seed(1), other = nr_seed(7);
    static TYPEMONO16 in_solo[NR_FRAME], in_other[NR_FRAME], out_other[NR_FRAME];

    for (int frame = 0; frame < NR_FRAMES; frame++) {
        nr_fill(&first, frame, in_solo, 12000.0);
        nr_fill(&other, frame, in_other, 12000.0);
        nr_spectral_process(CH_OTHER, NR_FRAME, in_other, out_other);
        nr_spectral_process(CH_INTERLEAVED, NR_FRAME, in_solo, &interleaved[frame * NR_FRAME]);
    }

    for (int i = 0; i < NR_FRAMES * NR_FRAME; i++)
        REQUIRE(abs(solo[i] - interleaved[i]) <= 2);
}

// NR_S_GAIN is applied to the reconstructed samples, so doubling it has to
// double the output without changing anything else in the chain
static void test_output_gain_is_linear()
{
    nr_set_params(CH_GAIN_LOW, 200.0, 3000.0, 1.0, 0.95, 30.0);
    nr_set_params(CH_GAIN_HIGH, 200.0, 3000.0, 2.0, 0.95, 30.0);

    unsigned state = nr_seed(3);
    static TYPEMONO16 samples[NR_FRAME], out_low[NR_FRAME], out_high[NR_FRAME];

    for (int frame = 0; frame < NR_FRAMES; frame++) {
        nr_fill(&state, frame, samples, 4000.0);
        nr_spectral_process(CH_GAIN_LOW, NR_FRAME, samples, out_low);
        nr_spectral_process(CH_GAIN_HIGH, NR_FRAME, samples, out_high);

        for (int i = 0; i < NR_FRAME; i++) {
            REQUIRE(abs(out_high[i] - 2 * out_low[i]) <= 1);
            REQUIRE(abs(out_low[i]) < 16000);
        }
    }
}

// a zero output gain has to silence the channel completely
static void test_zero_gain_mutes()
{
    nr_set_params(CH_GAIN_LOW, 200.0, 3000.0, 0.0, 0.95, 30.0);

    unsigned state = nr_seed(3);
    static TYPEMONO16 samples[NR_FRAME], output[NR_FRAME];

    for (int frame = 0; frame < NR_FRAMES; frame++) {
        nr_fill(&state, frame, samples, 12000.0);
        nr_spectral_process(CH_GAIN_LOW, NR_FRAME, samples, output);
        for (int i = 0; i < NR_FRAME; i++)
            REQUIRE(output[i] == 0);
    }
}

// broadband noise inside the passband is what the denoiser is supposed to remove
static void test_in_band_noise_is_reduced()
{
    nr_set_params(CH_NOISE, 200.0, 3000.0, 1.0, 0.95, 30.0);

    unsigned state = nr_seed(9);
    static TYPEMONO16 samples[NR_FRAME], output[NR_FRAME];
    double in_energy = 0.0, out_energy = 0.0;

    for (int frame = 0; frame < NR_FRAMES; frame++) {
        for (int i = 0; i < NR_FRAME; i++) {
            state = state * 1103515245u + 12345u;
            samples[i] = (TYPEMONO16) lround((((state >> 16) & 0x7fff) / 16384.0 - 1.0) * 8000.0);
        }
        nr_spectral_process(CH_NOISE, NR_FRAME, samples, output);
        if (frame < NR_FRAMES - 10) continue;

        for (int i = 0; i < NR_FRAME; i++) {
            in_energy += (double) samples[i] * samples[i];
            out_energy += (double) output[i] * output[i];
        }
    }

    // enough reduction to matter, but the band is not gated away
    REQUIRE(in_energy > 0.0);
    REQUIRE(out_energy < 0.9 * in_energy);
    REQUIRE(out_energy > 0.5 * in_energy);
}

// bins outside the filter passband keep unity gain, so a signal below the
// lower cutoff keeps its amplitude while the in-band noise is reduced
static void test_out_of_band_signal_keeps_its_amplitude()
{
    nr_set_params(CH_OUT_OF_BAND, 1000.0, 2000.0, 1.0, 0.95, 30.0);

    const double step = 2.0 * M_PI * 100.0 / 12000.0;
    unsigned state = nr_seed(5);
    static TYPEMONO16 samples[NR_FRAME], output[NR_FRAME];
    double in_phase = 0.0, in_quadrature = 0.0, out_phase = 0.0, out_quadrature = 0.0;

    for (int frame = NR_FRAMES / 2; frame < NR_FRAMES; frame++) {
        for (int i = 0; i < NR_FRAME; i++) {
            state = state * 1103515245u + 12345u;
            double noise = ((state >> 16) & 0x7fff) / 16384.0 - 1.0;
            double signal = 0.9 * sin((frame * NR_FRAME + i) * step);
            samples[i] = (TYPEMONO16) lround((noise * 0.1 + signal) * 12000.0);
        }
        nr_spectral_process(CH_OUT_OF_BAND, NR_FRAME, samples, output);

        for (int i = 0; i < NR_FRAME; i++) {
            int sample = frame * NR_FRAME + i;
            in_phase += samples[i] * sin(sample * step);
            in_quadrature += samples[i] * cos(sample * step);
            out_phase += output[i] * sin(sample * step);
            out_quadrature += output[i] * cos(sample * step);
        }
    }

    const double in_amplitude = sqrt(in_phase * in_phase + in_quadrature * in_quadrature);
    const double out_amplitude = sqrt(out_phase * out_phase + out_quadrature * out_quadrature);

    // the spectral weighting can rotate the phase, only the level is meaningful here
    REQUIRE(in_amplitude > 0.0);
    REQUIRE(out_amplitude > 0.8 * in_amplitude);
    REQUIRE(out_amplitude < 1.3 * in_amplitude);
}

// a channel can be switched to this algorithm before its parameters arrive
static void test_uninitialized_channel_passes_through()
{
    static TYPEMONO16 samples[NR_FRAME], output[NR_FRAME];
    unsigned state = nr_seed(11);

    for (int frame = 0; frame < 4; frame++) {
        nr_fill(&state, frame, samples, 12000.0);
        memcpy(output, samples, sizeof(output));
        nr_spectral_process(CH_UNINITIALIZED, NR_FRAME, samples, output);
        REQUIRE(memcmp(output, samples, sizeof(output)) == 0);
    }
}

int main(int argc, char** argv)
{
    snd_rate = 12000;

    static TYPEMONO16 pinned[NR_FRAMES * NR_FRAME], warmup[NR_FRAMES * NR_FRAME];
    nr_reference_run(CH_PINNED, pinned);
    nr_reference_run(CH_WARMUP, warmup);

    if (argc > 1 && strcmp(argv[1], "--dump") == 0) {
        dump_pinned(pinned);
        return 0;
    }

    test_pinned_output(pinned);
    test_warmup_then_reduction(warmup);
    test_channels_are_independent();
    test_output_gain_is_linear();
    test_zero_gain_mutes();
    test_in_band_noise_is_reduced();
    test_out_of_band_signal_keeps_its_amplitude();
    test_uninitialized_channel_passes_through();

    printf("nr_spectral: %d frames OK\n", NR_FRAMES);
    return 0;
}
