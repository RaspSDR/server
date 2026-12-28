# TODO-warnings.md

Deferred work and open questions found while cleaning up compiler warnings.
Items marked DONE are already implemented in this tree and still need a review;
the rest need a decision, and some need hardware or an ARM benchmark before
anything changes.

## How the counts were produced

```sh
# ARM/musl target build (clang, -Wall -Werror) - the production build
cmake -S . -B build-arm -DALPINE_ROOT=$HOME/alpine/alpine-root \
    -DCMAKE_TOOLCHAIN_FILE=$PWD/tools/cmake/arm-musl-toolchain.cmake \
    -DCMAKE_BUILD_TYPE=Release -DENABLE_HDFL=ON -DKIWI_TESTS=ON \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON

# the same target build in Debug, i.e. with the project assertions compiled in
cmake -S . -B build-arm-dbg -DALPINE_ROOT=$HOME/alpine/alpine-root \
    -DCMAKE_TOOLCHAIN_FILE=$PWD/tools/cmake/arm-musl-toolchain.cmake \
    -DCMAKE_BUILD_TYPE=Debug -DENABLE_HDFL=ON -DKIWI_TESTS=ON \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON

# native harness build (host GCC, Debug) - what npm test uses
cmake -S . -B build-native -DCMAKE_BUILD_TYPE=Debug -DNATIVE_HARNESS=ON \
    -DENABLE_HDFL=OFF -DCMAKE_EXPORT_COMPILE_COMMANDS=ON

# the same native sources with clang, so the compiler that produces the target
# binary also sees all of the first-party code
cmake -S . -B build-harness -DCMAKE_BUILD_TYPE=Debug -DNATIVE_HARNESS=ON \
    -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
```

Recompiling every translation unit of a build tree and collecting the
diagnostics gives the current state:

| build | before | now |
|---|---|---|
| `build-arm` (clang, Release, 348 TU) | 237 | 0 first-party; 380 `externals/dumphfdl` (liquid-dsp `-Wdeprecated-declarations`) + 7 `pkgs/sdrpp_server` + 3 `externals/acarsdec` |
| `build-arm-dbg` (clang, Debug, 348 TU) | - | 0 first-party; the same vendored diagnostics |
| `build-native` (GCC, Debug, 310 TU) | 88 | 0 first-party; 7 `pkgs/sdrpp_server` + 2 `externals/acarsdec` |
| `build-harness` (clang, Debug, 310 TU) | - | 0 first-party; 16 `pkgs/EiBi/eibi_proc` (`-Wmissing-braces`) + 7 `pkgs/sdrpp_server` + 4 `externals/acarsdec` |

`CMakeLists.txt` sets `-Wall` for the whole tree and `-Werror` for first-party
code; `pkgs/` and `externals/` are downgraded to warnings again. Anything not
exempt and not listed in `KIWI_DEFERRED_WARNINGS` now stops the build.

clang and GCC still enable different subsets, so no single compiler covers the
tree: the clang Debug build above is what caught the two format-specifier and
the four out-of-range-comparison defects listed at the end of this file. The
asymmetry that mattered is closed: `-Wall` enables `-Wsign-compare` for C++ in
GCC but not in clang, so `CMakeLists.txt` now asks for that group explicitly in
`CMAKE_CXX_FLAGS` and the ARM build reports it too. The group is on for C in
clang but not in GCC, and that needs nothing, because the ARM/clang build
already sees every `.c` file in the tree.

## Needs a decision

1. **`-Wsign-compare` sweep (50 locations) - DONE.** The 53 first-party
   diagnostics are reviewed and gone; the appendix lists the sites. Most were a
   loop counter on one side of the comparison and an unsigned bound on the other
   and needed only the counter or the bound moved into one domain. These were
   real defects rather than style:
   - `extensions/Loran_C/loran_c.cpp`: `SET gri/offset/gain/avg_algo/avg_param`
     used the client-supplied channel number straight away as an index into
     `e->ch[NCH]`, which is two entries, so a client could write past the
     `loran_c[]` object; the five handlers now require `0 <= ch < NCH`.
     `scope[]` was one entry shorter than the `nbucket` index the loop allowed
     (`init_gri()` clamps `nbucket` to `MAX_BUCKET` and
     `ext_send_msg_data()` was already told to send `nbucket + 1` bytes).
     `if (bn < c->nbucket-1)` evaluated the subtraction unsigned, so a zero
     bucket count made the bound `UINT_MAX` and let `bn` index `c->avg[]` out of
     range.
   - `rx/rx_sound_cmd.cpp`: a client could set `squelch_tail` negative, which
     turned the squelch and overload-mute timeout tests into a huge unsigned
     bound so that they never expired. The command rejects anything outside
     0..10 s now (the UI's own maximum is 2 s).
   - `rx/rx.h`: `rx_chan_t.camp_id` held a `remote_port` as `u4_t` while
     `conn_t::remote_port` is `int`, so "the camper is gone" was decided across
     two domains. It is `int` now.
   - `extensions/CW_decoder/uhsdr_cw_decoder.cpp`: `cw_t.err_timeout` is a
     `timer_sec()` deadline declared `int`, so the deadline test promoted it to
     `u4_t` and the timeout depended on how long the process had been running.
   - `rx/wdsp/SAM_demod.cpp`: the sample loop counted in `u4_t` against an `int`
     count, so a negative count would have looped 2^32 times.
   - `support/printf.cpp`: `esnprintf()` accepted an encoded result exactly the
     size of the buffer and then `strcpy()`'d the NUL past its end. It has no
     callers today, which is why tightening it is safe.
   - `support/str.cpp`: `kiwi_set_chars()` reported an overlong value and then
     copied `strlen(value)` bytes into a field of exactly `size` bytes, i.e. a
     silent overrun in a release build. It truncates now. No callers today.
   - `net/net.h`: `INET4_DTOH()`/`INET4_DTON()` shifted with `int` operands, so
     any address at or above `0x80000000` came out negative while every address
     in the tree is stored and compared as `u4_t`; a range test against such a
     constant was then always false. The private-network constants in use are all
     below that, so no wrong local/remote decision has been observed.
   - `web/web.cpp`: the `%[substitution]` scan confused the length of the asset
     with the capacity of the copy being built (which grows), and wrote a `%[...]`
     with no closing bracket past the end of the allocation.

   One trap to remember: making a counter unsigned because the warning asks for
   it can hide the bug rather than fix it. That is why `rx/rx_sound.cpp`
   (`s->seq` against the `-1` sentinels) and `aacsuperframe.cpp`
   (`numFrames - 1`) are left as items 18 and 19 instead of being cast.

2. **`assert()` was compiled out in every build - DONE, one part still open.**
   `support/kiwi_assert.h` only defines `assert()`/`assert_*`/`D_PRF`/`D_STMT`
   when `DEBUG` is defined, and no build used to set it, so the asserts in the
   receiver and the `NATIVE_HARNESS` airband clock self test (`init/clk.cpp:126`)
   were no-ops, including in CI. `CMakeLists.txt` now adds `-DDEBUG` to
   `CMAKE_C_FLAGS_DEBUG`/`CMAKE_CXX_FLAGS_DEBUG`, so a `Debug` build (the native
   harness, its CTest run and the unit tests) compiles them in; `Release`, which
   is what gets deployed, is unchanged.

   The first Debug run immediately found a real bug: `log_save.endp`
   (`support/printf.h:34`) was never assigned, so the bounds asserts in
   `printf_init()` and `ll_printf()` compared against NULL; the server now dies
   at startup with the assertion enabled. It is set to the end of the message
   pool in `support/printf.cpp:183`.

   Now checked on the target: an ARM `Debug` cross build (`build-arm-dbg`)
   compiles with `-Werror`, passes the 23 non-harness CTest cases under qemu,
   and ran on the WEB-888 receiver with a live client connection without
   triggering any assertion, which is what item 2 needed to find.

   Still open: that run was startup plus one receiver connection, not a fully
   loaded receiver with every extension active, and `externals/dumphfdl` adds
   its own `-DDEBUG` for `Debug` builds (harmless, but it means an ARM `Debug`
   build also changes HFDL's own logging).

3. **`rx/Teensy/NB_Wild.cpp` stack usage.** The variable-length arrays were
   replaced by fixed buffers bounded by `NB_WILD_MAX_TAPS`/
   `NB_WILD_MAX_IMPULSE_LEN` (`rx/Teensy/teensy.h`) and the parameter ranges are
   now validated (`rx/rx_sound_cmd.cpp:442`, `rx/Teensy/NB_Wild.cpp:38`). What is
   left is the real problem: `nb_Wild_inner()` plus `nb_Wild_process()` now put
   about 7.9 KB of scratch on the `rx_sound` coroutine stack, which is
   `CTF_STACK_SIZE` = 12 KB (`support/coroutines.h:72`). The buffers should move
   into `nb_Wild_t` (one per channel; roughly +86 KB of BSS for
   `MAX_RX_CHANS` = 16) or be sized from the actual block length. Per
   `rx/DSP.md` this needs an ARM benchmark plus a noise-blanker listening check
   on the receiver, so it was not done here.

4. **`zynq/peri.cpp:364` `fpga_reset_wf(wf_chan, cont)`.** The
   `WF_READ_CONTINUES` flag (`zynq/ioctl.h:44`) that used to be built from
   `cont` was never passed to the `WF_START` ioctl, and the dead local was
   removed. Whether the FPGA/driver is supposed to see the flag has to be
   settled against the kernel driver and checked on the Zynq - the callers pass
   `cont = true` only for the overlapped-sampling case
   (`rx/rx_waterfall.cpp:885`).

5. **`support/coroutines.cpp:384` `TaskMinRun()` does nothing.** Its one caller
   is `extensions/wspr/wspr_main.cpp:457`. Either implement the minimum-run-time
   scheduling it promises or delete the API; the WSPR task currently relies on a
   call that has no effect.

6. **`extensions/DRM/dream/linux/ConsoleIO.cpp:200` `CurDataServiceID`.** It is
   computed for each service but never emitted in the JSON the DRM web UI reads,
   so the admin/UI has no way to see the selected data service. Kept with
   `__attribute__((unused))`. Decide whether to add the field and show it in
   `web/extensions/DRM/DRM.js`.

7. **`pkgs/sdrpp_server/sdrpp_server.cpp` (6 warnings, both builds).**
   `fd` and `out8` are file-scope symbols only used by disabled
   `#ifdef` branches, and the three `rxc` locals exist next to commented-out
   `rxc->wb_task = ...` wiring, which may be an unfinished part of the SDRpp
   bridge. `AGENTS.md` says to avoid style-only edits in `pkgs/`, so these were
   left alone. Fixing them means deciding whether the write-task wiring is still
   wanted.

8. **`externals/` code is not first-party but its warnings are in the CI log.**
   With `ENABLE_HDFL=ON` the HFDL build reports ~380
   `-Wdeprecated-declarations` from `liquid-dsp` headers, plus
   `externals/acarsdec/output.c:371` (`%ld` vs `suseconds_t`),
   `:763` (assignment discards `const`) and `:718` (unused `fl`). Either patch
   the submodules/external projects (and push to their remotes first) or build
   them with their warnings silenced.

9. **FT8 encoding change that needs corpus validation.**
   `extensions/FT8/ft8_lib/ft8/message.c:243` used `call_de[len_call_to - 1]`
   when checking for a bracketed callsign; it now uses `len_call_de`. That is
   the obviously intended index, but it changes which callsign is encoded as
   the 58-bit literal when the two callsigns have different lengths. The
   existing tests pass; a check against recorded FT8 traffic would be better.

10. **`kstr_sscanf()` could be format-checked.** `support/str.cpp:106` exists
    because `-Wfortify-source` misjudges every `%m` `scanf` conversion (38 call
    sites). Adding `__attribute__((format(scanf, 2, 3)))` to it would give real
    format checking, but `%m` handling in that check has to be verified first so
    it does not reintroduce noise.

11. **Warning-flag policy - DONE, one decision left.** `-Wall` is set for the
    whole tree and `-Werror` is now on for first-party code: `pkgs/` sources get
    `-Wno-error` through `KIWI_VENDORED_SRCS`, the `acarsdec` target and the
    `externals/dumphfdl` subdirectory (which reaches its `libfec` and generated
    `version.c` targets) get it the same way, and `-DKIWI_WERROR=OFF` disables
    the gate for one build. `KIWI_DEFERRED_WARNINGS` is empty now, so every
    warning clang or GCC can produce in first-party code stops the build.

    Done since this was first written: the clang (ARM) and GCC (native) warning
    sets differ, because `-Wall` enables `-Wsign-compare` for C++ only in GCC.
    `CMAKE_CXX_FLAGS` asks for that group explicitly now, so the ARM build that
    ships reports the same C++ sign-compare sites as the native one.

    A `Debug` native build with clang (`build-harness` above) costs nothing in
    the tree and is how the item 13 `ext.js` bug and the `rx_server_ajax()`
    comparison defects were found; it is not a
    CI job. Either add that compile to `.github/workflows/build.yml` or record
    here that the warning reference is the GCC native build plus the ARM clang
    build.

12. **Folder layout: bundled code is mixed into first-party trees.** `pkgs/` and
    `externals/` are clearly vendored, but several imported DSP libraries sit
    inside first-party directories: `rx/CuteSDR`, `rx/wdsp`, `rx/fldigi`,
    `rx/Teensy`, `extensions/DRM/dream`, `extensions/FT8/ft8_lib` and
    `extensions/CW_skimmer/csdr`. That is why this cleanup had to decide
    file-by-file how much editing is allowed, and why item 11 is awkward to
    implement. Moving them under a single `third_party/` (or `pkgs/`) tree would
    make the boundary enforceable by path. Not done here: it touches the source
    globs (`CMakeLists.txt:217`, `CMakeLists.txt:220`, `CMakeLists.txt:245`), the
    include-path list, `rx/DSP.md`, the test targets and CI paths, so it needs
    its own change with a full ARM + native + browser-harness run.

13. **No lint for the JavaScript that ships to clients.** `web/kiwi/*.js` and
    `web/extensions/*.js` are only checked by running them. `web/extensions/ext.js`
    had a `catch` block that referenced an undefined `s` (the parameter is
    `msg`), so the handler for a failed `ws.send()` threw a `ReferenceError`
    itself and hid the reason; that one is fixed. A `no-undef`/`no-unused-vars`
    pass over the whole UI needs an ESLint setup with the globals each page
    loads, and any change to web assets has to be followed by the minified
    copies and `npm run test:native-browser`.

14. **`web/web.cpp:729` treats loopback as non-local.** `rx_server_ajax()` now
    counts a loopback client as local, like the receiver connections in
    `rx/rx_server.cpp` and the ip blacklist do, but the `port_http_local` check
    still requires an RFC 1918 address, so a browser or proxy on the receiver
    itself cannot use the local-only admin port. Might be intentional; needs a
    decision rather than a guess.

15. **`ADMIN: unknown command` noise from the admin page.** Running the admin UI
    against the receiver logs a burst of `ADMIN: unknown command: ... <SET
    save_cfg_frag=...>`, `<SET GET_CONFIG>`, `<SET GET_USERS>` and
    `<SET STATS_UPD ch=...>` even though the operations work. Those commands are
    handled by `rx_common_cmd()`; the admin stream apparently sees them twice.
    Pre-existing and unrelated to this cleanup, but it hides real admin errors
    in the log.

16. **36 kHz audio in HF mode decimates to the wrong rate - DONE, two follow-ups
    left.** The airband path computed the decimator from an integer clock and
    panicked at startup when the clock was not an exact multiple of
    `snd_rate * 256` (`main.cpp:263-271`), the behaviour reported as the airband
    clock mismatch (issue #95). The HF path truncated instead:
    `rx_decim = (int)(ADC_CLOCK_TYP / snd_rate)` and
    `fpga_rx_decim = rx_decim / 256`. With the 122.88 MHz HF clock, 12 kHz and
    24 kHz are exact (10240/40 and 5120/20) but 36 kHz gave 3413/13, so the FPGA
    delivered `122880000 / (13 * 256)` = 36923 Hz, 2.6% above the 36 kHz the rest
    of the server assumed. With "HF frequency range" set to 32 MHz (the
    `adm.narrowband` setting, which halves the ADC clock at `init/clk.cpp:188`)
    it was 1706/6, i.e. 40000 Hz instead of 36 kHz, 11% high. Audio pitch, the
    waterfall frequency scale and the reported tuning all drift by that factor,
    and `ext_update_get_sample_rateHz()` told extensions `adc_clock / rx_decim`
    = 35997 Hz, a third number. The `real_rate=` startup field came from
    `rx_decim` rather than `fpga_rx_decim * 256`, so the log hid it.

    Fixed: `init/audio_rate.cpp` makes "can this clock produce this rate exactly,
    and with which FPGA decimation" one function, and `main.cpp` derives both
    `fpga_rx_decim` and `rx_decim` from it for both modes. `rx_decim` is now
    always `fpga_rx_decim * 256`, so the rate the audio path uses, the rate
    extensions are given and the rate the FPGA delivers are one number. In HF a
    rate the clock cannot produce falls back to the highest one it can at or
    below the request (36 kHz -> 24 kHz; never up, because a wider bandwidth
    costs CPU on the target and is not what was asked for), logs the substitution
    and stores the rate it settled on so the admin page stops offering an
    impossible pairing. Airband keeps refusing at startup, since there the clock
    is chosen to fit the rate. The static_asserts in `init/clk.cpp` now pin the
    four startup clocks, including that 36 kHz divides neither HF clock.

    `tests/test_audio_rate.cpp` (CTest `audio_rate`) pins the whole
    clock x rate matrix, the fallback never going up, and that a rounded
    decimator really does deliver a rate nobody asked for.

    The admin page also stops offering the impossible pairing: `snd_rate_status()`
    in `web/kiwi/admin.js` disables the 36 kHz entry in HF mode and states that
    the receiver runs at 24 kHz. It needs no copy of the clock matrix because the
    rule for this hardware reduces to "36 kHz only in airband" (both HF clocks,
    122.88 and 61.44 MHz, fail the same test; airband can always reach 36 kHz by
    using the 110.592 MHz profile). The admin-page section of
    `tests/native_browser_smoke.js` pins it, and removing the helper fails that
    test.

    Still open: making the delivered rate the authoritative one everywhere (the
    third option) is the audit-every-user-of-`snd_rate` refactor and is
    deliberately not done. And the receiver still owes the tone measurement: a
    1 kHz input must appear at 1 kHz in HF at 12/24 kHz and in airband at both
    profiles.

17. **Switching antenna clears the ADC dither setting - DONE, one receiver
    check left.** `GPIO_ANNENNA_MASK` was `0x7f`, which includes `GPIO_DITHER`
    (`1 << 6`), while `ant_switch` only ever sets bits 0..5
    (`ant_switch.cpp:44`, six channels). `fpga_set_antenna()` did read/modify/
    write `gpio &= ~GPIO_ANNENNA_MASK`, so every antenna change dropped bit 6 and
    disabled "Enable ADC dithering" until something set it again.

    Fixed: the mask is spelled out from the six antenna bits as
    `GPIO_ANTENNA_MASK` (the misspelled name is gone), and antenna, dither, PGA
    and LED all go through one `fpga_set_gpio(clear, set)` that reads the word,
    merges only the bits that caller owns with `peri_gpio_merge()`, and writes it
    back. The antenna command masks its argument too, so it cannot reach the
    function bits even if a caller passes them. A failed read now returns without
    writing anything, because the current word is unknown and writing one back
    would move the antenna, dither, PGA and LED bits at random.

    `tests/test_peri_gpio.cpp` (CTest `peri_gpio`) compiles the real
    `zynq/peri.cpp` against a fake `ioctl()` that keeps the word, so it needs no
    device; putting `0x7f` back as the mask makes it fail on the reported
    symptom. It runs in the native, ARM and ARM-Debug CTest sets.

    Still open: confirm on a receiver that the ADC noise floor is unchanged after
    an antenna switch with dither enabled. The test pins the register content,
    not the analog effect.

18. **`extensions/DRM/dream/MSC/aacsuperframe.cpp` `numFrames - 1`.** Two places
    subtract one from an unsigned frame count that is derived from
    `audioFrame.size()`; if a frame is ever empty the count wraps and the loop
    runs to a crash. The counters were made unsigned to match what they count,
    but the empty-frame case is imported decoder behaviour and silencing it
    without a recorded DRM stream to test against is a guess. Needs a DRM capture
    (or a corpus test like the other `*_corpus` CTest cases) before changing it.

19. **`rx/rx_sound.cpp` mixes a `u4_t` sequence with `int` `-1` sentinels.**
    `s->seq` counts sound blocks and is `u4_t`; `squelch_on_seq` and
    `overload_timer` use `-1` to mean "not open", so the timeout tests compare a
    `u4_t` with an `int` sum and the casts are written out rather than the types
    unified. `s->seq` is per connection and reset at connect (`rx_sound.cpp:264`)
    and advances once per sound packet, so 2^31, the point at which the sentinels
    and the sequence stop being distinguishable, is not a value a real session
    reaches. It is recorded rather than cast away because the two domains really
    are different, and a change to the packet size or a connection that survives
    a re-pump would make it reachable. Either give the
    timeouts their own "armed" flag or move the sequence to a domain that cannot
    collide with the sentinel; both change sound-loop state, so they need a long
    running-receiver check rather than a cast.

20. **The IQ stream per-block GPS timestamp has no tick source (issue #87).**
    `rx/data_pump.cpp` stamps every buffer `rx->ticks[...] = 0` because nothing
    supplies a tick value, while `rx/rx_sound.cpp` derives the GPS time in the IQ
    header from `time_diff48(ticks, clk.ticks)`, `clk.ticks` being the counter
    captured at the last GPS solution (`gps/gps.cpp` ← `fpga_read_pps()`). A zero
    stamp is not a zero distance: the helper measures across the 48-bit wrap, so
    the header claimed the block was up to 2^48 ticks (about 26 days of ADC
    clock) from the solution, which `fmod()` folded into a plausible looking but
    meaningless `gpssec`. The missing-stamp case is now explicit
    (`time_diff48_stamp()`, CTest `timing_ticks`): an unstamped block is tagged
    with the solution it was measured against, an error under a second because
    the PPS task runs once per second, instead of days.

    What is left is a hardware question for the FPGA/driver owner, not a code
    one: does the current bitstream expose a sample tick counter the driver can
    hand the data pump per buffer, and in what units? Until that is answered
    `TDoA` stays out of the `EXTENSIONS` list in `CMakeLists.txt` (its
    `extensions/TDoA/tdoa.cpp` and `web/extensions/TDoA/` assets are otherwise
    present) and the `#if 0` comparison of consecutive stamps in
    `rx/rx_sound.cpp` stays dead. Once the units are known, pin them with a test
    that compares two channels stamps against the block count.

21. **The admin "Check port open" answer was invented, not read (issue #20).**
    `ui/admin.cpp` asked `www.rx-888.com/api/check_port_open` with no scheme, so
    the request got the front end's redirect page instead of the JSON API, and
    then parsed the body with `sscanf(rp, "status=%d")`, a format the PHP service
    that was replaced years ago used to answer with. Nothing in the reply ever
    matched, so the panel said "Error checking port status" for every outcome,
    including the successful ones the reporter in #20 knew were reachable. The
    second half of the check asked about `net.ip_pvt`, the address on the far
    side of the reporter's own router, which a remote site can never reach.
    `net/port_check.cpp` now builds the https request and judges the body for
    what it says (`isOpen` true/false) rather than for the status it arrived
    with, `curl_get_reply()` keeps the body of an HTTP error so that is possible,
    and both questions are about the two addresses the panel actually shows.
    `tests/test_port_check.cpp` (CTest `port_check`) pins the request form, the
    reply parsing and which nibble carries which answer;
    `tests/test_port_check_status.js` (CTest `js_test_port_check_status`) pins
    the browser half of the same contract.

    What cannot be fixed from this repository: the service answers a probe it
    could not complete with HTTP 500 and `Internal Server Error` rather than
    `{"isOpen":false}` (checked against `example.com:80` = `{"isOpen":true}` and
    `example.com:9` = 500). A port that is really closed therefore renders as
    "?" and not "NO" here, because reporting the service's own failure as a
    closed port would be a guess. That belongs to rx-888.com.

## Tests added while cleaning up

The `%[substitution]` bounds in `web/web.cpp` are not pinned by a dedicated
test, but `native_update` and `native_upload` load the admin page through a real
browser and panic the server (assert(nl <= nsize), then `ERR_EMPTY_RESPONSE`) if
the asset scan is bounded by the growing output copy instead of the asset length.
That is what caught it here.

Three tests came out of the issue fixes rather than out of a warning:

- `tests/test_peri_gpio.cpp` (CTest `peri_gpio`) compiles the real
  `zynq/peri.cpp` against a fake `ioctl()` that keeps the GPIO word, so the
  antenna/dither/PGA/LED merge is pinned without a device. Restoring the old
  `0x7f` antenna mask makes it fail on the reported symptom (item 17).
- `tests/test_audio_rate.cpp` (CTest `audio_rate`) pins which of the audio rates
  each of the four startup clocks can produce exactly, that the HF fallback never
  raises the rate, and that a rounded decimator really does deliver a rate nobody
  asked for (item 16).
- `tests/test_timing_ticks.cpp` (CTest `timing_ticks`) pins the 48-bit wrap
  arithmetic and that an absent per-block tick stamp contributes no time offset
  to the IQ header (item 20).
- `tests/test_port_check.cpp` (CTest `port_check`) pins the "Check port open"
  request URL and that a redirect page, an error page or a truncated answer all
  mean "no answer" rather than "closed" (item 21).
- `tests/test_port_check_status.js` (CTest `js_test_port_check_status`) runs
  `web/kiwi/admin.js` in a `vm` context with the two answer cells stubbed, and
  pins which nibble of the server's byte belongs to which address and how each
  state is rendered. Restoring the old decoder fails it.

`tests/native_upload_test.js` (CTest `native_upload`, needs `NATIVE_HARNESS=ON`)
drives the admin AJAX upload endpoints through a real admin page, because the
one-time authkey they need only exists after a browser has authenticated as
admin. It pins: a JPEG that is accepted and written to `config/photo.upload`
unchanged; a PNG rejected with rc=2 without touching the previous upload; a
body that is not multipart rejected with rc=3; an already-used authkey rejected
with rc=1; and the same multipart handling for the DX import (`/DX`). Both
server fixes below fail this test when reverted.

## Markers left on purpose

Debug-only variables that are referenced exclusively by commented-out or
`#if 0` code were kept and marked instead of deleted, so the debug hooks stay
usable. Review these if the preference is to delete the dead code instead:

- `net/nbuf.cpp:271`, `init/dx.cpp:464`, `rx/fldigi/rsid/rsid.cpp:239,393`,
  `extensions/DRM/dream/MSC/xheaacsuperframe.cpp:178`,
  `extensions/DRM/dream/linux/ConsoleIO.cpp:200`, `pkgs/EiBi/eibi_proc.cpp:362`
  (`__attribute__((unused))`)
- `net/net.cpp:260` (`rtn:` label under `#ifdef TEST_DELAYED_IPV4`),
  `rx/CuteSDR/noiseproc.cpp` + `noiseproc.h` (`#if 0` became
  `NOISEPROC_BLANK_DEBUG`), `rx/rx_waterfall.cpp:227`,
  `rx/rx_util.cpp:832` (`#if 0`) and `rx/rx_util.cpp:840`
  (`DEBUG_SIGNAL_BACKTRACE`), `support/str.cpp:179`,
  `extensions/wspr/wspr.cpp`, `extensions/ALE_2G/*`, `ui/admin.cpp:107`
  (definitions wrapped in the same conditional as their only users)

## Behavior changes already made in the warning cleanup

Listed here because they are not pure warning fixes and are worth a review:

- `rx/rx_sound_cmd.cpp` rejects `SET squelch_tail` outside 0..10 s; a client used
  to be able to set it negative, which made the squelch and overload-mute
  timeouts never expire (item 1).
- `extensions/Loran_C/loran_c.cpp` rejects a client channel outside 0..`NCH`-1
  for the five `SET` commands that index `e->ch[]`, and `scope[]` is one entry
  longer, which is what the bucket loop and the message length already assumed
  (item 1).
- `net/net.h INET4_DTOH()`/`INET4_DTON()` return `u4_t` now, so an address of
  128.0.0.0 or above no longer comes out negative. No behaviour changes for the
  private-network ranges in use, but any future range test above that address
  would have been silently false (item 1).
- `support/str.cpp kiwi_set_chars()` truncates an overlong value to the field
  size instead of copying past it; `support/printf.cpp esnprintf()` rejects a
  result exactly the size of the buffer instead of writing the NUL past it.
  Neither has callers today (item 1).
- `rx/wdsp/SAM_demod.cpp` and `extensions/CW_decoder/uhsdr_cw_decoder.cpp`
  changed the type of a loop counter and of a clock deadline; both are no-ops for
  the values callers pass, but they are type changes in the sound and CW paths
  (item 1).

- `%m`-based command parsing now goes through `kstr_sscanf()` (38 sites) so the
  fortify false positives disappear while fortify stays on elsewhere.
- `support/shmem.cpp:87` `SIG_CHECK()` asserted on the wrong mask and ignored
  its arguments; it now checks the mask it is given.
- `rx/rx_server_ajax.cpp`, `rx/wdsp/SAM_demod.cpp`,
  `extensions/SSTV/sstv_vis.cpp` (`mode < MR73` -> `mode < MP73`, the MMSSTV
  filter had been skipping everything), `extensions/ALE_2G/decode_ff_impl.cpp`
  (signed `char` index), `extensions/wspr/wspr.cpp` (`fplast` redeclared inside
  the loop, so the cached filter was never reused), `zynq/peri.cpp` and
  `extensions/FT8/PSKReporter.cpp` (results only checked by `assert()`) were
  real defects, not warnings.
- `rx/CuteSDR/squelch.cpp:156` no longer puts a 4 KB `sqbuf` on the `rx_sound`
  coroutine stack; it uses the existing per-channel `m_OutBuf`.
- `rx/rx_sound_cmd.cpp:406,442` now range-check `SET nb algo/type/param` like
  the `SET nr ...` handlers already did. Before this, `n_type`/`n_param` from a
  client were used directly as array indices into `snd_t`, and `NB_TAPS` /
  `NB_SAMPLES` were used to size buffers in `NB_Wild`.
- `extensions/CW_skimmer/csdr/cw.cpp:274` debug print used `%ld` for `double`
  values cast to `int`, which printed the magnitudes as a constant 0.
- `extensions/DRM/dream/linux/ConsoleIO.cpp:231` inner `rBitRate` shadowed the
  outer one, so the `"br"` value in the DRM status JSON ignored the
  `iStreamID` case.
- `support/printf.cpp:183` assigns `log_save.endp`, which was never set; the
  log-save bounds asserts only became real code once `Debug` builds define
  `DEBUG`.
- `CMakeLists.txt` now fails the build on first-party warnings (`-Werror`,
  `pkgs/`/`externals/` exempted) and defines `DEBUG` for `Debug` builds, so a
  `Debug` configuration is a different binary than before: assertions,
  `assert_*`, `D_PRF`/`D_STMT` and the `#ifdef DEBUG` blocks are compiled in.
- `rx/rx_server_ajax.cpp`: the station-photo upload never worked. The JPEG
  markers were compared as `char`, which is signed on ARM and x86, so
  `data[0] == 0xff` could never be true (clang reported it as a tautological
  out-of-range comparison) and every upload came back rc=2. The comparisons are
  now `(u1_t)` casts, and `data_len < 4` is rejected with rc=2 so the marker
  check cannot index before the start of the buffer.
- `rx/rx_server_ajax.cpp`: for a body that is not multipart at all,
  `mg_parse_multipart()` returns 0 and leaves `data`/`data_len`/`vname`/`fname`
  untouched. `/PIX` used `data[0]` (NULL or a stale pointer) and `/DX` used the
  buffer for the CSV/JSON handling; both printed the uninitialized `vname` and
  `fname`. Both endpoints now report rc=3 for that case, initialize
  `data`/`data_len`/`vname`/`fname`, and the `/DX` `type`, `idx` and `n` used by
  the `fail:` cleanup are initialized as well.
- `rx/rx_server_ajax.cpp`: `isLocal_ip()` covers the RFC 1918 networks and
  reports loopback separately, and this was the only caller that ignored the
  second result, so an upload from the receiver itself (or through a local
  proxy) was rejected with rc=5. It now matches `rx/rx_server.cpp` and
  `net/ip_blacklist.cpp` and treats loopback as local. See item 14 for the
  remaining `port_http_local` case.
- `CMakeLists.txt` no longer defines `__UINT64_FMTx__` for GCC only. It is a
  clang predefined macro (`lx` on x86-64, `llx` on ARM32) for clang's own
  `uint64_t`, not the project `u64_t`, so the two `%" __UINT64_FMTx__` prints
  used a wrong length modifier and printed a different base depending on the
  compiler. `extensions/digi_modes/digi_modes.cpp:229` and
  `extensions/timecode/timecode.cpp:151` print `u64_t` with `%llu` now, which is
  correct for `types.h` on every target.
- `web/extensions/ext.js`: the `catch` in `ext_send()` used an undefined `s`, so
  a failed websocket send produced a `ReferenceError` from the error handler
  instead of the diagnostic. It prints `msg` now (item 13).

## Appendix: the `-Wsign-compare` sites reviewed

Resolved by item 1; kept so the review can check what was looked at. These were
the 53 diagnostics at 50 distinct locations in first-party code (line numbers
are from the tree before the sweep; a few files are compiled into both
`websdr.bin` and a test TU, so some locations are reported twice). The one
`-Wsign-compare` in `pkgs/sdrpp_server/sdrpp_server.cpp:534` is vendored and not
listed.

- `extensions/ALE_2G/ALE_2G.cpp`: 95
- `extensions/CW_decoder/cw_decoder.cpp`: 88
- `extensions/CW_decoder/uhsdr_cw_decoder.cpp`: 1289
- `extensions/DRM/dream/MSC/aacsuperframe.cpp`: 70, 71, 96
- `extensions/DRM/dream/sound/AudioFileIn.cpp`: 403
- `extensions/DRM/dream/sound/drm_kiwiaudio.cpp`: 160
- `extensions/DRM/dream/sourcedecoders/AudioSourceDecoder.cpp`: 131
- `extensions/FAX/fax.cpp`: 72
- `extensions/FT8/FT8.cpp`: 111
- `extensions/Loran_C/loran_c.cpp`: 93, 105, 135, 147, 161, 166, 180, 185
- `extensions/SSTV/sstv_pcm.cpp`: 43, 49, 66
- `extensions/SSTV/sstv_video.cpp`: 278, 290, 318, 324, 327, 379, 388
- `extensions/SSTV/sstv_vis.cpp`: 65, 69
- `extensions/digi_modes/digi_modes.cpp`: 95
- `init/cfg.cpp`: 1438
- `net/net.cpp`: 621, 622
- `rx/Teensy/NB_Wild.cpp`: 112, 238
- `rx/rx_sound.cpp`: 588, 921, 1002, 1028, 1371
- `rx/wdsp/SAM_demod.cpp`: 188
- `support/printf.cpp`: 564
- `support/stats.cpp`: 90
- `support/str.cpp`: 342, 1144
- `ui/admin.cpp`: 977
- `web/web.cpp`: 1141, 1147
