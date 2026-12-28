/*
 The receiver delivers audio at adc_clock / (fpga_rx_decim * 256): the FPGA
 decimator is an integer and its last stage is fixed at 256, so an audio rate is
 only achievable when rate * 256 divides the ADC clock exactly. Anything else is
 rounded down to the nearest integer decimator setting and every tone the
 receiver produces comes out scaled by the difference, which is what made the
 36 kHz HF setting unusable (issue #95).

 Airband picks the clock that fits the requested rate (init/clk.cpp). HF has one
 clock, so there the request has to come down to a rate the clock can produce.
*/

#include "clk.h"

const u4_t audio_rate_hz[SND_RATE_COUNT] = { 12000, 24000, 36000, 48000 };

// the exact decimation the FPGA would be given for this rate, or 0 when the
// clock cannot produce it exactly
u4_t audio_rate_decim(u4_t adc_hz, int rate_index) {
    if (adc_hz == 0 || rate_index < 0 || rate_index >= SND_RATE_COUNT)
        return 0;

    u4_t quantum = audio_rate_hz[rate_index] * 256U;
    if (adc_hz % quantum != 0)
        return 0;

    return adc_hz / quantum;
}

bool audio_rate_exact(u4_t adc_hz, int rate_index) {
    return audio_rate_decim(adc_hz, rate_index) != 0;
}

int audio_rate_exact_index(u4_t adc_hz, int rate_index) {
    if (rate_index >= SND_RATE_COUNT)
        rate_index = SND_RATE_COUNT - 1;

    // never raise the rate: a wider bandwidth costs CPU on the target and is
    // not what the admin asked for, while a lower rate only narrows the audio
    for (int i = rate_index; i >= 0; i--) {
        if (audio_rate_exact(adc_hz, i))
            return i;
    }

    return -1;
}
