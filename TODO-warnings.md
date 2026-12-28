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
| `build-arm` (clang, Release, 348 TU) | 237 | 0 first-party; 380 `externals/dumphfdl` (liquid-dsp `-Wdeprecated-declarations`) + 6 `pkgs/sdrpp_server` + 3 `externals/acarsdec` |
| `build-arm-dbg` (clang, Debug, 348 TU) | - | 0 first-party; the same vendored diagnostics |
| `build-native` (GCC, Debug, 310 TU) | 88 | 0 besides 53 first-party `-Wsign-compare` (50 locations, see appendix) + 7 `pkgs/sdrpp_server` + 2 `externals/acarsdec` |
| `build-harness` (clang, Debug, 310 TU) | - | 0 first-party; 16 `pkgs/EiBi/eibi_proc` (`-Wmissing-braces`) + 6 `pkgs/sdrpp_server` + 4 `externals/acarsdec` |

`CMakeLists.txt` sets `-Wall` for the whole tree and `-Werror` for first-party
code; `pkgs/` and `externals/` are downgraded to warnings again. Anything not
exempt and not listed in `KIWI_DEFERRED_WARNINGS` now stops the build.

clang and GCC still enable different subsets. `-Wsign-compare` is on for
GCC/C++ but not for clang/C++, which is why the item 1 diagnostics only appear
in the native GCC build and not in the ARM build that ships. The clang Debug
build above is what caught the two format-specifier and the four
out-of-range-comparison defects listed at the end of this file, so a single
compiler does not cover the tree.

## Needs a decision

1. **`-Wsign-compare` sweep (50 locations, native build only)** - see the appendix.
   Most are loop counters against unsigned values and are harmless, but each one
   needs to be looked at, and the usual "fix" (`int` -> `u4_t`, or a cast) can
   hide a real signed/unsigned bug. Two options:
   - fix them file by file (a few small patches, no behavior change expected);
   - or state the policy in `CMakeLists.txt` (e.g. `-Wno-sign-compare` plus a
     comment) so the CI log stops repeating them.
   Also worth deciding whether the two builds should use the same warning flags
   at all.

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
   compiles with `-Werror`, passes the 18 non-harness CTest cases under qemu,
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
    the gate for one build. The only diagnostics still tolerated in first-party
    code are the item 1 sign-compare sites, allowed through
    `KIWI_DEFERRED_WARNINGS` as `-Wno-error=sign-compare` so they stay visible;
    that entry has to go when item 1 is done.

    Left to decide: the clang (ARM) and GCC (native) warning sets are not the
    same. `-Wsign-compare` is on for GCC/C++ but not for clang/C++, so the ARM
    build that ships never reports those 50 locations at all. Either add
    `-Wsign-compare` to the C++ flags for clang (after item 1) or state that the
    native build is the warning reference.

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

## Tests added while cleaning up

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

## Appendix: the `-Wsign-compare` sites

53 diagnostics at 50 distinct locations in first-party code (line numbers are
from the current tree; a few files are compiled into both `websdr.bin` and a
test TU, so some locations are reported twice). The one `-Wsign-compare` in
`pkgs/sdrpp_server/sdrpp_server.cpp:534` is vendored and not listed.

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
