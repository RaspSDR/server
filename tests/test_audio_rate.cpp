/*
 The FPGA decimates the ADC clock by an integer multiple of 256, so an audio rate
 is only deliverable when rate * 256 divides the clock exactly. This pins the
 whole matrix of clocks a startup can produce (init/clk.cpp) against the rates
 that can be asked for, which is what issue #95 was about: the HF branch used to
 round the decimator down and silently run the audio sharp.

 The rates are the ones the admin page offers ("Receiver bandwidth",
 web/kiwi/admin.js c_rates: 12/24/36 kHz) plus the 48 kHz entry only a hand
 edited configuration can reach.
*/

#include "clk.h"
#include "test_assert.h"

#include <stdio.h>

typedef struct {
    const char* name;
    u4_t adc_hz;
    // which of audio_rate_hz[] this clock can produce exactly
    int exact_mask;
} clock_case_t;

#define RATE_BIT(i) (1 << (i))

static const clock_case_t clocks[] = {
    // ADC_CLOCK_HF, and half of it for the "HF frequency range" = 32 MHz setting
    { "HF 122.88 MHz",     122880000U, RATE_BIT(0) | RATE_BIT(1) | RATE_BIT(3) },
    { "HF 61.44 MHz",       61440000U, RATE_BIT(0) | RATE_BIT(1) | RATE_BIT(3) },
    // The two airband profiles; a 36 kHz request forces the second one
    // (init/clk.cpp). Both clocks could also do 48 kHz, which is listed as a
    // capability here, but main.cpp rejects that index in airband mode.
    { "airband 98.304 MHz", 98304000U, RATE_BIT(0) | RATE_BIT(1) | RATE_BIT(3) },
    { "airband 110.592 MHz", 110592000U, RATE_BIT(0) | RATE_BIT(1) | RATE_BIT(2) | RATE_BIT(3) },
};

int main() {
    // the clocks are the ones the code produces, not values the test invented
    REQUIRE((u4_t) ADC_CLOCK_HF == (122880000U));
    REQUIRE(((u4_t) ADC_CLOCK_HF / 2) == (61440000U));
    // the airband clocks below are the profile values in init/clk.cpp; the
    // static_asserts there tie the table to them, and CTest airband_si5351 pins
    // what the clock synthesizer is actually programmed with

    for (unsigned c = 0; c < sizeof(clocks) / sizeof(clocks[0]); c++) {
        const clock_case_t* clock = &clocks[c];

        for (int rate = 0; rate < SND_RATE_COUNT; rate++) {
            bool exact = (clock->exact_mask & RATE_BIT(rate)) != 0;
            REQUIRE((audio_rate_exact(clock->adc_hz, rate)) == (exact));

            u4_t decim = audio_rate_decim(clock->adc_hz, rate);
            if (!exact) {
                REQUIRE((decim) == (0));

                // the shape of the old defect: rounding the decimator down gives
                // a receiver that runs at a rate nobody asked for
                u4_t rounded = clock->adc_hz / (audio_rate_hz[rate] * 256U);
                u4_t delivered = clock->adc_hz / (rounded * 256U);
                REQUIRE((delivered) != (audio_rate_hz[rate]));
            } else {
                // decim is the FPGA setting, so the delivered rate has to be the
                // requested one with no remainder anywhere
                REQUIRE((decim * 256U * audio_rate_hz[rate]) == (clock->adc_hz));
            }
        }

        // whatever is asked for, the rate the startup code settles on is one the
        // clock produces exactly, and is never higher than what was asked
        for (int rate = 0; rate < SND_RATE_COUNT; rate++) {
            int settled = audio_rate_exact_index(clock->adc_hz, rate);
            REQUIRE((settled) >= (0));
            REQUIRE((settled) <= (rate));
            REQUIRE((audio_rate_exact(clock->adc_hz, settled)) == (true));
        }
    }

    // issue #95: 36 kHz in HF. Before the guard the FPGA got decim 13 of the
    // 122.88 MHz clock, i.e. 36923.08 Hz, and 40000 Hz on a 61.44 MHz clock.
    REQUIRE((audio_rate_exact_index(122880000U, 2)) == (1));
    REQUIRE((audio_rate_decim(122880000U, 1) * 256U) == (122880000U / 24000U));
    REQUIRE((audio_rate_decim(122880000U, 1)) == (20U));
    REQUIRE((audio_rate_exact_index(61440000U, 2)) == (1));
    REQUIRE((audio_rate_decim(61440000U, 1)) == (10U));

    // 12 kHz is the floor: it is exact for every clock here, so the fallback can
    // always land somewhere
    for (unsigned c = 0; c < sizeof(clocks) / sizeof(clocks[0]); c++)
        REQUIRE((audio_rate_exact_index(clocks[c].adc_hz, 0)) == (0));

    // a clock no rate divides cannot be settled on: main.cpp panics on that
    REQUIRE((audio_rate_exact_index(10000000U, 3)) == (-1));
    REQUIRE((audio_rate_exact_index(0U, 0)) == (-1));

    // out of range indexes are rejected rather than reading past the table
    REQUIRE((audio_rate_exact(122880000U, -1)) == (false));
    REQUIRE((audio_rate_exact(122880000U, SND_RATE_COUNT)) == (false));
    REQUIRE((audio_rate_decim(122880000U, SND_RATE_COUNT + 1)) == (0));

    printf("audio_rate: OK\n");
    return 0;
}
