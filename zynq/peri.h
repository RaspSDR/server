#pragma once

#include "sample_clock.h"
#include "gps/gps_time.h"

#include <sys/wait.h>

#define GPIO_ANTENNA      (1 << 0)
#define GPIO_ANTENNA0     (1 << 0)
#define GPIO_ANTENNA1     (1 << 1)
#define GPIO_ANTENNA2     (1 << 2)
#define GPIO_ANTENNA3     (1 << 3)
#define GPIO_ANTENNA4     (1 << 4)
#define GPIO_ANTENNA5     (1 << 5)
// The antenna select is bits 0..5 only. Bit 6 is the ADC dither enable, which
// fpga_set_antenna() shares a register with, so the mask is spelled out from the
// antenna bits instead of a constant that a new function bit could join.
#define GPIO_ANTENNA_MASK (GPIO_ANTENNA0 | GPIO_ANTENNA1 | GPIO_ANTENNA2 | GPIO_ANTENNA3 | GPIO_ANTENNA4 | GPIO_ANTENNA5)

#define GPIO_DITHER (1 << 6)
#define GPIO_PGA    (1 << 7)
#define GPIO_LED    (1 << 8)

// Merge one GPIO change into the register the FPGA exposes: `clear` names the
// bits the caller owns and `set` the value they get, so nothing else in the
// word (the other antenna bits, dither, PGA, LED) is disturbed. The callers
// share one GET_GPIO_MASK/SET_GPIO_MASK pair, so each of them has to do this.
static inline uint32_t peri_gpio_merge(uint32_t cur, uint32_t clear, uint32_t set) {
    return (cur & ~clear) | (set & clear);
}

void peri_init();
void peri_free();

void rf_enable_airband(bool enabled);
void rf_attn_set(float attn_dB);

void sd_enable(bool write);
void clock_correction(float freq_error);
void clock_reset_correction();

extern u64_t fpga_dna();

extern void fpga_start_rx();
extern void fpga_read_rx(void* buf, uint32_t size);
extern void fpga_rxfreq(int rx_chan, uint64_t freq);

extern void fpga_start_pps();
extern uint64_t fpga_read_pps();

// Whether the loaded bitstream and the running driver implement the RX sample
// clock anchor at all. It is in the HF bitstream only, so a VHF receiver can
// never stamp an IQ block; an older kernel driver answers for a bitstream that
// can. A caller that only wants timestamps can stop asking here instead of
// polling an interface that does not exist.
extern bool fpga_sample_stamp_available();

// The sample clock anchor the FPGA latched at the last PPS edge, together with
// the driver's position in the RX stream. FALSE when there is nothing to report:
// no anchor in this bitstream or driver, an RX chain that has not been started,
// or a read that came back with an error.
extern bool fpga_sample_stamp(sample_stamp_t* stamp);

// How far ahead of the reader the RX DMA may run before samples start being
// overwritten. Zero on a platform that has no sample clock to report.
extern u4_t fpga_rx_lag_limit();

// What the kernel recorded for the last 1PPS edge the FPGA produced: the time it
// was seen and the edge count. The PPS subsystem stamps the edge with the system
// clock that chrony holds to that same edge, so this is the only available
// second that does not have to wait for a serial report to arrive. FALSE when
// there is no such record: no PPS input, an edge not yet seen, or a platform
// without a PPS device at all.
//
// The sysfs attribute is read rather than /dev/pps0 because the latter can only
// be watched by one client, and on the receiver it is gpsd's.
extern bool fpga_pps_edge(pps_edge_t* edge);

extern int fpga_set_antenna(int mask);
extern int fpga_set_pga(bool enabled);
extern int fpga_set_dither(bool enabled);
extern int fpga_set_led(bool enabled);

extern uint32_t fpga_signature();

extern void fpga_setovmask(uint32_t mask);
extern void fpga_setadclvl(uint32_t val);

extern int fpga_reset_wf(int wf_chan, bool cont);
extern int fpga_wf_param(int wf_chan, int decimate, uint64_t freq);
extern int fpga_get_wf(int rx_chan);
extern void fpga_free_wf(int wf_chan, int rx_chan);
extern void fpga_read_wf(int wf_chan, void* buf, uint32_t size);
