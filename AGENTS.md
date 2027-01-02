# AGENTS.md

## Scope

This file applies to the entire repository.

Web-888 Server is a C/C++ WebSDR server derived from KiwiSDR. The production
target is the Xilinx Zynq-7010 SoC running 32-bit ARMv7 Alpine Linux with musl.
Treat ARM/Alpine behavior as authoritative.

## Target constraints

- Build production artifacts for ARMv7-A hard-float, Cortex-A9, and NEON.
- Build the ARM target on the host with clang through
  `tools/cmake/arm-musl-toolchain.cmake`, using an Alpine ARMv7 musl root as the
  sysroot. No target program runs during a build, so no qemu is involved.
- `-mvectorize-with-neon-quad` is GCC-only and is applied only when the compiler
  is GNU. State which compiler produced a `websdr.bin` before deploying it or
  comparing behaviour.
- Do not add `-fsingle-precision-constant`. It changes every unsuffixed decimal
  literal to `float`, so a constant that needs more than 24 bits of mantissa is
  wrong before the code using it runs, and clang ignores the option, so the ARM
  binary that ships never had it: enabling it for GCC only makes the native tests
  check floating-point rules the receiver does not use. Write `1.5f` where single
  precision is wanted.
- The post-build `objcopy` and `strip` processing needs GNU binutils for the
  target, from `binutils-arm-linux-gnueabihf` on the host. The copies inside the
  Alpine root are ARM programs, which would put qemu back into the build.
- Headers, libraries and crt objects come from the Alpine ARM root, not from the
  host glibc. Do not assume glibc behavior or validate a release only on x86.
- The expected executable is `websdr.bin`, an ARM EABI5 binary using
  `/lib/ld-musl-armhf.so.1`.
- Keep the Zynq hardware path enabled. `main.cpp` selects
  `PLATFORM_ZYNQ7010`, and `zynq/` accesses the FPGA and `/dev/zynqsdr`.
- Do not add x86-only SIMD, unaligned-access, libc, or compiler assumptions.
  Preserve the existing ARM NEON and hard-float flags unless intentionally
  changing the hardware baseline.
- The runtime expects root-level access and target paths including
  `/root/config`, `/media/mmcblk0p1/config/samples`, `/tmp/kiwi.data`,
  `/dev/zynqsdr`, and `/dev/xdevcfg`.
- Alpine's native `fdk-aac` 2.0.2 is known to crash in the DRM decoder. The
  build copies the repository's ARM32 library from
  `extensions/DRM/FDK-AAC/lib/arm32/`; do not replace it casually.

## Repository layout

- `main.cpp`: process startup, argument handling, platform selection, and
  service initialization.
- `native/`: fake Zynq hardware, EEPROM, and system-control implementations
  used only by the native browser harness.
- `zynq/`: Zynq-7010 hardware integration, FPGA loading, peripherals, and
  Linux driver access.
- `rx/`: receiver, audio, waterfall, filtering, and DSP data paths.
  `rx/DSP.md` records which DSP library to use for each operation and the
  exceptions that are deliberately kept.
- `net/`: networking, services, updates, MQTT, and connection buffers.
- `support/`: threading/coroutine compatibility, shared memory, diagnostics,
  timing, strings, and common runtime utilities.
- `init/`: configuration, clocks, DX data, and startup helpers.
- `gps/`: hardware GPS and PPS-related support.
- `extensions/`: native decoder and receiver extensions. CMake discovers most
  extension C/C++ sources recursively.
- `web/`: browser UI, JavaScript extensions, CSS, HTML, and assets embedded
  into the server binary.
- `packaging/`: `packaging/build-apk.sh` and `packaging/mkapk.py` build the
  `web888-server` apk from a cross build, and `packaging/apkovl/etc/init.d/`
  holds the four services the receiver's boot reads (`web888-install`, `sdrd`,
  `gps-link`, `web888-nginx`). They are apkovl content rather than package content for two
  measured reasons; see "Receiver package, apkovl and boot install".
- `unix_env/kiwi.config/`: configuration templates and sample data copied into
  the build output.
- `pkgs/`: bundled third-party code; avoid broad cleanup or style-only edits.
- `externals/dumphfdl/`: HFDL submodule and external CMake build.
- `tests/`: standalone C/C++, corpus-scored and JavaScript tests registered with
  CTest by `tests/CMakeLists.txt`. They compile receiver or extension sources
  directly instead of linking `websdr.bin`, so they also run in an ARM build
  configured with `-DKIWI_TESTS=ON`. The browser-harness tests
  (`native_mqtt`, `native_update`, `native_upload`) need `NATIVE_HARNESS=ON`.
  `tests/native_browser_smoke.js` drives the native server through a real
  headless browser.
- `tools/`: `tools/alpine-sysroot.sh` fetches the Alpine ARM root the target
  build links against, `tools/cmake/arm-musl-toolchain.cmake` is the ARM
  cross-compile toolchain, `tools/test-native-browser.sh` and
  `tools/test-native-update.sh` build and drive the native browser harness, and
  `tools/get-tdoa-reference-iq.sh` fetches the reference TDoA recordings the
  whole-chain TDoA check measures against. `tools/gps-link-config.sh` is a
  target program, not a build helper: it runs at boot on the receiver, finds the
  line speed the GNSS module actually answers NMEA at, raises it, and writes that
  speed for the gpsd start script to use. The image copies it to
  `/usr/bin/` as part of the `web888-server` package; see "GNSS line speed" under
  "WEB-888 hardware validation".
- `build/`: generated output. Never hand-edit or commit generated files from
  this directory.

## Build environment

Initialize submodules before the first build:

```sh
git submodule update --init --recursive
```

Create the Alpine ARMv7 musl root the target build links against with:

```sh
tools/alpine-sysroot.sh $HOME/alpine/alpine-root
```

It uses the host `apk-tools` with `--arch=armhf`, so no target program is
executed: it needs no qemu, no chroot and no root privileges. The package list
it installs (musl-dev, linux-headers, GCC/G++ for the Alpine triple, FFTW,
zlib, GPSD, libunwind, SQLite, libconfig, libcurl, OpenSSL, FDK-AAC development
files, Perl and the autotools HFDL drives) is in the script; HFDL downloads and
builds its own external projects during the build.

Host packages for a cross build are clang, CMake, make, and
`binutils-arm-linux-gnueabihf`. Release builds also minify web assets, so the
host needs `minify`.

Do not leave a second copy of this checkout inside the source tree. CMake globs
first-party sources recursively, so a duplicate `main.cpp` makes the link fail
with multiple definitions.

### Host cross-compile

`tools/cmake/arm-musl-toolchain.cmake` builds the ARM/musl target on the host:
clang generates the code, host binutils link it, and every header, library and
crt object is taken from the Alpine ARM root. No target binary is executed by
the build, so qemu is not involved in compiling.

```sh
cmake -S . -B build-arm \
    -DALPINE_ROOT=$HOME/alpine/alpine-root \
    -DCMAKE_TOOLCHAIN_FILE=$PWD/tools/cmake/arm-musl-toolchain.cmake \
    -DCMAKE_BUILD_TYPE=Release -DENABLE_HDFL=ON -DKIWI_TESTS=ON
cmake --build build-arm --parallel
```

`ALPINE_ROOT` may also be given as an environment variable, and the toolchain
fails if the root does not look like an Alpine ARM hard-float one.
`externals/dumphfdl` passes its ExternalProject children (`liquid-dsp`,
`libacars`) the same toolchain, so HFDL cross-compiles too. Build-time tools
that CMake has to run, such as `eibi_proc`, are compiled for the host.

Run the ARM unit tests with:

```sh
QEMU_LD_PREFIX=$HOME/alpine/alpine-root ctest --test-dir build-arm -E "native_"
```

`QEMU_LD_PREFIX` lets the host `qemu-arm-static` binfmt handler find the musl
loader of the ARM test binaries. Without it, run them on the receiver.

## Configure and build

Build the ARM target on the host with the cross toolchain described above:

```sh
cmake -S . -B build -DALPINE_ROOT=$HOME/alpine/alpine-root \
    -DCMAKE_TOOLCHAIN_FILE=$PWD/tools/cmake/arm-musl-toolchain.cmake \
    -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
```

`build/websdr.bin` is the target binary, and the generated `build/websdr.dbg`
holds the symbols stripped out of it.

For a faster build when HFDL is unrelated to the change, keep the toolchain
and only turn HFDL off:

```sh
cmake -S . -B build -DALPINE_ROOT=$HOME/alpine/alpine-root \
    -DCMAKE_TOOLCHAIN_FILE=$PWD/tools/cmake/arm-musl-toolchain.cmake \
    -DCMAKE_BUILD_TYPE=Release -DENABLE_HDFL=OFF
cmake --build build --parallel
```

Host builds compile the CTest unit tests by default. A production ARM build does
not; add `-DKIWI_TESTS=ON` to run the same checks under ARM/musl:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DKIWI_TESTS=ON
cmake --build build --parallel
ctest --test-dir build -E "native_"
```

Important build behavior:

- `ENABLE_HDFL` defaults to `ON`. There is no build option for the Zynq
  hardware path: it is always compiled, and only the native harness replaces
  it (see "Native emulator and browser harness").
- CMake selects ARMv7-A/Cortex-A9/NEON/hard-float flags only when the build
  environment reports an ARM processor.
- A non-ARM build enters the `EMULATOR` branch and disables HFDL. It may be
  useful as a compile smoke check, but it is not release validation.
- Release builds minify web assets. Missing `minify` can break asset
  generation.
- `-Wall` applies to the whole tree and `-Werror` to the code the repository
  owns. `pkgs/` and `externals/` are downgraded to warnings again with
  `-Wno-error`, and `-DKIWI_WERROR=OFF` turns the gate off for one build. The
  diagnostics still tolerated in first-party code are listed in
  `KIWI_DEFERRED_WARNINGS` in `CMakeLists.txt` and tracked by number in
  `TODO-warnings.md`; remove the entry when its item is fixed rather than
  adding new ones. That list is currently empty.
  `-Wsign-compare` is requested explicitly for C++ because `-Wall` enables that
  group in GCC but not in clang. Compiler defaults differ in other groups too, and
  both CI jobs configure clang, so a diagnostic that only GCC emits is not caught
  in CI: build with GCC (what an on-target build uses) before changing code that
  depends on it.
- `-DCMAKE_BUILD_TYPE=Debug` defines `DEBUG`, which is what compiles in the
  project `assert()`/`assert_*`/`D_PRF`/`D_STMT` macros from
  `support/kiwi_assert.h`. `Release`, the deployed configuration, has no
  assertions, so the Debug build (`ctest` plus the native browser harness) is
  the checked build and the ARM Release build remains the shipping artifact.
- CMake generates `build/extint.cpp`, `build/version.h`, `build/EiBi.h`, the
  `build/edata_*.cpp` files, copied configuration, and embedded web assets.
- Configuration downloads the current EiBi schedule and HFDL may download and
  build external projects, so a clean build can require network access.
- The post-build step strips `websdr.bin` and writes symbols to `websdr.dbg`.

## Native emulator and browser harness

A regular non-ARM build automatically enters the `EMULATOR` CMake branch. This
removes ARM compiler flags and disables HFDL, but by itself is only a compile
smoke check. It still uses the production Zynq runtime interfaces.

Set `NATIVE_HARNESS=ON` to replace the Zynq interfaces with implementations
from `native/`. The harness:

- exposes four receiver and four waterfall channels;
- generates deterministic complex tones for receiver data and multiple
  carriers for waterfall data;
- stores runtime configuration under `build-native/config`;
- avoids root-only core-dump setup and SD-card configuration copies;
- disables GPS, public registration, updates, LED control, and other external
  target services;
- ignores reboot, halt, and power-off requests;
- registers DRM for browser UI validation, but does not start its decoder
  tasks or target FDK-AAC execution path.

Install the browser dependency and Playwright Chromium once:

```sh
npm install
npx playwright install chromium
```

Run the complete host regression (`test:js` plus the browser harness, which
also runs CTest):

```sh
npm test
```

The script uses all CPUs reported by `nproc`, starts `websdr.bin`, checks the
`/status` endpoint, and launches headless Chromium. The browser test requires
the sound and waterfall WebSockets to reach the open state and verifies that
received fake data advances the waterfall canvas.

Ending a TDoA collection closes a sound connection that carries a block every
~40 ms, so a block the server queued before it saw the close can reach the client
after the client started closing, which Chromium reports as a page error. The
browser test counts that one message, reports `pageCloseRace` in its summary, and
fails above four occurrences; every other page error is still fatal. Do not
switch the count off: it is what shows the race is still its expected size.

That test also reports `tdoaAxis`. The panel cuts its axis at the points where the
IQ header's reported solution age drops, and that byte is a whole-second distance,
so a receiver reading samples within a second of its PPS anchor reports 0 for every
block and the collection is refused for having too few intervals, while one a second
or two behind measures about 30 in the same window. The test asserts the stream and
the rate the stamps measure either way, and requires the axis only when the stamps
support it.

CTest also runs the harness cases that need a browser page rather than a
receiver connection: `native_mqtt`, `native_update` and `native_upload`. The
last one drives the admin AJAX upload endpoints (`/PIX` for the station photo,
`/DX` for a DX list) through the real admin page, because the one-time authkey
they require only exists once a browser has authenticated as admin. It pins the
accepted upload and the rejections (wrong file type, body that is not
multipart, already-used authkey) and restores the configuration it touches.

The default test port is 8073. Override it when necessary:

```sh
WEBSDR_HARNESS_PORT=18073 npm run test:native-browser
```

Use `BUILD_JOBS` to override the automatic build parallelism and
`WEBSDR_HARNESS_BUILD_DIR` to select a different generated build directory.
Do not commit `build-native/` or `node_modules/`.

Run the native updater integration tests independently:

```sh
npm run test:native-update
```

These tests drive the real native server through an admin browser, with a
loopback stand-in for the GitHub releases API and generated ZIP and apk
packages. They cover channel selection, manual and automatic update policies,
cached packages, retry/resume against the one asset url, invalid metadata and
archives, configuration preservation, and reboot request ordering. The suite
also runs through CTest during the complete native browser test. It restores the
admin configuration and removes its temporary installation directory.

Only native builds accept `WEBSDR_UPDATE_AUTOMATIC=1` to exercise automatic
startup checks; they remain disabled by default. `WEBSDR_REBOOT_EVENTS` records
mock reboot requests to an absolute file path. Native reboot requests never
reboot the host. These tests verify the install/reboot decision sequence, not
the target bootloader, actual reboot, or activation of an installed image.

## Validation

Use the smallest relevant checks, but complete target validation on Alpine
ARMv7:

```sh
cmake --build build --parallel
file build/websdr.bin
```

The `file` output should identify a 32-bit ARM EABI5 executable with the musl
ARM hard-float interpreter. With `-DKIWI_TESTS=ON`, also run the unit tests
under ARM/musl; the `-E` filter drops the tests that need the native
harness:

```sh
ctest --test-dir build -E "native_"
```

For the standalone JavaScript tests that need no build (they are also
registered with CTest when the tests are enabled):

```sh
npm run test:js
```

The native harness and its CTest run are `Debug` builds, so they are the checks
that exercise the project assertions. A change that only compiles in `Release`
is not validated; build `Debug` (or run `npm test`) as well.

Tests such as `tests/test_update_channel_check.js` run the browser scripts in a
Node `vm` context. Prefer that for client-side ordering and state changes a
browser harness would reach only by chance.

`tests/test_gps_link_config.js` drives `tools/gps-link-config.sh` against
`tests/fake_atgm336h.py`, a pty model of the CASIC module on `/dev/ttyPS1`: it
knows the `$PCAS01` baud enum, the `$PCAS03` sentence mask, the byte budget of
the speed it is set to, that its speed setting is volatile across a restart, and
that a host uart set to a different speed gets framing noise rather than
sentences. That is what pins the order of a rate change -- discover by listening,
move the receiver before the uart, verify at the new speed, roll back, and write
down only a speed that was heard -- because the bench module has driven no bytes
at all since 2026-12-31 and cannot be asked. It needs `python3` with `pty` and
`termios` and reports SKIP without them.

`tests/test_tdoa_reference_iq.js` is the corpus-scored layer above that: it puts
the reference TDoA project's own DCF77 recordings through
`web/extensions/TDoA/tdoa_stamps.js` and `tdoa_dsp.js` and requires the lags and
the position fit to reproduce numbers measured from that project's code. The
six WAVs are not vendored (8.6 MB of someone else's captures), so the test reads
them from `TDOA_IQ_DIR` and reports SKIP without it:

```sh
TDOA_IQ_DIR=$(tools/get-tdoa-reference-iq.sh) npm run test:js
```

`tools/get-tdoa-reference-iq.sh` pins the upstream commit and a sha256 per file,
caches under `${XDG_CACHE_HOME:-$HOME/.cache}/web888/tdoa-reference`, and refuses
any file that does not hash to the pin -- the expected lags are a property of
those exact bytes, so a corpus that changed underneath the test would report a
defect in the receiver chain that does not exist. `tools/test-native-browser.sh`
calls it before CTest, so `npm test` and CI run this check rather than only
people who remembered the variable; the run prints whether the corpus was
obtained, because a SKIP that nobody notices is how the whole-chain check stayed
out of CI in the first place.

`tests/receiver_device_check.js` is the check that needs a physical receiver.
It reads `/status`, opens browser sessions against the receiver, switches one of
them to IQ mode and decodes the GPS stamp from the sound-stream packets, samples
one channel with the TDoA panel's own collector (`tdoa_collect.js` loaded into a
page on the receiver; `--tdoa-freq`, `--tdoa-seconds`) and checks the collected
stamps pass the panel's own axis check, then listens with several sessions at
once. It also reports the GNSS serial-link witness (`gps_link=`, `gps_rx_rate=`
divided by the `gps_baud=` the receiver itself publishes) without failing on it: a
silent link is a bench fault the operator has to be told about, not a server
defect, while a word that contradicts its own byte rate is. With no `gps_baud=` on
an older receiver it prints the bytes and says no fraction, rather than assuming a
speed.
Whether a TDoA sampler connection must be admitted or refused follows
`sample_clock=`: on a receiver that is not stamping, its own explained refusal is
the pass, and that judgement is pinned without hardware by
`tests/test_device_check_branches.js`. It changes no setting and refuses to run
while users are connected:

```sh
WEBSDR_DEVICE_URL=http://web-888.local:8073/ npm run test:device
```

It is not part of `npm test`: CI has nothing at that URL. It is registered with
CTest only when configured with `-DKIWI_DEVICE_TESTS=ON`, and then carries the
`device` label so a bench run selects it with `ctest -L device`. CI never
configures that option, so the `ctest` commands above never see it; a bench build
that does enable it runs the device check along with every other test. Add the
receiver's own behavior to that file rather than inventing a new one-off probe; a
check that lives only in `/tmp` validates one build once and then is lost.

Hardware-sensitive changes require testing on a Zynq-7010 device with the
matching kernel driver and FPGA bitstream. QEMU or x86 builds cannot validate
FPGA loading, `/dev/zynqsdr` I/O, PPS timing, ADC clock tuning, real-time DSP,
or receiver concurrency. A successful native browser-harness run is not
production or device validation.

Test behavior changes on the real receiver as well as in the harness. Anything
that touches the receiver data path, networking, the web UI, the update path or
shared memory has to be exercised on the development board described in
"WEB-888 hardware validation": cross compile for ARM, stop `sdrd`, start the new
binary there, and drive the changed path from a real client. The login recorded
in that section is enough for non-interactive `ssh`/`scp` from the host, but
start the server itself in a terminal you keep open so startup and hardware
errors stay visible. Read `/status` first and do not interrupt connected users.
A `Debug` ARM cross build run the same way is the only way to find out whether
the project assertions hold on the target, because the deployed `Release` build
compiles them out.

Leave the receiver in a working state when a device test ends: delete any file
the test wrote under `/root/config`, and either restart `sdrd` with the tested
binary or let the user reboot so the production image repopulates the `/root`
RAM disk. Never leave the service stopped.

### Continuous integration

`.github/workflows/build.yml` runs two jobs on every push, and both are the
commands above:

- `native-host-verification` runs `npm test`: the JavaScript tests, then the
  native browser harness, which builds the harness and runs CTest. It caches the
  pinned reference TDoA recordings (`actions/cache`, keyed on the upstream commit
  the corpus is pinned to) and gives the harness step the job token, so the
  corpus fetch is not limited to GitHub's 60 anonymous requests an hour.
- `arm-target-build` provisions the Alpine root with
  `tools/alpine-sysroot.sh` (cached by that script's hash), cross compiles
  `Release` with `ENABLE_HDFL=ON` and `KIWI_TESTS=ON`, checks that
  `build-arm/websdr.bin` is an ARM EABI5 PIE with the musl hard-float
  interpreter, and runs the non-harness CTest subset through qemu-user with
  `QEMU_LD_PREFIX`. No target program is executed by the build itself.

This workflow is the only automatic check of the cross build, so update it
together with the build and test documentation when either changes.

### WEB-888 hardware validation

The development receiver is reachable as `root@web-888.local`. Login is the
`root` account with the lab password `changeme`; use `sshpass -p changeme ssh
root@web-888.local` for non-interactive commands when no host key is installed.
This is a lab credential for the receiver on the private network only: do not
add any other secret to this file, and do not reuse that password elsewhere.

The address is a DHCP lease, and it changes: the receiver has been seen at
10.231.1.184 when `web-888.local` did not resolve at all. If the name fails, scan
the subnet for port 22 and check what answers against the keys already recorded
for the receiver before touching `known_hosts`:

```sh
for i in $(seq 1 254); do (timeout 1 bash -c "echo > /dev/tcp/10.231.1.$i/22" 2>/dev/null \
    && echo "22: 10.231.1.$i") & done; wait
ssh-keyscan -t ecdsa,ed25519,rsa <new-address>
ssh-keygen -F web-888.local
```

On 2027-01-01 all three keys of the new address were byte-identical to the three
recorded for `web-888.local`, which identified the box as the same receiver that
had moved, and only then was the stale entry for the reused address removed. If
they do not match, stop: that is a different machine or a key that has to be
verified out of band.

Check that no users are connected before interrupting the production service:

```sh
curl -fsS http://web-888.local:8073/status
```

The GPS path on the target has no client tools to look at. gpsd 3.25 runs
`-p -n -f 8N1 -s <baud> ... /dev/ttyPS1 /dev/pps0`, where `<baud>` is the speed
the boot-time probe heard the module answer at ("GNSS line speed" below; an image
built before it, and any image whose probe heard nothing, says `-s 9600`). Read it
with `ps | grep gpsd` rather than assuming it (`-p` = never reconfigure the
receiver, `-n` = poll without waiting for a client, `-P` = pidfile, not packet
style), there is no `gpspipe`/`cgps`/`gpsmon` installed, and busybox `nc` cannot
speak the request protocol: it sends no greeting and answers every JSON line with
`{"class":"ERROR"}`. What works is what the server itself does -- `gps_open
("localhost", "2947")`, `gps_stream(&h, WATCH_ENABLE, NULL)`, `gps_mainloop()` --
so a check of what the daemon actually reports is a small libgps client built with
the cross compiler:

```sh
./build-arm/cross-bin/clang -O1 -I$HOME/alpine/alpine-root/usr/include \
    -o /tmp/probe.arm /tmp/probe.c -L$HOME/alpine/alpine-root/usr/lib -lgps
```

`gps_read()` is non-blocking in 3.25 and returns a report with nothing set; only
`gps_mainloop()` waits. Reading `/dev/ttyPS1` directly is meaningless while gpsd
holds it -- the sentences get split between the two readers. The daemon's own
verdict is in `chronyc sources`: its `GPS` refclock sample is the solution time
and its `PPS` sample is the edge, so `#*` on PPS with a microsecond sample and
`#x` on GPS with a multi-second sample says the serial path is late rather than
the antenna being wrong.

Read the PPS half of that with care. `/dev/pps0` on this board is the PL-side
input, and on the bench it has only ever registered the pulse a bitstream reload
makes: the `pps.-1` line in `/proc/interrupts` counted exactly one edge per
`zynqsdr: device is openning`, one or two per boot, never 1PPS. A PPS refclock that
never reaches here is therefore normal and says nothing about the antenna. What
reports whether the edge the stamps are measured from is arriving is
`/status sample_clock=`, which reads the FPGA's own anchor. What reports whether the
module is answering at all is the `ttyPS1` receive count in
`/proc/tty/driver/xuartps`: readable while gpsd holds the port, and zero for a dead
module.

The server reads that counter itself, so the answer is on `/status` and needs no
ssh and no probe: `gps_link=` is `active`, `silent`, `measuring` or `no counter`
(`gps/gps_link.h`, sampled by its own task in `gps/gps.cpp` because neither GPS
task is guaranteed to be running when nothing arrives), and `gps_rx_rate=` is the
bytes/s of the last interval. `active` requires bytes in the interval just
measured, so a 0 B/s reading is never reassuring; `measuring` covers the first
interval and the run of empty ones before `silent` is earned. The admin GPS page shows the same two beside the
sample clock badges. Keep the words distinguishable: `silent` means the port was
there and counted nothing (the bench module in a boot where it never spoke:
`rx:0` five minutes in, and nothing from a direct read with gpsd stopped either),
while `no counter` means the build has no such uart, which is what the native
harness reports and what `tools/test-native-browser.sh` asserts.

`gps_rx_rate=` is also the witness of the line-load problem tracked as T37, and
`gps_baud=` beside it is the number to divide it by. NMEA here is 8N1, ten bits
per character, so a port carries baud/10 B/s at all: the bench module emitted 10190
bytes in the ~11 s after one power-on (926 B/s, 96 % of a 9600 port), and its
steady-state load is about 446 B/s, which is 46 % of that port and 3 % of an
115200 one. `sample_clock_gps_diff=` cannot show that defect -- it reports the lag
of a report that arrived and says `none` about one that never did -- so the rate is
judged as a fraction of the port, not by the fix arriving sooner.

The denominator is published rather than assumed because the speed is no longer
fixed: the server reads it from `/etc/conf.d/gpsd-rate`, the same file
`/etc/conf.d/gpsd` sources into the daemon's `-s`, so the two cannot disagree. A
build with no such file reports `gps_baud=none`, which `tools/test-native-browser.sh`
asserts; nothing in the tree guesses 9600 for a reader that has no speed to divide
by.

### Receiver package, apkovl and boot install

Every program on the receiver is an apk package installed at boot: the initramfs
mounts the FAT partition read-only, unpacks `web-888.apkovl.tar.gz` over a RAM
tmpfs, and runs `apk add $(cat /etc/apk/world)` out of the `cache/` on the card.
The receiver itself is the `web888-server` package, built by
`packaging/build-apk.sh` from a cross build:

```sh
packaging/build-apk.sh --build build-arm --out /tmp/apk --arch armv7 --revision 0
python3 packaging/mkapk.py --check /tmp/apk/web888-server-<version>.apk
```

`--arch` has to be what the receiver reports (`apk --print-arch` is `armv7` on
3.20) or apk refuses the package as not installable. The version comes from the
build's `version.h`, so the package and `sw_version=` cannot disagree.
`packaging/mkapk.py` writes the archive itself, because apk reads the three gzip
members as one tar stream and hashes the compressed bytes.
`tests/test_package_format.py` and `tests/test_package_paths.js` pin both.

The package owns only `/usr`: `websdr.bin`, `acarsdec`, `dumphfdl`,
`gps-link-config.sh`, `libfdk-aac.so.2`, `libliquid.so`, the static web root and
the nginx template/renderer. **No `/etc` path is package content**, and the four
services the boot reads
(`packaging/apkovl/etc/init.d/{web888-install,sdrd,gps-link,web888-nginx}`) reach the receiver
as the copy the image build puts in the apkovl plus the copy an update writes from
the text CMakeLists.txt embeds into `build/web888_apkovl_services.cpp`. Two
measurements, both reproduced on the bench:

- A path a package owns, matching its stored checksum, is absent from
  `apk audit --backup`, which is what `lbu commit` builds the apkovl from, and
  `lbu add` cannot put it back. The admin network and iptables pages run
  `lbu commit -d`, so a package-owned startup script would disappear from the
  card's copy of `/etc` at the first of those.
- openrc caches its dependency tree when a runlevel begins
  (`/run/openrc/deptree`) and refreshes it only if something under `/etc/init.d`
  is *newer* than the cache (openrc 0.55.1 `src/shared/misc.c:_rc_deptree_load()`,
  `src/librc/librc-depend.c:rc_deptree_update_needed()`). Package files carry
  mtime 0, so a script that arrives from a package during the boot runlevel is
  never newer, the cache is left alone, and a service missing from it is skipped
  silently (`rc_deptree_depends()`: no `depinfo`, `continue`). Measured: after such
  a boot the package was installed, `/etc/init.d/sdrd` and `/etc/init.d/gps-link`
  were on disk with their runlevel links, `rc-status default` listed neither, and
  nothing listened on 8073. `touch /etc/init.d/sdrd /etc/init.d/gps-link` and
  `rc-status default` showed both.

That is the first thing to check when a receiver boots, sshd answers, and 8073
does not:

```sh
ssh root@<receiver> 'rc-status default; ls -l /run/openrc/deptree /etc/init.d/sdrd'
```

`sdrd` missing from `rc-status default` entirely (not `stopped`, not `failed`)
means openrc never saw the script.

The package is not in `/etc/apk/world`, and an update must never put it there.
The boot installs that list without `--allow-untrusted`, and apk resolves the
whole list before installing anything, so one entry it cannot resolve leaves a RAM
root with no ssh, no gpsd and no receiver. `apk add <file>` writes a pinned entry
(`web888-server><Q11lOjQZJXKWb85H3ByPS+4lhkEz8=`), so the cleanup pattern is the
unanchored `sed -i '/^web888-server/d'`, in the boot service and in the image
build. The install itself needs `--allow-untrusted` (unsigned locally built
package: without it apk exits 99 `UNTRUSTED signature`) and must not use
`--no-cache` (with it apk re-fetches every repository index even under
`--no-network`, and once held the database lock for minutes on a receiver with
stalled DNS).

An update of an apk release therefore: download and verify, write the four
`/etc/init.d` scripts from the compiled-in text if any of them is out of date or
any runlevel link is missing (`rc-update add`, `lbu add`, one `lbu commit -d`),
and only then copy the package into `/media/mmcblk0p1/packages/` and delete the
version it replaces. Nothing is installed into the running system, and
`restart_required` is set because the reboot is what applies it. `npm run
test:native-update` pins that order and the file states; the boot that consumes
them is checked on the bench.

Two more things measured while moving a bench from the old layout to this one:

- `lbu add` is load-bearing for files no package owns: `/etc/init.d` is not a
  protected directory by default, so `apk audit --backup /etc/init.d` reported the
  `sdrd` and `gps-link` scripts that production's `lbu.list` names and not the
  `web888-install` next to them until a `+` line was added. `/etc/runlevels` *is*
  protected, so rc-update's links are always reported. `lbu.list` is itself saved
  into the apkovl.
- Installing a new version of a package **removes the files the old version owned
  and the new one does not ship**. Upgrading r3 (which owned
  `/etc/init.d/sdrd`, `/etc/init.d/gps-link`) to r4 (which owns no `/etc` path)
  deleted those two files from the running system. For a manual migration that
  installs the new package into the running system, install it first, then write
  the scripts, then `lbu commit`: with the old database still claiming them,
  `lbu commit -d` saved nothing for those paths and the next boot had runlevel
  links pointing at nothing. The OTA path does not install the package into the
  running system; it saves the scripts before publishing the package for the boot
  that installs it.

### Where a release comes from

GitHub is the only release source: the release page an operator publishes is
what a receiver asks about, and there is no second manifest and no second
download host. `net/update.cpp` asks three endpoints of
`https://api.github.com/repos/RaspSDR/server`, and `net/update_release.cpp`
decides what the answer is worth:

- Release channel (`update_channel` false) asks `/releases/latest`, which by
  GitHub's definition is the newest release not marked Pre-release.
- Pre-release channel (true, the default) asks `/releases?per_page=10`, because
  the single-release endpoint cannot answer with a Pre-release at all.
- Installing a dated release from the picker asks
  `/releases/tags/web-888-<yyyymmdd>`, and the release list asks
  `/releases?per_page=20`.
- One release carries both `web888-server-<version>-r<revision>.apk` and the
  card image `web-888-alpine-*-<yyyymmdd>.zip`. The package is chosen when it is
  there, because an installed receiver replaces the package it boots from. The
  image is published for operator reflashing and is never downloaded by the
  receiver. The version segment
  of the apk name has to be the release date as `%d.%d` or the release is passed
  over, and an asset with no `sha256:` digest or no https url is refused rather
  than downloaded.
- Drafts, and releases whose `prerelease`/`draft` marker is not the boolean the
  API sends, are never offered. Every pass-over is logged as `UPDATE: passed
  over by <url>:` with the reason, because a skipped Pre-release and a download
  failure otherwise look the same to the operator.

Unauthenticated the API answers 60 requests an hour per address, and a receiver
asks once a day plus once per admin check, so nothing is cached. When the API
refuses, its own `"message"` is logged; a rate-limit answer and a deleted
release are different problems.

Two properties of those URLs are how GitHub actually answers, not choices this
code made:

- A release asset url is a redirect, not the file. `curl_get_file_resume()`
  follows it (`CURLOPT_FOLLOWLOCATION`, `CURLOPT_MAXREDIRS`); without that the
  bytes written are the redirect's empty body and the failure an operator sees
  is a checksum mismatch on a zero-byte download. `tests/update_fixture_server.js`
  answers every asset url with a 302 for the same reason, so no test can pass
  against a fixture that is easier than the real host.
- An answer counts only from a 2xx status. The body of an error status is still
  kept, because that body is the reason (`curl_get_reply()` reports the status
  line separately from whether the transfer happened), but a page that says "I
  could not do that" is not a release list however well it arrived.

### Publishing a release

A release is one GitHub release carrying both installers, built from one commit.
The image first, because a card that predates the packaging can only be
rewritten:

```sh
cd ..                                                # parent image repository
sudo env SKIP_MODLOOP=1 sh ./scripts/alpine.sh
ls web-888-alpine-3.20-armv7-<yyyymmdd>.zip          # image, for reflashing a card
# alpine.sh removes its temporary web888-packages directory after writing the
# image. Recover the package from that image so both assets are one build.
unzip -p web-888-alpine-3.20-armv7-20270101.zip \
    packages/web888-server-2027.101-r0.apk > /tmp/web888-server-2027.101-r0.apk

gh release create web-888-<yyyymmdd> --prerelease \
    --title "Web-888 firmware <yyyy-mm-dd>" --notes-file /tmp/notes.md \
    web-888-alpine-3.20-armv7-<yyyymmdd>.zip /tmp/web888-server-2027.101-r0.apk
```

`scripts/alpine.sh` runs `server/packaging/build-apk.sh` itself, so the two
assets are the same build. The package version has to be the release date as
`%d.%d` (`2027.101` for `web-888-20270101`) or an update passes the release over
as a version mismatch.

Then check the digest before telling anyone an update is possible: an asset the
API reports without one is refused, and GitHub computes it after the upload.

```sh
curl -fsS https://api.github.com/repos/RaspSDR/server/releases/tags/web-888-<yyyymmdd> |
    python3 -c 'import json,sys
for a in json.load(sys.stdin)["assets"]: print(a["name"], a.get("digest"))'
```

### GNSS line speed

The image no longer assumes that speed. `/etc/init.d/gps-link` runs in the
default runlevel ahead of gpsd (`before gpsd` in its own `depend()`) and runs
`sh /usr/bin/gps-link-config.sh` (package content, so an update replaces it with
the server), which listens at each candidate speed
and counts sentences whose checksum is right, raises the module with `$PCAS01`
before flipping the local uart, verifies by listening again, rolls back if the
receiver refused, and writes the speed it last *heard* to
`/etc/conf.d/gpsd-rate`. `alpine/etc/conf.d/gpsd` sources that file and builds
`-s $GPSD_BAUD` from it, falling back to 9600. The daemon's own `-p` means it
never reconfigures the receiver, so this is the only thing that decides the line
speed. Check which one won with `ps | grep gpsd`, and the reason for a fallback
in the first comment lines of `/etc/conf.d/gpsd-rate`.

An operator pins it by putting `GPS_LINK_WANTED=<baud>`, or an empty value to
leave the module exactly as found, in `/media/mmcblk0p1/gps-link.conf`; the card,
because `/etc` is a RAM disk rebuilt from the apkovl. A `$PCAS01` setting is
volatile until saved, so a power cycle returns the module to its stored speed and
the probe has to run at every boot -- which is also why the file names a heard
speed rather than a configured guess.

The service exits 0 for a silent link (3), a refused change (4) and a change that
left nothing answering (5), because all three wrote a usable rate and gpsd has to
start on it. The whole scan costs about 20 s on the Cortex-A9 with a dead module;
that is the boot delay in front of gpsd, not a hang.

What was measured on the bench on 2026-12-31, with the module driving no bytes at
all: the tool refuses while gpsd holds the port (exit 2, read from the pidfile),
each of the six probes measures 2100 ms for a 2 s window, the fallback 9600 is
written, the service reports `gpsd will use 9600 (exit 3, ...)`, a rate file
handed 115200 makes the daemon start `-s 115200`, and a card `GPS_LINK_WANTED`
reaches the tool. The model in `tests/fake_atgm336h.py` is what pins the change
itself meanwhile.

With a module that answered, the same day, the change and its numbers: a
`--wanted 9600` run against a module resting at 115200 reported
`the receiver answers at 115200`, sent `$PCAS01,1*1D`, and measured 2230 bytes in
5 s there -- 60 checksummed sentences, 0 bad checksums, 446 B/s, 46 % of the port.
A `--wanted 115200` run five minutes later reported `the receiver answers at 9600`,
sent `$PCAS01,5*19`, and measured 2230 bytes in 5 s -- the same 60 sentences, the
same 446 B/s, now 3 % of the port. Same module, same sentence set, one hour apart:
the load is a property of the receiver and the percentage is a property of the
line, which is why `gps_baud=` travels with `gps_rx_rate=`. Listening at a speed
the module does not answer at is also what `--min-valid` is for: at 115200 while
the module was at 9600 the uart counted 19935 bytes and not one of them carried a
valid checksum.

Two things about the probe that only a live module showed. The `$PCAS01` rate is
taken by the module and holds until its power is lost, so a bench that has been
raised once answers at 115200 across service restarts -- the boot probe's `reason:
heard at 115200` is the expected reading on such a boot, not evidence that the
change happened that day. And `--identity` asked before the discovery asks at the
fallback speed: it printed `no $GPTXT reply at 9600` for a module answering 60
sentences every 5 s at 115200, which is why it now runs after the speed is known.

When the module is silent, the fault is not in software, and the way to show that
is to take the port away from every reader. On 2027-01-01, after a reboot that
produced `no reply at any scanned speed` at boot: with `sdrd` and `gpsd` both
stopped, 5 s at each of six speeds counted **0 bytes** on `ttyPS1` -- not garbage,
nothing -- while `pps.-1` in `/proc/interrupts` held at its single
bitstream-reload edge. No serial and no pulse means the module is not running, not
that its line is misframed; framing noise still counts as received bytes, as the
19935 above shows. The uart's own receive path is proved good on this board by the
same bench an hour earlier, which had counted 586901 bytes on that port. So what
remains is the module, its supply and its connector, and the operator's next step
is a meter and a spare module rather than another reboot.

Read the counters with the running binary in mind. `/proc/tty/driver/xuartps`
counts only while some process holds the port open, and the deployed
`Web888_v2026.1227` restarts gpsd whenever it sees no fix, so on that build the
counters advance in bursts and both rx and tx freeze together between restarts.
That looks like a dead module and is not one: a dead module shows tx advancing
while rx stays at zero. The restart logic is gone at HEAD, so a build from this
tree holds the port for its whole life and the counters are continuous.

The boot itself was checked after putting the service into the card's apkovl
(`lbu add` the three paths and `lbu commit`, which is what the image build does):
the service runs, `gps-link[1829]` logs its verdict, and gpsd is started after it
with the rate that file named. That ~20 s is a real boot cost -- in the observed
boot the probe was still scanning while chronyd stepped the system clock, the RTC
having no battery, from a 1970s-era value by 86,176,305 seconds. Which is the
other reason measurement windows have to come from `/proc/uptime`: a window timed
from the wall clock does not merely lose a second of granularity there, it spans a
step of 2.7 years.

Writing target-side serial code by hand has three traps here, all measured on the
receiver. There is no `bash`, `python3` or `socat` on the target and the card is
FAT with no executable bit, so this runs as POSIX `sh /media/mmcblk0p1/...` under
busybox ash. `dd bs=512 count=1` -- `count>1` stays inside the uart until that
many bytes have arrived, so a 4096 byte request is a four second block at 960 B/s.
A read that finds nothing waits the whole VMIN/VTIME, so the read timeout, not the
read count, sets the resolution of a measurement window: at `min 0 time 10` with
the clock checked every four reads a 2 s window measured 4.16 s at 115200 and
1.7 s at 38400, which is how the byte rate stopped meaning the interval it named;
`min 0 time 2` with a clock check on every read measures 2100 ms. Time windows
from `/proc/uptime`, not `date +%s`: one-second granularity turns a 2 s window
into 1 s or 3 s, and at boot the wall clock is not even monotonic.

gpsd 3.25 tells its clients nothing about that speed -- `VERSION` and `DEVICELIST`
arrive, `DEVICE_SET` never does -- so `devconfig_t.baudrate` is unreachable from
the server, and the percentage in the device check has to keep coming from its own
`--gps_baud`.

Stop `sdrd` before holding the port for a link test. The deployed production
binary still contains `/etc/init.d/gpsd restart` in its GPS retry path, so it
restarts the daemon underneath a test whenever no report arrives; that call is
gone from this tree (`5e991b8`), and the replacement backs off and reconnects to
the socket instead.

Build the ARM release on the host and verify the artifact before deployment:

```sh
cmake -S . -B build -DALPINE_ROOT=$HOME/alpine/alpine-root \
    -DCMAKE_TOOLCHAIN_FILE=$PWD/tools/cmake/arm-musl-toolchain.cmake \
    -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
file build/websdr.bin
sha256sum build/websdr.bin
```

The `file` output must identify a 32-bit ARM EABI5 executable using
`/lib/ld-musl-armhf.so.1`, and the build must not execute any target program.

The target has limited storage and `/root` is a RAM disk. Do not retain,
rename, or copy the installed `/root/websdr.bin` as a backup on the board.
Stop the supervised service, remove the installed binary, and upload its
replacement directly:

```sh
ssh root@web-888.local \
  '/etc/init.d/sdrd stop && rm -f /root/websdr.bin'
scp build/websdr.bin root@web-888.local:/root/websdr.bin
ssh root@web-888.local 'chmod 755 /root/websdr.bin'
```

Upload it as `/root/websdr.bin` and run it from there, never over
`/usr/bin/websdr.bin`: on a packaged image that path belongs to
`web888-server`, the next boot rewrites it from the card either way, and
`apk verify` then reports a modified file that no test needs to explain.

Run the private binary in the foreground from a dedicated terminal so startup
and hardware errors remain visible:

```sh
ssh -t root@web-888.local 'cd /root && ./websdr.bin'
```

To stop it from another SSH session, use `kill -TERM $(pidof websdr.bin)`, and
keep that in its own `ssh` invocation. The server catches SIGTERM, drains its
tasks and exits, so the shutdown is visible in the log. The `pkill` forms do not
work on that busybox: `pkill -x websdr.bin` left every process running, and
`pkill -f websdr.bin` matches the remote shell's own command line -- as does the
bracketed `pkill -f '[w]ebsdr.bin'` as soon as another argument in the same
command names the file (`rm -f /root/websdr.bin`). The shell kills itself there
and the rest of the restore -- remove the test binary, start `sdrd` -- never
runs, leaving the service down. `pidof websdr.bin` also lists the
`websdr.drm-*` helper processes, which is the wanted set; check with
`ps | grep websdr` afterwards, because busybox `pgrep -f` misses instances whose
argv the init script rewrote.

Confirm FPGA and peripheral initialization, the expected receiver/waterfall
channel counts, and the HTTP listener. From another terminal, verify `/status`
and exercise the affected behavior through a real browser. For receiver or UI
changes, confirm live sound and waterfall WebSockets, advancing waterfall
data, and the specific modified controls or rendering paths.

For admin settings marked as requiring restart, do not reboot the operating
system during iterative testing. Stop the manually launched `websdr.bin`
process, change the setting in the admin UI, and launch `/root/websdr.bin`
again. This exercises the startup-time configuration path while preserving
SSH and network state.

The uploaded binary is temporary on an image that still ships the loose file:
`/etc/init.d/sdrd` `start_pre()` copies `/media/mmcblk0p1/websdr.bin` into the RAM
disk, so removing the installed binary and starting the service is enough to get
the production build back; no reboot is needed. `cp -u` does not replace a newer
file, so the remove is required. A reboot also discards `/root`; do not describe
the binary as a persistent deployment.

On an image where the receiver is the `web888-server` package (see "Receiver
package, apkovl and boot install") the restore is different, because there is no
loose file for the service to copy: `/etc/init.d/sdrd` has
`command="/usr/bin/websdr.bin"`, so `/etc/init.d/sdrd start` starts the packaged
binary and can never start the one in `/root`. That is the safer side of the
change -- a test build cannot be left running by a `start` -- but it means the
way back to production is the card, not the service:

```sh
ssh root@web-888.local 'mount -o remount,rw /media/mmcblk0p1'
# restore /media/mmcblk0p1/packages/ and web-888.apkovl.tar.gz, then:
ssh root@web-888.local 'sync && mount -o remount,ro /media/mmcblk0p1'
ssh root@web-888.local 'sync; (nohup reboot >/dev/null 2>&1 &)'
```

Then confirm the restore the same way: `sw_version=` on `/status`, and the
checksum of `/usr/bin/websdr.bin` against the `build-arm` artifact the card's
package was made from. A reboot is the only thing that applies it, and it is also
what removes `/root/websdr.bin`; do not describe an upload as a deployment.

Back up both halves of the card before replacing them, because they are the only
copy of production: the apkovl and `packages/`.

```sh
ssh root@web-888.local 'cat /media/mmcblk0p1/web-888.apkovl.tar.gz' \
    > /tmp/bench_backup/web-888.apkovl.tar.gz
```

An update test is the one bench test that changes the card on purpose: an install
writes `packages/web888-server-<version>-rN.apk` and, the first time it runs on a
card, the three `/etc/init.d` services and their runlevel links into the apkovl.
A reboot is part of that test, so the log to read is the service's `UPDATE:`
lines -- including `passed over by <url>:`, which is why a release was not
offered -- rather than a foreground run's. After the reboot, four things say it
worked:

- `/status sw_version=` is the release the panel installed;
- `sha256sum /usr/bin/websdr.bin` equals the `build-arm` artifact the card's
  package was made from;
- `packages/` holds only the installed version, because an update prunes the one
  it replaces;
- `/etc/runlevels/boot/web888-install` and `/etc/runlevels/default/sdrd` are
  links, which is what migrating a card that predates the package has to add.

On the loose-file image the remove belongs at the end of the test, not only at
the start. The upload makes `/root/websdr.bin` newer than the card's copy, so a
stop and start that skip the second remove bring the test build back up: after
stop, remove, upload, foreground run and `sdrd start` on 2027-01-01, `/status`
still reported `sw_version=` of the uploaded build until `/root/websdr.bin` was
deleted again. Confirm the restore by comparing the two checksums, not by the
fact that the service started.

The configuration is not temporary. Every configuration save
(`_cfg_write_file()` in `init/cfg.cpp`, and the proxy registration in
`ui/admin.cpp`) remounts the card read-write through `sd_enable()` and runs
`cp -f /root/config/* /media/mmcblk0p1/config/`, and `start_pre()` copies the
card's configuration back into the RAM disk at every service start. A setting
changed in the admin UI during a test therefore survives a reboot, and so does
any other file that happens to be in `/root/config` when a save happens: a
program that keeps its own files there (`noip2` writes its configuration and
temporary files to `/root/config`) has them copied onto the production image.
`lbu ex` in `start_pre()` restores the Alpine overlay, whose archive on the card
covers `/etc`, not the server configuration, so it does not undo this.

After a test that touched `/root/config`, check both copies before finishing:

```sh
ssh root@web-888.local 'ls -l /root/config /media/mmcblk0p1/config'
```

Remove test files and restore changed settings in the card copy as well, which
needs a read-write remount:

```sh
ssh root@web-888.local 'mount -o remount,rw /media/mmcblk0p1'
# change /media/mmcblk0p1/config, then:
ssh root@web-888.local 'sync && mount -o remount,ro /media/mmcblk0p1'
```

Stop `sdrd` before restoring files so a save cannot overwrite them, then start
it again and check that the settings came back from the card copy.

After testing, stop the foreground process. To continue running the temporary
binary under supervision before a reboot, start `sdrd`:

```sh
ssh root@web-888.local '/etc/init.d/sdrd start'
```

Recheck the remote checksum, service status, process list, and `/status`
version. After any reboot, expect the temporary binary to be gone and verify
that the production version is active. To test the private build again,
repeat the stop, remove, upload, and foreground-run procedure.

If the receiver reboots and its SSH host key changes, stop and independently
verify the new fingerprint. Never disable strict host-key checking or remove
the existing `known_hosts` entry merely to continue a test.

### FPGA bitstream and kernel driver

The Vivado design and the kernel driver live in the parent image repository
(`../web-888`): `verilog/` and `scripts/` for the block design,
`patches/ad8370_driver.c` for the driver, and a `Makefile` that produces
`tmp/<name>.bit`, `zImage.bin` and `boot.bin`. The server consumes the result.

- One design builds two bitstreams: HF (`sdr_receiver_kiwi`, 12 RX channels) and
  VHF (`vhf_sdr_receiver_kiwi`, 13). `zynq/peri.cpp` loads one at server startup
  with `cat /media/mmcblk0p1/websdr_<hf|vhf>.bit > /dev/xdevcfg`, so replacing
  that file on the card and restarting `sdrd` changes the FPGA without a reboot.
  The card copy is what runs after every boot: copy it off and record its sha256
  before replacing it.
- The status block at `0x41000000` begins with a signature word whose `[7:0]` is
  the RX channel count, `[11:8]` the waterfall channel count and `[23:16]` the
  status layout (`0x55` without the RX sample clock anchor, `0x56` with it). The
  driver indexes its channel arrays with the first two, so they must not move.
  New status words are appended at the end, and a reader may only touch the
  anchor words when the layout byte says they are implemented: words beyond the
  implemented block return stale values, not zeros.
- The anchor is HF-only; the VHF build has no room for it and fails placement
  with it. Anything that needs it, TDoA sampling included, is HF-only, and only
  the HF bitstream has to be rebuilt for anchor work (`boot.bin` and
  `tmp/sdr_receiver_kiwi.bit`); `make all` also regenerates the VHF build, which
  takes about as long again and changes no capability.
- `fpga_sample_stamp_available()` in `zynq/peri.cpp` is how the server learns
  this: it reads the layout byte once and stops asking the driver when a driver
  answers `-ENOTTY` for `RX_GET_STAMP`. The sample clock then reports
  `SAMPLE_CLOCK_NO_SUPPORT` instead of a missing PPS edge, which is the
  difference between "connect an antenna" and "this receiver cannot". A new HF
  bitstream on an installed pre-`RX_GET_STAMP` driver is the normal intermediate
  state during a rollout: the FPGA half is live, the timestamps are not.
- `/status` publishes that state as `sample_clock=` and `sample_clock_gps=`,
  each naming the first reason the IQ stream is not on the GPS grid; `locked`
  is the only value that means the timestamps are good. Read those two lines
  before blaming a TDoA problem on the timestamps: `no sample anchor in this
  bitstream or driver` means the card still has the old `websdr_hf.bit` or
  `boot.bin`, while `no anchor` means the 1PPS edge has not arrived. Neither is
  derivable from `gps_good`/`adc_clk`, which only say the ADC clock is GPS
  corrected, and a corrected clock with unstamped samples is exactly the state
  the anchor was added to distinguish. The admin GPS page shows the same two
  strings below the receiver solution table, so the two places cannot disagree.
  A third value, `sample_clock_gps_diff=`, is how far the second a GPS solution
  names is behind the second the receiver's own grid named at the instant that
  solution arrived (negative = the report was already that old when it got here);
  `none` means there was nothing to compare, which is not the same as agreeing.
  It is the only witness that the clock the PPS timestamps come from is at the
  right absolute second, and it is published rather than judged: how much lag to
  accept is the operator's call.
  It is measured when the solution arrives, and that is the whole design. Measured
  when the next PPS edge is read -- which is what it did -- the number also
  carries the age of the solution: a module resolving once a second names second
  N, an edge read at N+1 can only compare against N, and interleaving a sentence
  with that edge makes two whole seconds the best a healthy link can read, so
  -1.000 proved nothing while -5.000 to -6.000 was the 9600-baud port carrying
  91-100 % of its own NMEA load. With the lag as the only term a report delivered
  in the second it names is under a second, and a saturated line is still
  several. The arrival instant is `CLOCK_REALTIME`, which is the same clock the
  kernel timestamps the PPS edges with; the residual and consecutive-second tests
  in `gps/gps_time.h` are what license using it, so the witness is dropped rather
  than published when the grid is not naming seconds, and a number older than
  `GPS_WITNESS_MAX_AGE_S` in `gps/gps.cpp` goes back to `none`.
  `tests/receiver_device_check.js` fails it above two whole seconds, which is
  seconds of lag on any receiver here; the sub-second healthy reading is still
  owed on the bench (TODO.txt T51). The line load on the other side of that
  sentence is measured now ("GNSS line speed"), but every boot since has had a
  module silent enough that a solution never arrived to be timed.
  A receiver with nothing on its antenna still stamps. Decimated by `rx_decim`,
  an input with no signal in it lands under 1 LSB of the int16 the IQ wire
  carries, so every sample is an exact zero; `snr=` and `ant_connected=` in
  `/status` say it (both from `SNR_calc()` in `rx/rx_util.cpp`, which calls a band
  with no peaks "antenna disconnected") and the panel's own reason is
  "the stream is silent" (`tdoa_axis_accept()` in `web/extensions/TDoA/tdoa_stamps.js`).
  That is an RF precondition rather than a timestamp fault, and the stamps in the
  same silent stream still measure the sample rate: that is how
  `tests/receiver_device_check.js` separates "this bench has no signal" from
  "this receiver cannot be sampled".
  A fourth value, `tdoa_ch=`, is what the TDoA service samples by: the number of
  channels the receiver offers, or `-1` for "do not sample me". `iq_stamp_tdoa_channels()`
  in `rx/iq_stamp.h` derives it, and `support/stats.cpp` admits a connection on the
  same call when `iq_stamp_tdoa_ident()` recognizes its `SET ident_user=` name
  (`TDoA_service` for the external sampler, `TDoA-panel` for the browser panel), so
  the offer, the channel limit and the owner's TDoA user count cannot disagree. It is -1 unless the admin `GPS_tstamp` switch is on and both
  sample clock states are `locked`: a receiver that is not stamping must not offer
  channels, because the service cross-correlates the stamps in the IQ packets and
  cannot tell from the packets themselves that they measure nothing.
  `tools/test-native-browser.sh` checks the harness reports `-1`, and
  `tests/receiver_device_check.js` checks the two agree on real hardware.
- TDoA is in the `EXTENSIONS` list (`CMakeLists.txt`), and the measurement is in
  the browser: `web/extensions/TDoA/tdoa_*.js` opens one sound stream per station,
  correlates the GPS stamps and solves for the transmitter. `extensions/TDoA/tdoa.cpp`
  is not a service and must not become one: it answers `SET ext_server_init` with
  this receiver's own position (`gps.sgnLat/sgnLon` under `gps_lock`, plus
  `gps.sats_used`) as plain `lat=`/`lon=` numbers, and says nothing when there is
  no fix, because a station planted at (0, 0) is a place in the Gulf of Guinea that
  drags every fit toward it. The upstream remote-service client and the
  `tdoa.server`/`tdoa.server_url` config are gone; whether a station can be sampled
  at all is decided by the sample clock, which only the HF bitstream carries an
  anchor for, so a receiver that is not stamping publishes `tdoa_ch=-1` and the
  panel refuses it in the receiver's own words. A sampler connection is recognised
  by `iq_stamp_tdoa_ident()` (name beginning `TDoA`: `TDoA_service` for an external
  sampler, `TDoA-panel` for the panel), which is what makes `tdoa_nchans` bind on
  it and makes it count in the owner's TDoA user number.
- The 1PPS the FPGA produces also goes to the kernel PPS subsystem, so
  `/sys/class/pps/pps0/assert` (and `/dev/pps0`, which is gpsd's) holds the last
  edge's time and a per-edge count. That is the second the IQ stamps are named
  from: chrony holds the system clock to the same edge (`refclock PPS`, stratum
  1), and the measured assert times land within ~3 us of the whole second.
  `fpga_pps_edge()` in `zynq/peri.cpp` reads the attribute rather than the device
  because the device has one watcher at a time.
- Do not name a stamp from a gpsd solution's second. It is only as current as the
  serial link that carried it, and on the bench (9600 baud, `$GPGSV` for three
  constellations, 91-100% of the link occupied) the solution time arrived 5.2-6.4
  s late while the PPS timestamps stayed microseconds off the boundary. A leap
  second is the same shape of error from the other side: the table-keyed GPS
  second advances by two across an insertion while the tick grid advances by one.
  `gps/gps_time.h` keeps both facts and `pps_task()` in `gps/gps.cpp` compares
  them: consecutive edges must advance the edge count and the stamped GPS second by
  exactly one each, which is what lets an inserted leap second through (the clock
  repeats a UTC second while the offset advances) and refuses a stepped clock or a
  lost edge.
- `CONFIG_AD8370` is `y`, so a driver change needs a new `boot.bin` on the card
  and a reboot. A bitstream whose channel fields are unchanged still works with
  the installed driver, so the FPGA half can be validated on its own.
- Building the image needs Vivado and Vitis on `PATH`
  (`/opt/Xilinx/Vivado/2023.1/bin`, `/opt/Xilinx/Vitis/2023.1/bin`, and the
  Vitis `gnu/aarch32/lin/gcc-arm-none-eabi/bin` for the FSBL), plus
  `LD_LIBRARY_PATH` pointing at a directory holding `libtinfo.so.5` passed as a
  make argument because the `Makefile` blanks it:

  ```sh
  make LD_LIBRARY_PATH=$HOME/libcompat bit boot.bin
  ```

  When that run fails in the FSBL step after regenerating it, finish it by hand:
  `xsct scripts/fsbl.tcl <name> ps7_cortexa9_0`, then link
  `patches/red_pitaya_fsbl_hooks.c` into `tmp/<name>.fsbl/`, re-apply
  `patches/fsbl.patch` to `fsbl_hooks.c`, and `make -C tmp/<name>.fsbl`.

## Change guidelines

- Follow the existing C/C++ style in the file being changed. The codebase
  generally uses four-space indentation, C-style interfaces, project typedefs
  from `types.h`, and local error/assertion helpers.
- Preserve C++11 compatibility.
- Treat receiver, networking, extension, and shared-memory paths as
  concurrent. Maintain existing locking and avoid introducing blocking work
  into timing-sensitive DSP paths.
- Keep hot-path allocations, copies, logging, and floating-point conversions
  under control; the Cortex-A9 has limited CPU and memory headroom.
- Use fixed-width/project integer types where wire formats, FPGA registers,
  shared memory, or persisted data require an exact layout.
- `kstr_t` is `typedef char kstr_t` (`support/str.h`), so a `kstr_t*` is an
  opaque handle rather than a C string. Pass `kstr_sp(x)` to anything that reads
  the text; passing the handle compiles without a warning and reads the object
  header instead of the characters.
- Check return values for system calls and hardware I/O using the repository's
  established error-reporting patterns. Do not silently continue after device,
  configuration, or asset-generation failures.
- For DSP work, follow `rx/DSP.md`: FFTs go through FFTW3, blockwise vector
  kernels go through the CMSIS sources listed in `CMakeLists.txt`, and do not
  replace a working sample-by-sample kernel without a benchmark on the ARM
  target. Pin the response of any changed kernel in `tests/test_rx_dsp.cpp` or
  a matching CTest case.
- When adding an extension, update the `EXTENSIONS` list in `CMakeLists.txt`
  and add matching browser assets under `web/extensions/` when required.
- An entry in `EXTENSIONS` also makes `admin.html` load
  `web/extensions/<name>/<name>.js` and `.css` and then call `<name>_config_html()`
  (`extint_list_js()` and `extint_load_extension_configs()` in `extensions/ext.cpp`).
  An extension that defines no `<name>_config_html()` gives its owner no section for
  it: neither the "User enabled?" switch `ext_config_html()` adds nor any setting its
  server side reads. `w3_call()` ignores a missing function, so this fails silently.
  Keep the configuration prefix the extension name lowercased: the extension menu
  looks up `<name>.enable` by that spelling (`extint_select_menu()` in
  `web/extensions/ext.js`).
- When changing web assets, rebuild so the minified copies and embedded
  `edata_*.cpp` inputs are regenerated; never edit generated copies in
  `build/htdoc/`.
- When CSS or JavaScript code is changed, run the complete native browser
  smoke test with `npm run test:native-browser` before committing the change.
- Do not modify vendored or submodule code unless the task specifically
  requires it. Keep such changes isolated from first-party changes.
- When a submodule change is required, push it to that repository's remote
  before committing the superproject pointer. CI checks submodules out from
  their remotes, and a gitlink that only exists locally fails the run during
  checkout. `git submodule status --recursive` matches the remote only after
  the push.
- A new warning in first-party code stops the build. Fix it; do not add a
  `-Wno-*` entry to `KIWI_DEFERRED_WARNINGS` unless the fix is recorded as an
  item in `TODO-warnings.md`.
- Cover the behavior you change, and write enough of it to be useful: a fix for
  a latent defect needs a test that fails before the fix and passes after it.
  Exercise the rejection and error paths a fix introduces (bad input, short or
  wrong-format payloads, missing authorization), not only the successful case,
  and keep the assertions on observable results such as returned status or
  written files rather than on log text.
- Pick the cheapest layer that can observe the behavior: a Node `vm` test for
  client-side logic and ordering, a CTest C/C++ test for DSP and pure
  functions, a native-harness browser test for client/server protocol paths
  such as the admin WebSocket and the admin AJAX uploads, and the receiver
  itself for FPGA, ADC, PPS and real receiver concurrency.
  Where the behavior is an algorithm with an outside reference, score it against
  that reference's own data rather than only against fixtures built here:
  `tests/test_tdoa_reference_iq.js` is what would notice a correlation change
  that every in-repo fixture still likes.
- Register new tests with CTest in `tests/CMakeLists.txt`, and add the ones that
  need a browser or the harness to `npm test` so CI runs them. A check that
  needs the physical receiver cannot run in CI, so state the device check and
  its result in the change description instead of assuming it.
- Restore state a test changes: put back configuration files it replaced and
  delete files it wrote, both under `build*/config` and in `/root/config` on the
  receiver.
- Do not commit binaries, debug symbols, generated configuration, downloaded
  schedules, or other contents of `build/`.

## Runtime and deployment

The build output is deployed to the target filesystem/TF card as
`websdr.bin`, together with the expected configuration, sample data, FPGA
bitstreams, kernel driver, and compatible shared libraries. Do not claim a
change is device-ready based only on successful compilation: verify startup,
receiver operation, web access, and the affected extension or hardware path on
the Zynq-7010 Alpine target.
