/*
 Regression coverage for the sample-by-sample filters in the audio path:
 the CuteSDR CFir/CIir classes (rx/CuteSDR) and the Kiwi CLMS adaptive
 filter (rx/kiwi). They are the parts of the receiver most likely to be
 rewritten as a kernel-library call, so their response is pinned here.

 Run with --dump to print the pinned values when behavior is intentionally
 changed.
*/

#include "fir.h"
#include "iir.h"
#include "lms.h"
#include "rx_filter.h"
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

void real_printf(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

static const float SAMPLE_RATE = 12000.0;
static const int BLOCK = 512;

static unsigned g_state;

static void seed(unsigned value) { g_state = value; }
static double next_noise() { g_state = g_state * 1103515245u + 12345u; return ((g_state >> 16) & 0x7fff) / 16384.0 - 1.0; }

// deterministic input in the range a receiver would actually deliver
static void fill_noise(TYPEMONO16* buf, int n, double amplitude)
{
    for (int i = 0; i < n; i++)
        buf[i] = (TYPEMONO16) lround(next_noise() * amplitude);
}

static void fill_noise(TYPECPX* buf, int n, double amplitude)
{
    for (int i = 0; i < n; i++) {
        buf[i].re = (TYPEREAL) (next_noise() * amplitude);
        buf[i].im = (TYPEREAL) (next_noise() * amplitude);
    }
}

// run a settled tone through CFir and compare the output amplitude with the
// input amplitude
static double fir_gain_at(CFir& fir, float freq)
{
    static TYPEMONO16 in[BLOCK], out[BLOCK];

    for (int block = 0; block < 8; block++) {
        for (int i = 0; i < BLOCK; i++) {
            const double t = block * BLOCK + i;
            in[i] = (TYPEMONO16) lround(8000.0 * cos(2.0 * M_PI * freq * t / SAMPLE_RATE));
        }
        fir.ProcessFilter(BLOCK, in, out);
    }

    double in_phase = 0.0, in_quadrature = 0.0, out_phase = 0.0, out_quadrature = 0.0;
    for (int i = 0; i < BLOCK; i++) {
        const double t = 7 * BLOCK + i;
        const double c = cos(2.0 * M_PI * freq * t / SAMPLE_RATE), s = sin(2.0 * M_PI * freq * t / SAMPLE_RATE);
        in_phase += in[i] * c;
        in_quadrature += in[i] * s;
        out_phase += out[i] * c;
        out_quadrature += out[i] * s;
    }

    return sqrt(out_phase * out_phase + out_quadrature * out_quadrature) /
        sqrt(in_phase * in_phase + in_quadrature * in_quadrature);
}

// same for the biquad, so the de-emphasis shape can be checked at both ends of
// the audio band
static double iir_gain_at(CIir& iir, float freq)
{
    static TYPEMONO16 in[BLOCK], out[BLOCK];

    for (int block = 0; block < 4; block++) {
        for (int i = 0; i < BLOCK; i++) {
            const double t = block * BLOCK + i;
            in[i] = (TYPEMONO16) lround(8000.0 * cos(2.0 * M_PI * freq * t / SAMPLE_RATE));
        }
        iir.ProcessFilter(BLOCK, in, out);
    }

    double in_phase = 0.0, in_quadrature = 0.0, out_phase = 0.0, out_quadrature = 0.0;
    for (int i = 0; i < BLOCK; i++) {
        const double t = 3 * BLOCK + i;
        const double c = cos(2.0 * M_PI * freq * t / SAMPLE_RATE), s = sin(2.0 * M_PI * freq * t / SAMPLE_RATE);
        in_phase += in[i] * c;
        in_quadrature += in[i] * s;
        out_phase += out[i] * c;
        out_quadrature += out[i] * s;
    }

    return sqrt(out_phase * out_phase + out_quadrature * out_quadrature) /
        sqrt(in_phase * in_phase + in_quadrature * in_quadrature);
}

static long long abs_sum(const TYPEMONO16* buf, int n)
{
    long long sum = 0;
    for (int i = 0; i < n; i++)
        sum += buf[i] < 0 ? -buf[i] : buf[i];
    return sum;
}

// pinned response of the post-AM-detector lowpass, which rx_sound_cmd.cpp
// designs from the passband width (InitLPFilter(0, 1.0, 50.0, hbw, hbw * 1.8, frate))
static void test_am_lowpass()
{
    CFir fir;
    const float hbw = 3000.0;
    const int ntaps = fir.InitLPFilter(0, 1.0, 50.0, hbw, hbw * 1.8, SAMPLE_RATE);

    REQUIRE(ntaps >= 9 && ntaps <= MAX_NUMCOEF);

    // the designed passband is flat and the 50 dB stopband specification shows up
    REQUIRE(fir_gain_at(fir, 100.0) > 0.95);
    REQUIRE(fir_gain_at(fir, 100.0) < 1.05);
    REQUIRE(fir_gain_at(fir, 2000.0) > 0.95);
    REQUIRE(fir_gain_at(fir, 6000.0) < 0.02);

    seed(0x2345u);
    static TYPEMONO16 in[BLOCK], out[BLOCK];
    fill_noise(in, BLOCK, 8000.0);
    fir.ProcessFilter(BLOCK, in, out);
    REQUIRE(abs_sum(out, BLOCK) > 0);
}

// the de-emphasis coefficient tables in rx/rx_filter.h are indexed by
// kiwi.snd_rate and the requested time constant, so pin every row's response
static void deemp_row_sums(const float (*table)[N_DEEMP_TAPS], long long* sums)
{
    static TYPEMONO16 in[BLOCK], out[BLOCK];

    for (int row = 0; row < N_NFM_DEEMP * 3; row++) {
        CFir fir;
        fir.InitConstFir(N_DEEMP_TAPS, table[row], SAMPLE_RATE);

        seed(0x3456u);
        fill_noise(in, BLOCK, 8000.0);
        fir.ProcessFilter(BLOCK, in, out);

        sums[row] = abs_sum(out, BLOCK);
        REQUIRE(sums[row] > 0);
    }
}

static const long long PINNED_NFM_SUMS[6] = { 576299, 677552, 576737, 570940, 599025, 362561 };
static const long long PINNED_AM_SSB_SUMS[6] = { 1369875, 1558017, 1258091, 1479230, 931130, 1138258 };

static void test_deemp_tables()
{
    long long sums[6];

    deemp_row_sums(nfm_deemp, sums);
    for (int row = 0; row < 6; row++)
        REQUIRE(sums[row] == PINNED_NFM_SUMS[row]);

    deemp_row_sums(am_ssb_deemp, sums);
    for (int row = 0; row < 6; row++)
        REQUIRE(sums[row] == PINNED_AM_SSB_SUMS[row]);
}

// CFir also feeds complex and integer streams; the int16 output is a plain
// truncation with no rounding or clamping
static void test_processfilter_overloads()
{
    const TYPEREAL coef[5] = { 0.0, 0.25, 0.5, 0.25, 0.0 };

    const TYPEREAL qcoef[5] = { 0.0, 0.5, 0.25, 0.125, 0.0 };

    CFir real_to_int, real_to_complex, complex_to_complex;
    real_to_int.InitConstFir(5, coef, SAMPLE_RATE);
    // the real to complex form runs the separate I and Q coefficient sets that
    // the SSB sideband filter uses
    real_to_complex.InitConstFir(5, coef, qcoef, SAMPLE_RATE);
    complex_to_complex.InitConstFir(5, coef, qcoef, SAMPLE_RATE);

    static TYPEMONO16 in_int[16], out_int[16];
    static TYPECPX in_c[16], out_c[16], out_rc[16];
    for (int i = 0; i < 16; i++) {
        in_int[i] = (TYPEMONO16) (i * 100);
        in_c[i].re = (TYPEREAL) (i * 100);
        in_c[i].im = (TYPEREAL) (-i * 50);
    }

    real_to_int.ProcessFilter(16, in_int, out_int);
    // y[n] = coef[1] x[n-1] + coef[2] x[n-2] + coef[3] x[n-3] with x[n] = 100n
    REQUIRE(out_int[4] == 200);
    REQUIRE(out_int[5] == 300);

    // the impulse response is the coefficient array itself, which is what the
    // doubled m_Coef[] array and the rotating m_State index have to preserve
    CFir impulse;
    impulse.InitConstFir(5, coef, SAMPLE_RATE);
    static TYPEMONO16 impulse_in[8], impulse_out[8];
    impulse_in[0] = 1000;
    for (int i = 1; i < 8; i++)
        impulse_in[i] = 0;
    impulse.ProcessFilter(8, impulse_in, impulse_out);
    for (int i = 0; i < 5; i++)
        REQUIRE(impulse_out[i] == (TYPEMONO16) lround(coef[i] * 1000.0));
    REQUIRE(impulse_out[5] == 0);

    // the (TYPEMONO16) cast wraps instead of saturating
    CFir wide;
    const TYPEREAL wide_coef[3] = { 0.0, 2.0, 0.0 };
    wide.InitConstFir(3, wide_coef, SAMPLE_RATE);
    static TYPEMONO16 big_in[4], big_out[4];
    for (int i = 0; i < 4; i++)
        big_in[i] = 30000;
    wide.ProcessFilter(4, big_in, big_out);
    REQUIRE(big_out[2] == (TYPEMONO16) 60000);
    REQUIRE(big_out[2] == -5536);

    static TYPEREAL in_real[16];
    for (int i = 0; i < 16; i++)
        in_real[i] = (TYPEREAL) in_int[i];
    real_to_complex.ProcessFilter(16, in_real, out_rc);
    REQUIRE(out_rc[4].re == 200.0);
    REQUIRE(out_rc[4].im == 212.5);

    complex_to_complex.ProcessFilter(16, in_c, out_c);
    REQUIRE(out_c[4].re == 200.0);
    REQUIRE(out_c[4].im == -106.25);
}

// the biquad used by the optional AM/SSB de-emphasis path: unity at DC and
// attenuation at the top of the audio band
static void test_deemp_biquad()
{
    const double z1 = -exp(-1.0 / (SAMPLE_RATE * 0.000075));
    const double p1 = 1.0 + z1;

    CIir iir;
    // the call site passes the numerator where the parameter names say the
    // denominator; that inversion is what makes this a de-emphasis filter
    iir.InitFilterCoef(2.0, (TYPEREAL) z1, 0.0, 1.0, (TYPEREAL) p1, 0.0);

    const double low_gain = iir_gain_at(iir, 50.0);
    const double high_gain = iir_gain_at(iir, 5500.0);

    REQUIRE(low_gain > 0.95);
    REQUIRE(low_gain < 1.05);
    REQUIRE(high_gain < 0.25);
}

// CLMS subtracts an adaptive prediction of the signal: the notch converges on
// a steady tone and the error signal drops
static void test_lms_autonotch()
{
    CLMS lms;
    TYPEREAL param[NOISE_PARAMS] = {};
    param[NR_DELAY] = 48;
    param[NR_BETA] = 0.125;
    param[NR_DECAY] = 0.99915;
    REQUIRE(lms.Initialize(NR_AUTONOTCH, param) == 0);

    static TYPEMONO16 in[BLOCK], out[BLOCK];
    double early = 0.0, late = 0.0;

    for (int block = 0; block < 40; block++) {
        for (int i = 0; i < BLOCK; i++) {
            const double sample = 12000.0 * sin(2.0 * M_PI * 700.0 * (block * BLOCK + i) / SAMPLE_RATE);
            in[i] = (TYPEMONO16) lround(sample);
        }
        lms.ProcessFilter(BLOCK, in, out);
        for (int i = 0; i < BLOCK; i++) {
            const double value = out[i];
            if (block < 4) early += value * value;
            if (block >= 36) late += value * value;
        }
    }

    REQUIRE(early > 0.0);
    REQUIRE(late < 0.5 * early);
}

// in denoise mode CLMS outputs the filter prediction itself
static void test_lms_denoise()
{
    CLMS lms;
    TYPEREAL param[NOISE_PARAMS] = {};
    param[NR_DELAY] = 1;
    param[NR_BETA] = 0.0058;
    param[NR_DECAY] = 0.98;
    REQUIRE(lms.Initialize(NR_DENOISE, param) == 0);

    static TYPEMONO16 in[BLOCK], out[BLOCK];
    seed(0x5678u);
    double in_energy = 0.0, out_energy = 0.0;

    for (int block = 0; block < 20; block++) {
        fill_noise(in, BLOCK, 8000.0);
        lms.ProcessFilter(BLOCK, in, out);
        for (int i = 0; i < BLOCK; i++) {
            in_energy += (double) in[i] * in[i];
            out_energy += (double) out[i] * out[i];
        }
    }

    REQUIRE(out_energy > 0.0);
    REQUIRE(out_energy < in_energy);
}

int main(int argc, char** argv)
{
    if (argc > 1 && strcmp(argv[1], "--dump") == 0) {
        long long sums[6];
        deemp_row_sums(nfm_deemp, sums);
        printf("nfm:");
        for (int row = 0; row < 6; row++) printf(" %lld", sums[row]);
        deemp_row_sums(am_ssb_deemp, sums);
        printf("\nam_ssb:");
        for (int row = 0; row < 6; row++) printf(" %lld", sums[row]);
        printf("\n");
        return 0;
    }

    test_am_lowpass();
    test_deemp_tables();
    test_processfilter_overloads();
    test_deemp_biquad();
    test_lms_autonotch();
    test_lms_denoise();

    printf("rx_dsp: OK\n");
    return 0;
}
