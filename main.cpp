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

// Copyright (c) 2014-2022 John Seamons, ZL4VO/KF6VO

#include "types.h"
#include "config.h"
#include "kiwi.h"
#include "valgrind.h"
#include "rx.h"
#include "clk.h"
#include "misc.h"
#include "str.h"
#include "web.h"
#include "peri.h"
#include "eeprom.h"
#include "gps_.h"
#include "coroutines.h"
#include "cfg.h"
#include "net.h"
#include "ext_int.h"
#include "sanitizer.h"
#include "shmem.h" // shmem_init()
#include "debug.h"
#include "mqttpub.h"
#include "usage_stats.h"

#include "version.h"

#ifdef EV_MEAS
#warning NB: EV_MEAS is enabled
#endif

#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <ctype.h>
#include <fcntl.h>
#include <time.h>
#include <sys/resource.h>
#include <sched.h>
#include <math.h>
#include <stdlib.h>
#include <errno.h>
#include <fftw3.h>

kiwi_t kiwi;

int version_maj, version_min;
int rx_chans, wf_chans, nrx_samps, snd_rate, rx_decim, fpga_rx_decim;

int ev_dump = 0, tone, down, gps_chans = GPS_MAX_CHANS, rx_num, wf_num,
    navg = 1, meas, monitors_max, bg,
    print_stats, debian_maj, debian_min, test_flag, dx_print,
    use_foptim, is_locked, drm_nreg_chans;

u4_t ov_mask;

bool create_eeprom, need_hardware, kiwi_reg_debug, have_ant_switch_ext,
    disable_led_task, debug_printfs, cmd_debug;

int main_argc;
char** main_argv;
static bool _kiwi_restart;

void kiwi_restart() {
    // leak detector needs exit while running on main() stack
    _kiwi_restart = true;
    TaskWakeupF(TID_MAIN, TWF_CANCEL_DEADLINE);
    while (1)
        TaskSleepSec(1);
}

int main(int argc, char* argv[]) {
    bool err;

#ifdef NATIVE_HARNESS
    // the harnesses capture stdout through a pipe and stop the server with a signal,
    // so line buffer to keep the recorded log complete when a test fails
    setvbuf(stdout, NULL, _IOLBF, 0);
#endif

    version_maj = VERSION_MAJ;
    version_min = VERSION_MIN;

    main_argc = argc;
    main_argv = argv;

    // enable generation of core file in /tmp
    // scall("core_pattern", system("echo /tmp/core-%e-%s-%p-%t > /proc/sys/kernel/core_pattern"));

#ifndef NATIVE_HARNESS
    // use same filename to prevent looping dumps from filling up filesystem
    scall("core_pattern", system("echo /tmp/core-%e > /proc/sys/kernel/core_pattern"));
    const struct rlimit unlim = { RLIM_INFINITY, RLIM_INFINITY };
    scall("setrlimit", setrlimit(RLIMIT_CORE, &unlim));
    system("rm -f /tmp/core-*"); // remove old core files
#endif

    kiwi.platform = PLATFORM_ZYNQ7010;

    fftwf_make_planner_thread_safe();
    kstr_init();
    shmem_init();
    printf_init();

    system("mkdir -p " DIR_DATA);

#define ARG(s) (strcmp(argv[ai], s) == 0)
#define ARGP() argv[++ai]
#define ARGL(v) \
    if (ai + 1 < argc) (v) = strtol(argv[++ai], 0, 0);

    for (int ai = 1; ai < argc;) {
        if (strncmp(argv[ai], "-o_", 3) == 0) {
            ai++;
            while (ai < argc && ((argv[ai][0] != '+') && (argv[ai][0] != '-'))) ai++;
            continue;
        }

        if (ARG("-kiwi_reg"))
            kiwi_reg_debug = TRUE;
        else if (ARG("-cmd_debug"))
            cmd_debug = TRUE;
        else if (ARG("-bg")) {
            background_mode = TRUE;
            bg = 1;
        }
        else if (ARG("-log")) { log_foreground_mode = TRUE; }
        else if (ARG("-fopt"))
            use_foptim = 1;
        else // in EDATA_DEVEL mode use foptim version of files
            if (ARG("-down"))
                down = 1;
            else if (ARG("-debug"))
                debug_printfs = true;
            else if (ARG("-stats") || ARG("+stats")) {
                print_stats = STATS_TASK;
                ARGL(print_stats);
            }
            else if (ARG("-v")) {}
            else // dummy arg so Kiwi version can appear in e.g. htop

                if (ARG("-test")) {
                    ARGL(test_flag);
                    printf("test_flag %d(0x%x)\n", test_flag, test_flag);
                }
                else if (ARG("-dx")) {
                    ARGL(dx_print);
                    printf("dx %d(0x%x)\n", dx_print, dx_print);
                }
                else if (ARG("-led") || ARG("-leds"))
                    disable_led_task = true;
                else

                    if (ARG("-debian")) {}
                else // dummy arg so Kiwi version can appear in e.g. htop
                    if (ARG("-ctrace")) { ARGL(web_caching_debug); }
                    else if (ARG("-ext"))
                        kiwi.ext_clk = true;
                    else if (ARG("-eeprom"))
                        create_eeprom = true;
                    else if (ARG("-dump") || ARG("+dump")) { ARGL(ev_dump); }
                    else if (ARG("-meas"))
                        meas = 1;
                    else

                        if (ARG("-avg")) { ARGL(navg); }
                    else if (ARG("-tone")) { ARGL(tone); }
                    else if (ARG("-rx")) { ARGL(rx_num); }
                    else if (ARG("-wf")) { ARGL(wf_num); }
                    else if (ARG("-ch")) { ARGL(gps_chans); }
                    else

                        lprintf("unknown arg: \"%s\"\n", argv[ai]);

        ai++;
        while (ai < argc && ((argv[ai][0] != '+') && (argv[ai][0] != '-'))) ai++;
    }

    lprintf("KiwiSDR v%d.%d --------------------------------------------------------------------\n",
            version_maj, version_min);
    lprintf("compiled: %s %s on %s\n", __DATE__, __TIME__, COMPILE_HOST);

#ifdef NATIVE_HARNESS
    debian_maj = debian_min = 0;
    disable_led_task = true;
    lprintf("native harness host\n");
#else
    char* reply = read_file_string_reply("/etc/alpine-release");
    if (reply == NULL) panic("debian_version");
    if (sscanf(kstr_sp(reply), "%d.%d", &debian_maj, &debian_min) != 2) panic("debian_version");
    kstr_free(reply);
    lprintf("/etc/debian_version %d.%d\n", debian_maj, debian_min);
#endif

#if defined(USE_ASAN)
    lprintf("### compiled with USE_ASAN\n");
#endif

#if defined(HOST) && defined(USE_VALGRIND)
    lprintf("### compiled with USE_VALGRIND\n");
#endif

    assert(TRUE != FALSE);
    assert(true != false);
    assert(TRUE == true);
    assert(FALSE == false);
    assert(NOT_FOUND != TRUE);
    assert(NOT_FOUND != FALSE);

    debug_printfs |= kiwi_file_exists(DIR_CFG "/opt.debug") ? 1 : 0;

    TaskInit();
    cfg_reload();

    bool update_admcfg = false;
    kiwi.airband = admcfg_default_bool("airband", false, &update_admcfg);
    kiwi.wf_share = admcfg_default_bool("wf_share", false, &update_admcfg);
    kiwi.narrowband = admcfg_default_bool("narrowband", false, &update_admcfg);
    kiwi.airband_adc_clock =
        admcfg_default_int("airband_adc_clock", AIRBAND_ADC_CLOCK_98_304, &update_admcfg);
    if (kiwi.airband_adc_clock < 0 || kiwi.airband_adc_clock >= AIRBAND_ADC_CLOCK_COUNT) {
        kiwi.airband_adc_clock = AIRBAND_ADC_CLOCK_98_304;
        admcfg_set_int("airband_adc_clock", kiwi.airband_adc_clock);
        update_admcfg = true;
    }
    kiwi.snd_rate = admcfg_default_int("snd_rate", 0, &update_admcfg);
    if (kiwi.snd_rate >= 4 || (kiwi.airband && kiwi.snd_rate >= 3)) {
        kiwi.snd_rate = 0;
        admcfg_set_int("snd_rate", kiwi.snd_rate);
        update_admcfg = true;
    }
    admcfg_default_bool("update_reboot", true, &update_admcfg);

    if (update_admcfg) admcfg_save_json(cfg_adm.json); // during init doesn't conflict with admin cfg

    clock_init();
    peri_init();

    uint32_t signature = fpga_signature();
    rx_chans = signature & 0x0f;
    if (kiwi.wf_share)
        wf_chans = rx_chans; // always give most wf channels
    else
        wf_chans = (signature >> 8) & 0x0f;

    // The rate the audio path and the extensions are told about, and the
    // decimation the FPGA is given, have to describe the same clock division.
    // Anything else (the old HF branch rounded the decimator down) leaves the
    // audio running at adc_clock / (fpga_rx_decim * 256) while everything else
    // assumes the requested rate, i.e. every tone is scaled.
    u4_t adc_hz = adc_clock_nominal_hz();
    if (kiwi.airband) {
        // airband picked a clock that fits the rate (init/clk.cpp); if none did
        // there is nothing to do but say so
        if (!audio_rate_exact(adc_hz, kiwi.snd_rate)) {
            lprintf("airband: ADC clock %u is not divisible by audio decimation quantum %u\n",
                adc_hz, audio_rate_hz[kiwi.snd_rate] * 256U);
            panic("airband ADC clock/audio rate mismatch");
        }
    } else if (!audio_rate_exact(adc_hz, kiwi.snd_rate)) {
        int exact = audio_rate_exact_index(adc_hz, kiwi.snd_rate);
        if (exact < 0)
            panic("no audio rate divides the ADC clock");

        lprintf("HF: %d kHz audio is not an exact subdivision of the %.3f MHz ADC clock, using %d kHz\n",
            audio_rate_hz[kiwi.snd_rate] / 1000, adc_hz / 1.0e6, audio_rate_hz[exact] / 1000);
        kiwi.snd_rate = exact;
        // remember the rate actually running, so the admin page does not keep
        // offering a pairing this clock cannot deliver
        admcfg_set_int("snd_rate", kiwi.snd_rate);
        admcfg_save_json(cfg_adm.json); // during init doesn't conflict with admin cfg
    }

    snd_rate = (int) audio_rate_hz[kiwi.snd_rate];
    fpga_rx_decim = (int) audio_rate_decim(adc_hz, kiwi.snd_rate);
    rx_decim = fpga_rx_decim * 256;
    lprintf("firmware: rx_decim=%d fpga_decim=%d sndrate=%dkHz real_rate=%.3f\n",
        rx_decim, fpga_rx_decim, snd_rate / 1000, (double) adc_hz / rx_decim);

    bool no_wf = cfg_bool("no_wf", &err, CFG_OPTIONAL);
    if (err) no_wf = false;
    if (no_wf) wf_chans = 0;

    lprintf("firmware: rx_chans=%d wf_chans=%d gps_chans=%d\n", rx_chans, wf_chans, gps_chans);

    assert(rx_chans <= MAX_RX_CHANS);
    assert(wf_chans <= MAX_WF_CHANS);

    nrx_samps = NRX_SAMPS_CHANS(rx_chans);
    lprintf("firmware: RX rx_decim=%d USE_RX_CICF=%d\n", rx_decim, 0);
    lprintf("firmware: RX srate=%.3f(%d) samps=%d\n",
            ext_update_get_sample_rateHz(ADC_CLK_TYP), snd_rate, nrx_samps);

    assert(nrx_samps <= MAX_NRX_SAMPS);
    assert(nrx_samps <= FASTFIR_OUTBUF_SIZE); // see data_pump.h

    rx_num = rx_chans, wf_num = wf_chans;
    monitors_max = (rx_chans * N_CAMP) + N_QUEUERS;

    TaskInitCfg();

    need_hardware = true;

    // called early, in case another server already running so we can detect the busy socket and bail
    web_server_init(WS_INIT_CREATE);

    if (need_hardware) {
        kiwi.ext_clk = cfg_bool("ext_ADC_clk", &err, CFG_OPTIONAL);
        if (err) kiwi.ext_clk = false;

        net.dna = fpga_dna();
        printf("device DNA %08x|%08x\n", PRINTF_U64_ARG(net.dna));
    }

    mqtt_init();

    rx_server_init();
    usage_stats_init();

    extint_setup();

    web_server_init(WS_INIT_START);

    // switch to ext clock only after GPS clock switch occurs
    if (kiwi.ext_clk) {
        printf("switching to external ADC clock..\n");
        kiwi_msleep(100);
    }

#ifdef NATIVE_HARNESS
    // The fake hardware reports a sample-clock anchor and a PPS edge, so the task
    // that pairs them runs here too: that is the only way the harness can produce
    // a stamped IQ stream, which is the half the browser test of the TDoA panel
    // needs. The gpsd serial path stays off. The anchor is synthetic (see
    // native/peri.cpp): this validates the protocol and the stamp plumbing, not
    // PPS timing.
    gps_pps_main();
#else
    gps_main(argc, argv);
#endif

    CreateTask(stat_task, NULL, MAIN_PRIORITY);

    mqtt_publish("start", "");
    // run periodic housekeeping functions
    while (TRUE) {

        TaskCollect();
        TaskCheckStacks(false);

        TaskSleepReasonSec("main loop", 10);

        if (_kiwi_restart)
        {
            mqtt_publish("stop", "");
            kiwi_exit(0);
        }
    }
}
