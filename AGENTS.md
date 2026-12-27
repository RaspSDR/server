# AGENTS.md

## Scope

This file applies to the entire repository.

Web-888 Server is a C/C++ WebSDR server derived from KiwiSDR. The production
target is the Xilinx Zynq-7010 SoC running 32-bit ARMv7 Alpine Linux with musl.
Treat ARM/Alpine behavior as authoritative.

## Target constraints

- Build production artifacts for ARMv7-A hard-float, Cortex-A9, and NEON.
- Build the ARM target on the host with clang and `tools/cmake/
  arm-musl-toolchain.cmake`; that needs no qemu. Building inside the Alpine
  chroot is the alternative and uses Alpine GCC. `-fsingle-precision-constant`
  and `-mvectorize-with-neon-quad` are GCC-only, so state which build produced a
  `websdr.bin` before deploying it or comparing behaviour.
- The post-build `objcopy` and `strip` processing needs GNU binutils for the
  target. In a cross build they come from `binutils-arm-linux-gnueabihf` on the
  host; the copies inside the Alpine root are ARM programs.
- Build and link in an Alpine ARM environment. Do not assume glibc behavior or
  validate a release only on x86.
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
- `unix_env/kiwi.config/`: configuration templates and sample data copied into
  the build output.
- `pkgs/`: bundled third-party code; avoid broad cleanup or style-only edits.
- `externals/dumphfdl/`: HFDL submodule and external CMake build.
- `tests/`: standalone C/C++, corpus-scored and JavaScript tests registered with
  CTest by `tests/CMakeLists.txt`. They compile receiver or extension sources
  directly instead of linking `websdr.bin`, so they also run in an ARM build
  configured with `-DKIWI_TESTS=ON`. The browser-harness tests
  (`native_mqtt`, `native_update`) need `NATIVE_HARNESS=ON`.
  `tests/native_browser_smoke.js` drives the native server through a real
  headless browser.
- `tools/`: scripts for creating and entering the QEMU-backed Alpine ARM
  chroot. `tools/test-native-browser.sh` builds and runs the native browser
  harness. `tools/cmake/arm-musl-toolchain.cmake` cross-compiles the ARM target
  on the host without qemu.
- `build/`: generated output. Never hand-edit or commit generated files from
  this directory.

## Build environment

Initialize submodules before the first build:

```sh
git submodule update --init --recursive
```

The development setup is an Alpine ARMv7 root filesystem, used either as a
chroot executed through `qemu-arm-static` or, for the default ARM build, as the
sysroot of the host cross-compile described under "Host cross-compile". The
chroot is only needed to run ARM programs or to build with Alpine GCC.
`tools/setup.sh` creates the Alpine root and installs the required packages;
`tools/run.sh` bind-mounts related trees and enters the chroot. These scripts
require root privileges and should be reviewed before running because they
create mounts and modify a chroot.

Core Alpine build dependencies include GCC/G++, CMake, make, pkgconf,
musl-dev, linux-headers, FFTW, zlib, GPSD, libunwind, SQLite, libconfig,
libcurl, OpenSSL, FDK-AAC development files, Perl, and `minify`. HFDL also
uses autotools and builds external dependencies.

Do not leave a second copy of, or a bind mount of, this checkout inside the tree
(for example a chroot mountpoint such as `alpine-root/root/ZynqSDR` under the
source root). CMake globs first-party sources recursively, so a duplicate
`main.cpp` makes the link fail with multiple definitions.

### Host cross-compile

`tools/cmake/arm-musl-toolchain.cmake` builds the same ARM/musl target without a
chroot: the host clang generates the code, host binutils link it, and every
header, library and crt object is taken from the Alpine ARM root. No target
binary is executed by the build, so qemu is not involved in compiling.

```sh
sudo apt install clang binutils-arm-linux-gnueabihf
cmake -S . -B build-arm \
    -DALPINE_ROOT=$HOME/alpine/alpine-root \
    -DCMAKE_TOOLCHAIN_FILE=$PWD/tools/cmake/arm-musl-toolchain.cmake \
    -DCMAKE_BUILD_TYPE=Release -DENABLE_HDFL=ON -DKIWI_TESTS=ON
cmake --build build-arm --parallel
```

`ALPINE_ROOT` may also be given as an environment variable, and the toolchain
fails if the root does not look like an Alpine ARM hard-float one. The linker and
binutils must be host programs: the ones inside the Alpine root are ARM binaries,
which would put qemu back into the build. `externals/dumphfdl` passes its
ExternalProject children (`liquid-dsp`, `libacars`) the same toolchain, so HFDL
cross-compiles too.

`-fsingle-precision-constant` and `-mvectorize-with-neon-quad` are GCC-only and
are applied only when the compiler is GNU, so a chroot build and a cross build
are not the same code generator. The cross build is what produces the
`websdr.bin` used for deployment testing here; use the chroot build when a
GCC-generated binary is specifically required. Run the ARM unit tests with:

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

The same commands work inside the Alpine ARMv7 chroot if the
`-DALPINE_ROOT=`/`-DCMAKE_TOOLCHAIN_FILE=` options are left out.

For a faster build when HFDL is unrelated to the change:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DENABLE_HDFL=OFF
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

Run the complete native build and browser smoke test:

```sh
npm run test:native-browser
```

The script uses all CPUs reported by `nproc`, starts `websdr.bin`, checks the
`/status` endpoint, and launches headless Chromium. The browser test requires
the sound and waterfall WebSockets to reach the open state and verifies that
received fake data advances the waterfall canvas.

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
loopback release API and generated ZIP packages. They cover channel selection,
manual and automatic update policies, cached packages, retry/resume and mirror
fallback, invalid metadata and archives, configuration preservation, and reboot
request ordering. The suite also runs through CTest during the complete native
browser test. It restores the admin configuration and removes its temporary
installation directory.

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
under ARM/musl; the `-E` filter drops the two tests that need the native
harness:

```sh
ctest --test-dir build -E "native_"
```

For the standalone JavaScript tests that need no build (they are also
registered with CTest when the tests are enabled):

```sh
npm run test:js
```

Hardware-sensitive changes require testing on a Zynq-7010 device with the
matching kernel driver and FPGA bitstream. QEMU or x86 builds cannot validate
FPGA loading, `/dev/zynqsdr` I/O, PPS timing, ADC clock tuning, real-time DSP,
or receiver concurrency. A successful native browser-harness run is not
production or device validation.

### WEB-888 hardware validation

The development receiver is reachable as `root@web-888.local`. Check that no
users are connected before interrupting the production service:

```sh
curl -fsS http://web-888.local:8073/status
```

Build the ARM release using the host Alpine environment, then verify the
artifact before deployment:

```sh
sudo ~/alpine/build
file build/websdr.bin
sha256sum build/websdr.bin
```

The build script writes the target binary to `build/websdr.bin` in this
checkout. The equivalent without entering the chroot, and without running any
target program, is the host cross-compile into the same directory:

```sh
cmake -S . -B build -DALPINE_ROOT=$HOME/alpine/alpine-root \
    -DCMAKE_TOOLCHAIN_FILE=$PWD/tools/cmake/arm-musl-toolchain.cmake \
    -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
```

The `file` output must identify a 32-bit ARM EABI5 executable using
`/lib/ld-musl-armhf.so.1`. Record which of the two builds produced the binary;
the chroot build uses GCC and applies the GCC-only flags listed above.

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

Run the private binary in the foreground from a dedicated terminal so startup
and hardware errors remain visible:

```sh
ssh -t root@web-888.local 'cd /root && ./websdr.bin'
```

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

The uploaded binary is temporary. It remains available only until the receiver
reboots, at which point the RAM-disk contents are discarded and the normal
production image repopulates `/root`. Do not describe this procedure as a
persistent deployment.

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
- When changing web assets, rebuild so the minified copies and embedded
  `edata_*.cpp` inputs are regenerated; never edit generated copies in
  `build/htdoc/`.
- When CSS or JavaScript code is changed, run the complete native browser
  smoke test with `npm run test:native-browser` before committing the change.
- Do not modify vendored or submodule code unless the task specifically
  requires it. Keep such changes isolated from first-party changes.
- Do not commit binaries, debug symbols, generated configuration, downloaded
  schedules, or other contents of `build/`.

## Runtime and deployment

The build output is deployed to the target filesystem/TF card as
`websdr.bin`, together with the expected configuration, sample data, FPGA
bitstreams, kernel driver, and compatible shared libraries. Do not claim a
change is device-ready based only on successful compilation: verify startup,
receiver operation, web access, and the affected extension or hardware path on
the Zynq-7010 Alpine target.
