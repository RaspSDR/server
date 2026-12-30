#include "types.h"
#include "config.h"
#include "kiwi.h"
#include "misc.h"
#include "peri.h"
#include "coroutines.h"
#include "clk.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ioctl.h>

#include <atomic>
#include <semaphore.h>

#include "../si5351/LinuxInterface.h"
#include "../si5351/si5351.h"

#include "arm_math.h"

#include "ioctl.h"

static bool init;

static const uint8_t buss_id = 0;
static const uint8_t chip_addr = 0x60;

static I2CInterface* i2c;
static Si5351* si5351;

static int ad8370_fd;

static sem_t wf_sem;
static std::atomic<int> wf_using[4];
static int wf_channels;

void peri_init() {
    if (init)
        return;

    i2c = new LinuxInterface(buss_id, chip_addr);
    si5351 = new Si5351(chip_addr, i2c);

    int int_clk;
    if (clk.ext_ADC_clk) {
        int_clk = 0;
    }
    else {
        int_clk = 1;
    }

    bool i2c_found = si5351->init(SI5351_CRYSTAL_LOAD_0PF, clk.clock_ref, 0);
    if (!i2c_found) {
        sys_panic("i2c si5351 is not found\n\n");
        return;
    }
    else {
        if (si5351->io_error_detected())
            sys_panic("i2c si5351 initialization failed\n\n");

        int ret;
        if (kiwi.airband) {
            const airband_clock_profile_t* profile =
                airband_clock_profile(clk.airband_profile_effective);
            assert(profile != NULL);
            assert(profile->pll_hz == profile->adc_hz * profile->multisynth_div);
            si5351->clear_io_error();
            si5351->set_ms_source(SI5351_CLK0, SI5351_PLLB);
            ret = si5351->set_freq_manual(
                (uint64_t) profile->adc_hz * 100,
                (uint64_t) profile->pll_hz * 100,
                SI5351_CLK0);
        } else {
            ret = si5351->set_freq((uint64_t)(ADC_CLOCK_NOM * 100), SI5351_CLK0);
        }
        si5351->drive_strength(SI5351_CLK0, SI5351_DRIVE_8MA);
        if (ret != 0 || si5351->io_error_detected())
            sys_panic("i2c si5351 ADC clock setup failed\n\n");

        if (kiwi.airband) {
            int retries;
            for (retries = 0; retries < 10; retries++) {
                usleep(10000);
                si5351->update_status();
                if (si5351->io_error_detected())
                    sys_panic("i2c si5351 status read failed\n\n");
                if (!si5351->dev_status.SYS_INIT && !si5351->dev_status.LOL_B)
                    break;
            }
            if (retries == 10)
                sys_panic("i2c si5351 ADC PLL failed to lock\n\n");
        }
        printf("i2c si5351 initialized, error=%d\n", ret);
    }

    if (clk.gpsdo_ext_clk > 0) {
        si5351->set_ms_source(SI5351_CLK2, SI5351_PLLA);
        si5351->set_freq((uint64_t)clk.gpsdo_ext_clk * 100, SI5351_CLK2);
        si5351->drive_strength(SI5351_CLK2, SI5351_DRIVE_8MA);
    }

    bool use_13ch = (kiwi.airband) || (ADC_CLOCK_NOM < 100.0 * MHz);

    // load fpga bitstream
    int status = blocking_system("cat /media/mmcblk0p1/websdr_%s.bit > /dev/xdevcfg", use_13ch ? "vhf" : "hf");
    if (status != 0) {
        panic("Fail to load bitstram file");
    }

    scall("/dev/zynqsdr", ad8370_fd = open("/dev/zynqsdr", O_RDWR | O_SYNC));
    if (ad8370_fd <= 0) {
        sys_panic("Failed to open kernel driver");
    }

    fcntl(ad8370_fd, F_SETFD, FD_CLOEXEC);
    ioctl(ad8370_fd, CLK_SET, int_clk);

    // set airband mode
    rf_enable_airband(kiwi.airband);

    // set default attn to 0
    rf_attn_set(0);

    wf_channels = (fpga_signature() >> 8) & 0x0f;
    sem_init(&wf_sem, 0, wf_channels);

    // Say which status layout the bitstream just loaded has. The anchor words are
    // in the HF build only, so on a VHF receiver the sample clock will report the
    // anchor absent forever rather than waiting for a GPS antenna. Whether the
    // driver can hand them over is settled by the first read.
    uint32_t sig = fpga_signature();
    lprintf("FPGA: signature 0x%08x, status layout 0x%02x, RX sample clock anchor words %s\n",
        sig, RX_SIGNATURE_LAYOUT(sig),
        RX_SIGNATURE_LAYOUT(sig) >= RX_SIGNATURE_LAYOUT_ANCHOR ? "present" : "absent");

    init = TRUE;
}

void rf_attn_set(float f) {
    if (f > 0)
        return;

    int gain = (int)(-f * 2);

    printf("Set PE4312 with %d/0x%x\n", gain, gain);
    if (ioctl(ad8370_fd, AD8370_SET, gain) < 0) {
        printf("AD8370 set RF failed: %s\n", strerror(errno));
    }

    return;
}

void rf_enable_airband(bool enabled) {
    if (ioctl(ad8370_fd, MODE_SET, (int)enabled) < 0) {
        printf("AD8370 set mode failed %s\n", strerror(errno));
    }

    return;
}

void peri_free() {
    assert(init);
    close(ad8370_fd);
    si5351->set_freq((uint64_t)(0 * 100), SI5351_CLK0);
}

static std::atomic<int> write_enabled(0);
void sd_enable(bool write) {
    if (write) {
        int v = std::atomic_fetch_add(&write_enabled, 1);

        if (v == 0) {
            system("mount -o rw,remount /media/mmcblk0p1");
        }
    }
    else {
        int v = std::atomic_fetch_add(&write_enabled, -1);
        if (v == 1) {
            system("mount -o ro,remount /media/mmcblk0p1");
        }
    }
}

static arm_pid_instance_f32 PID;
static const float32_t Kp = 1.4f;  // Proportional gain
static const float32_t Ki = 0.15f; // Integral gain
static const float32_t Kd = 0.01f; // Derivative gain

static int last = 100;

void clock_correction(float error) {

    bool err;
    bool gps_corr = admcfg_bool("gps_corr", &err, CFG_OPTIONAL);
    if (err) gps_corr = false;

    if (!gps_corr) {
        clock_reset_correction();
        return;
    }

    if (last < 3) {
        last++;
        return;
    }
    last = 0;

    float32_t control_output = arm_pid_f32(&PID, error);

    si5351->set_correction((int)control_output, SI5351_PLL_INPUT_XO);

    // printf("Set correction to %d\n", (int)control_output);
}

void clock_reset_correction() {
    // initialize
    PID.Kp = Kp;
    PID.Ki = Ki;
    PID.Kd = Kd;
    arm_pid_init_f32(&PID, 1); // Initialize the PID instance with reset state

    if (si5351->get_correction(SI5351_PLL_INPUT_XO))
        si5351->set_correction(0, SI5351_PLL_INPUT_XO);
}

////////////////////////////////
// FPGA DNA
////////////////////////////////

u64_t fpga_dna() {
    int rc;
    uint64_t signature = 0;
    rc = ioctl(ad8370_fd, GET_DNA, &signature);
    if (rc)
        sys_panic("Get FPGA Signature failed");

    return signature;
}

void fpga_start_rx() {
    int rc = ioctl(ad8370_fd, RX_START, (uint32_t) fpga_rx_decim);
    if (rc)
        sys_panic("Start RX failed");
}

void fpga_rxfreq(int rx_chan, uint64_t freq) {
    int rc;
    struct rx_param_op param = { (__u8)rx_chan, freq };
    rc = ioctl(ad8370_fd, RX_PARAM, &param);
    if (rc)
        lprintf("Set RX freq failed");
}

void fpga_read_rx(void* buf, uint32_t size) {
    int rc;
    struct rx_read_op read_op = { (__u32)(uintptr_t)buf, size };

    while (true) {
        // printf("In: 0x%x %d\t", read_op.address, read_op.length);
        rc = ioctl(ad8370_fd, RX_READ, &read_op);
        if (rc)
            break;
        // printf("OUT: 0x%x %d -> %d\n", read_op.address, read_op.length, read_op.readed);

        if (read_op.readed != read_op.length) {
            read_op.address += read_op.readed;
            read_op.length -= read_op.readed;
            TaskSleepMsec(10);
        }
        else {
            break;
        }
    }

    if (rc < 0) {
        lprintf("Read RX failed");
    }
}

void fpga_start_pps() {
    int rc = ioctl(ad8370_fd, PPS_START, 1);
    if (rc)
        sys_panic("Start PPS failed");
}

// Cached answer to "does this bitstream/driver pair have the anchor": the data
// pump asks once per DMA block, and reading the signature is not something to do
// twenty times a second. -1 until the signature has been read.
static int stamp_available = -1;

bool fpga_sample_stamp_available() {
    if (stamp_available < 0)
        stamp_available = RX_SIGNATURE_LAYOUT(fpga_signature()) >= RX_SIGNATURE_LAYOUT_ANCHOR;

    return stamp_available != 0;
}

bool fpga_sample_stamp(sample_stamp_t* stamp) {
    struct rx_stamp_op op;

    if (!fpga_sample_stamp_available())
        return false;

    // -EPERM before the RX chain has been started is worth nothing but a false
    // return: the caller reports the state of the sample clock instead.
    if (ioctl(ad8370_fd, RX_GET_STAMP, &op)) {
        // -ENOTTY is a driver saying it has no such interface, which stays true
        // until the driver changes; anything else may succeed on the next poll
        if (errno == ENOTTY)
            stamp_available = 0;

        return false;
    }

    stamp->unstable = op.unstable != 0;
    stamp->seq = op.seq;
    stamp->lat_tick = op.lat_tick;
    stamp->lat_frames = op.lat_frames;
    stamp->lat_words = op.lat_words;
    stamp->delta = op.delta;
    stamp->phase = op.phase;
    stamp->lost = op.lost;
    stamp->live_words = op.live_words;
    stamp->write_words = op.write_words;
    stamp->lag_words = op.lag_words;
    stamp->read_words = op.read_words;

    return true;
}

u4_t fpga_rx_lag_limit() {
    return RX_DMA_RING_WORDS + RX_DMA_FIFO_WORDS + RX_DMA_BURST_WORDS;
}

// The kernel's record of the last 1PPS edge, as the PPS subsystem regenerates it
// at every edge. This is the same attribute chrony reads to hold the system clock
// to the edge, which is what makes the second it names the one the ticks of that
// edge are measured in.
#define PPS_ASSERT_PATH "/sys/class/pps/pps0/assert"

bool fpga_pps_edge(pps_edge_t* edge) {
    if (edge == NULL)
        return false;

    FILE* f = fopen(PPS_ASSERT_PATH, "r");
    if (f == NULL) {
        // A receiver with no PPS device reports this through the sample clock
        // state every second; saying it once in the log is for the operator who
        // is reading the log instead of the status page.
        static bool warned = false;
        if (!warned) {
            lprintf("read %s failed: %s\n", PPS_ASSERT_PATH, strerror(errno));
            warned = true;
        }
        return false;
    }

    char line[128];
    bool read_ok = (fgets(line, sizeof(line), f) != NULL);
    fclose(f);

    if (!read_ok)
        return false;

    return pps_edge_parse(line, edge);
}

uint64_t fpga_read_pps() {
    uint32_t pps;
    int rc;

    rc = ioctl(ad8370_fd, PPS_READ, &pps);
    if (rc && errno == EBUSY) {
        return 0;
    }

    if (rc)
        lprintf("read PPS failed");

    return pps;
}

// Every GPIO writer has to go through this: the FPGA hands back the whole word,
// so a caller that wrote a word it built itself would drop the bits owned by the
// other writers.
static int fpga_set_gpio(uint32_t clear, uint32_t set) {
    uint32_t gpio = 0;

    // A failed read leaves the word unknown, so writing one back would send the
    // antenna, dither, PGA and LED bits wherever the uninitialised value put them
    if (ioctl(ad8370_fd, GET_GPIO_MASK, &gpio)) {
        lprintf("Get GPIO failed");
        return -1;
    }

    if (ioctl(ad8370_fd, SET_GPIO_MASK, peri_gpio_merge(gpio, clear, set))) {
        lprintf("Set GPIO failed");
        return -1;
    }

    return 0;
}

int fpga_set_antenna(int mask) {
    // only the antenna bits: the dither, PGA and LED bits live in the same
    // register and the callers never name them
    return fpga_set_gpio(GPIO_ANTENNA_MASK, (uint32_t) mask & GPIO_ANTENNA_MASK);
}

static int fpga_set_bit(bool enabled, int bit) {
    return fpga_set_gpio((uint32_t) bit, enabled? (uint32_t) bit : 0);
}

int fpga_set_pga(bool enabled) {
    return fpga_set_bit(enabled, GPIO_PGA);
}

int fpga_set_dither(bool enabled) {
    return fpga_set_bit(enabled, GPIO_DITHER);
}

int fpga_set_led(bool enabled) {
    return fpga_set_bit(enabled, GPIO_LED);
}

uint32_t fpga_signature() {
    int rc;
    uint32_t signature = 0;
    rc = ioctl(ad8370_fd, GET_SIGNATURE, &signature);
    if (rc)
        sys_panic("Get FPGA Signature failed");

    return signature;
}

void fpga_setovmask(uint32_t mask) {
    /// TODO
}

void fpga_setadclvl(uint32_t val) {
    /// TODO
}

int fpga_reset_wf(int wf_chan, bool cont) {
    int rc;

    // NB: cont is not passed on: WF_START carries only the channel number, so the
    // WF_READ_CONTINUES flag built here never reached the driver. Left as it was;
    // whether the FPGA is supposed to see it needs to be settled on real hardware.
    rc = ioctl(ad8370_fd, WF_START, wf_chan);
    if (rc)
        lprintf("WF Start failed");

    // printf("WF %d started[%d]\n", wf_chan, cont);

    return rc;
}

int fpga_wf_param(int wf_chan, int decimate, uint64_t freq) {
    int rc;
    wf_param_op param = { (__u16)wf_chan, (__u16)decimate, freq };
    rc = ioctl(ad8370_fd, WF_PARAM, &param);
    if (rc)
        lprintf("WF Parameter failed");

    return rc;
}

int fpga_get_wf(int rx_chan) {
    int ret = -1;

    while (ret) {
        ret = sem_wait(&wf_sem);
    }

    for (int i = 0; i < wf_channels; i++) {
        int empty = 0;
        bool exchanged = wf_using[i].compare_exchange_strong(empty, rx_chan + 10);

        if (exchanged) {
            return i;
        }
    }

    panic("Run out of wf channels");

    return -1;
}

void fpga_free_wf(int wf_chan, int rx_chan) {
    if (rx_chan > 0) {
        rx_chan += 10;

        if (!wf_using[wf_chan].compare_exchange_strong(rx_chan, 0)) {
            // the assert below is compiled out of a release build, so report the
            // mismatch here instead of leaving the channel claimed
            lprintf("WF: free of channel %d did not hold rx_chan %d\n", wf_chan, rx_chan);
            assert(!"fpga_free_wf: channel not held by this rx_chan");
        }
    }
    else {
        wf_using[wf_chan].store(0);
    }

    int ret = sem_post(&wf_sem);
    if (ret) panic("sem_post failed");
}

void fpga_read_wf(int wf_chan, void* buf, uint32_t size) {
    int rc;
    struct wf_read_op read_op = { (__u16)wf_chan, (__u32)(uintptr_t)buf, (__u32)size };
    while (true) {
        // printf("In: 0x%x %d\t", read_op.address, read_op.length);
        rc = ioctl(ad8370_fd, WF_READ, &read_op);

        if (rc)
            break;
        // printf("OUT: 0x%x %d -> %d\n", read_op.address, read_op.length, read_op.readed);

        if (read_op.readed != read_op.length) {
            read_op.address += read_op.readed;
            read_op.length -= read_op.readed;
            TaskSleepMsec(1);
            continue;
        }
        else {
            break;
        }
    }

    if (rc)
        lprintf("Read WF failed");
}
