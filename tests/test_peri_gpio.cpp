/*
 The FPGA exposes one GPIO word that carries the antenna select (bits 0..5) and
 the ADC dither, ADC PGA and LED enables (bits 6..8). Every writer reads that
 word and writes it back, so each writer may only change the bits it owns.

 This compiles the real zynq/peri.cpp writers against a fake ioctl() that keeps
 the word. It pins what used to go wrong: an antenna selection cleared bit 6,
 so every antenna switch turned "Enable ADC dithering" off, and a mask that
 covered the function bits would let an antenna selection disturb them again.
*/

#include "types.h"
#include "kiwi.h"
#include "clk.h"
#include "cfg.h"
#include "peri.h"
#include "printf.h"
#include "non_block.h"
#include "coroutines.h"
#include "ioctl.h"

#include "arm_math.h"
#include "test_assert.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>

// normally supplied by the server: peri.cpp only reads these
kiwi_t kiwi;
clk_t clk;
cfg_t cfg_cfg, cfg_adm;
double adc_clock_hz;
int fpga_rx_decim;

void lprintf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

void alt_printf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

int blocking_system(const char* fmt, ...) {
    return 0;
}

// printf.h turns exit() into kiwi_exit_dont_use() for KIWI builds, and that is
// not a noreturn function, so these stubs end in _exit() to match the
// attribute on the declarations they replace
void _panic(const char* str, bool coreFile, const char* file, int line) {
    fprintf(stderr, "panic: %s (%s:%d)\n", str, file, line);
    _exit(1);
}

void _sys_panic(const char* str, const char* file, int line) {
    fprintf(stderr, "panic: %s (%s:%d)\n", str, file, line);
    _exit(1);
}

// printf.h maps exit() to this under KIWI, and REQUIRE() uses it to report a
// failed check
void kiwi_exit_dont_use(int err) {
    _exit(err);
}

void* _TaskSleep(const char* reason, u64_t usec, u4_t* wakeup_test) {
    return NULL;
}

int _cfg_bool(cfg_t* cfg, const char* name, bool* error, u4_t flags) {
    if (error)
        *error = true;
    return 0;
}

const airband_clock_profile_t* airband_clock_profile(int profile) {
    return NULL;
}

// the GPIO word the fake driver keeps, and what the writers asked for
static u4_t gpio_reg;
static int get_count, set_count;   // attempts, including ones the fake made fail
static bool fail_get, fail_set;

// musl declares the ioctl request as int, glibc as unsigned long. The fake
// replaces the real function at link time, so it has to match whichever libc
// this test is being compiled against.
#ifdef __GLIBC__
#define IOCTL_REQUEST_T unsigned long
#else
#define IOCTL_REQUEST_T int
#endif

// GET_GPIO_MASK is _IOR(..., __u32), so it takes a pointer; SET_GPIO_MASK is
// _IOW(..., __u32), so it takes the word by value. The fake has to read the
// argument the same way the driver does.
extern "C" int ioctl(int fd, IOCTL_REQUEST_T request, ...) {
    va_list ap;
    va_start(ap, request);

    if ((unsigned long) request == GET_GPIO_MASK) {
        get_count++;
        if (fail_get) {
            va_end(ap);
            return -1;
        }
        u4_t* arg = (u4_t*) va_arg(ap, void*);
        *arg = gpio_reg;
        va_end(ap);
        return 0;
    }

    if ((unsigned long) request == SET_GPIO_MASK) {
        set_count++;
        if (fail_set) {
            va_end(ap);
            return -1;
        }
        gpio_reg = (u4_t) va_arg(ap, unsigned);
        va_end(ap);
        return 0;
    }

    va_end(ap);
    return -1;
}

static void set_reg(u4_t value) {
    gpio_reg = value;
    get_count = set_count = 0;
    fail_get = fail_set = false;
}

int main() {
    // the mask has to name exactly the antenna bits and no function bit
    REQUIRE((GPIO_ANTENNA_MASK) == (GPIO_ANTENNA0 | GPIO_ANTENNA1 | GPIO_ANTENNA2 | GPIO_ANTENNA3 | GPIO_ANTENNA4 | GPIO_ANTENNA5));
    REQUIRE(!(GPIO_ANTENNA_MASK & GPIO_DITHER));
    REQUIRE(!(GPIO_ANTENNA_MASK & GPIO_PGA));
    REQUIRE(!(GPIO_ANTENNA_MASK & GPIO_LED));
    REQUIRE(!(GPIO_DITHER & GPIO_PGA));
    REQUIRE(!(GPIO_PGA & GPIO_LED));

    // the reported defect: selecting an antenna while dither is on left the
    // dither bit cleared, because the antenna mask reached up to bit 6
    set_reg(GPIO_DITHER | GPIO_ANTENNA0);
    int rc = fpga_set_antenna(GPIO_ANTENNA2);
    REQUIRE((rc) == (0));
    REQUIRE((gpio_reg) == (GPIO_DITHER | GPIO_ANTENNA2));
    REQUIRE((get_count) == (1));
    REQUIRE((set_count) == (1));

    // "all antenna connections grounded", the way the extension sends it
    set_reg(GPIO_DITHER | GPIO_PGA | GPIO_LED | GPIO_ANTENNA1 | GPIO_ANTENNA4);
    fpga_set_antenna(0);
    REQUIRE((gpio_reg) == (GPIO_DITHER | GPIO_PGA | GPIO_LED));

    // a caller that passes more than the antenna bits cannot turn dither, PGA
    // or LED on or off through the antenna command
    set_reg(GPIO_DITHER);
    fpga_set_antenna(GPIO_ANTENNA0 | GPIO_DITHER | GPIO_PGA | GPIO_LED);
    REQUIRE((gpio_reg) == (GPIO_DITHER | GPIO_ANTENNA0));

    set_reg(GPIO_ANTENNA3 | GPIO_DITHER | GPIO_PGA | GPIO_LED);
    fpga_set_antenna(GPIO_ANTENNA0 | GPIO_DITHER | GPIO_PGA | GPIO_LED);
    REQUIRE((gpio_reg) == (GPIO_ANTENNA0 | GPIO_DITHER | GPIO_PGA | GPIO_LED));

    // the function bits keep working, and do not disturb the antenna select
    set_reg(GPIO_ANTENNA0 | GPIO_ANTENNA2);
    fpga_set_dither(true);
    fpga_set_pga(true);
    fpga_set_led(true);
    REQUIRE((gpio_reg) == (GPIO_ANTENNA0 | GPIO_ANTENNA2 | GPIO_DITHER | GPIO_PGA | GPIO_LED));

    fpga_set_dither(false);
    REQUIRE((gpio_reg) == (GPIO_ANTENNA0 | GPIO_ANTENNA2 | GPIO_PGA | GPIO_LED));
    fpga_set_pga(false);
    fpga_set_led(false);
    REQUIRE((gpio_reg) == (GPIO_ANTENNA0 | GPIO_ANTENNA2));

    // switching through every antenna the UI offers leaves the functions alone
    set_reg(GPIO_DITHER | GPIO_PGA);
    for (int antenna = 0; antenna <= 6; antenna++) {
        fpga_set_antenna(antenna == 0? 0 : (1 << (antenna - 1)));
        REQUIRE((gpio_reg & (GPIO_DITHER | GPIO_PGA)) == (GPIO_DITHER | GPIO_PGA));
        REQUIRE((gpio_reg & ~GPIO_ANTENNA_MASK) == (GPIO_DITHER | GPIO_PGA));
    }

    // a failed read means the current word is unknown: nothing may be written
    // back, because that would move the antenna/dither/PGA/LED bits at random
    set_reg(GPIO_DITHER | GPIO_ANTENNA0);
    fail_get = true;
    rc = fpga_set_antenna(GPIO_ANTENNA2);
    REQUIRE((rc) == (-1));
    REQUIRE((get_count) == (1));
    REQUIRE((set_count) == (0));
    REQUIRE((gpio_reg) == (GPIO_DITHER | GPIO_ANTENNA0));

    // a failed write is reported the same way
    set_reg(GPIO_DITHER | GPIO_ANTENNA0);
    fail_set = true;
    rc = fpga_set_antenna(GPIO_ANTENNA2);
    REQUIRE((rc) == (-1));
    REQUIRE((set_count) == (1));
    REQUIRE((gpio_reg) == (GPIO_DITHER | GPIO_ANTENNA0));

    printf("peri_gpio: OK\n");
    return 0;
}
