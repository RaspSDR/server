#pragma once

// NB_Wild: limits of the per-channel buffers in rx/Teensy/NB_Wild.cpp.
// The noise_blank web UI (web/extensions/noise_blank/noise_blank.js) is what
// establishes these ranges, and they must stay in sync.
#define NB_WILD_MAX_TAPS        40
#define NB_WILD_MAX_IMPULSE_LEN 41

void nb_Wild_init(int rx_chan, TYPEREAL nb_param[NOISE_PARAMS]);
void nb_Wild_process(int rx_chan, int nsamps, TYPEMONO16* in, TYPEMONO16* out);

void nr_spectral_init(int rx_chan, TYPEREAL nr_param[NOISE_PARAMS]);
void nr_spectral_process(int rx_chan, int nsamps, TYPEMONO16* in, TYPEMONO16* out);
