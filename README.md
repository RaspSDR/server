# Web-888 Web Server Code

This code is forked from KiwiSDR project.

## The notable changes:

1. Use Linux Kernel Driver to interactive with hardware. No strict timing requirement on code.
1. Use Linux Pthread scheduler to replace userland task scheduler. Add lock protection in many code paths, which was assumed running in single core.
1. Use native thread instead of process for most blocking opertaions.
1. Use hardware GPS instead of Software Defined GPS receiver
1. Use PPS signal to tune ADC clock.
1. Disable ToDA extention for now
1. Use CMake as build system instead of Makefile. The ARM binary is cross compiled
   on the host with clang against the Alpine root as a sysroot, so no target code
   runs during a build and no qemu is needed to build. The host (x86) build also
   uses clang.

## Build the ARM target

The ARM binary is built on an x86-64 Linux host (tested on Debian). Nothing from
the target is executed by the build: clang generates the ARM code, the host
binutils link it, and the headers, libraries and startup objects come from an
Alpine ARMv7 musl root used as a sysroot.

1. Host packages

```
# sudo apt install clang cmake make binutils-arm-linux-gnueabihf minify
```

2. The Alpine ARM root, fetched by the host `apk-tools` into a directory tree

```
# tools/alpine-sysroot.sh $HOME/alpine/alpine-root
```

Re-running it after changing `tools/alpine-sysroot.sh`'s package list just
installs the difference. `alpine_url` and `alpine_release` select another mirror
or Alpine release.

3. Configure and build

```
# git submodule update --init --recursive
# cmake -S . -B build \
    -DALPINE_ROOT=$HOME/alpine/alpine-root \
    -DCMAKE_TOOLCHAIN_FILE=$PWD/tools/cmake/arm-musl-toolchain.cmake \
    -DCMAKE_BUILD_TYPE=Release
# cmake --build build --parallel
```

`build/websdr.bin` is a 32-bit ARM EABI5 PIE that uses
`/lib/ld-musl-armhf.so.1`, and the HFDL children (`liquid-dsp`, `libacars`,
`libfec`) are compiled for ARM too. `ENABLE_HDFL` defaults to ON; turn it off for
a faster build when HFDL is unrelated to the change.

The host (x86) build uses clang by default as well, so both build paths run the
same compiler. Pass `CC=...`, `-DCMAKE_C_COMPILER=...`, or a
`-DCMAKE_TOOLCHAIN_FILE=` to choose differently.

`-mvectorize-with-neon-quad` is a GCC option with no clang equivalent, so it is
applied only to a GCC build. `-fsingle-precision-constant` is deliberately not
used: it gives every unsuffixed decimal literal the type `float`, so a constant
needing more than 24 bits of mantissa is wrong before the code using it runs, and
clang ignores the option anyway. Write `1.5f` where single precision is wanted.
Record which compiler produced a `websdr.bin` before deploying it or comparing
receiver behaviour.

4. Unit tests for ARM

Add `-DKIWI_TESTS=ON` to build the unit tests for the target as well. They are
ARM programs, so running them on the host does need qemu; the loader prefix lets
the registered binfmt handler find musl:

```
QEMU_LD_PREFIX=$HOME/alpine/alpine-root ctest --test-dir build -E "native_"
```

Or run them on a receiver.

5. Deploy

The programs the receiver runs are one apk package, so a deployment replaces the
package rather than copying binaries around:

```
packaging/build-apk.sh --build build-arm --out /tmp/apk --arch armv7 --revision 0
```

Put `/tmp/apk/web888-server-<version>-r0.apk` in `packages/` in the root of the TF
card and reboot: the boot installs it, and `/root` is a RAM disk, so nothing has to
be copied there. `packaging/build-apk.sh` packs `websdr.bin`, `acarsdec` (built
when `ENABLE_ACARS=ON`; the server feeds it raw 12 kHz mono PCM, and the bundled
frontend links directly to the acarsdec decoder core so it needs no SDR or
audio-file libraries), `dumphfdl`, `gps-link-config.sh`, `libfdk-aac.so.2` and
`libliquid.so`. The AIS decoder is built into `websdr.bin`; no separate AIS
executable is installed. The extension receives one selected NFM channel:
AIS 1 at 161.975 MHz or AIS 2 at 162.025 MHz.
The package also carries the complete static web root and the nginx template
and renderer under `/usr/share/web888-nginx`; it declares nginx as a dependency.

A card built by an older image does not install packages by itself: it has no
`/etc/init.d/web888-install`, and a server that predates this packaging has no
code to write one: it only accepts a whole-card image. Such a receiver is moved to
this layout by flashing an image from `../web-888`, which carries that service in
its apkovl, or by an intermediate release that is still a card image. Once the
running server does have this code, its update writes any missing service from the
copy compiled into it before it puts the package on the card. Either way the old
loose `/media/mmcblk0p1/websdr.bin` is then just unused space.

6. Happy hack

## Native browser harness

The native harness builds the server for the current Linux host, replaces the
Zynq hardware interface with deterministic fake receiver and waterfall data,
and opens the UI in headless Chromium.

Install the browser test dependency and Chromium once:

```sh
npm install
npx playwright install chromium
```

`npm test` then runs the JavaScript extension tests and the native browser
harness, which builds the harness, runs CTest and drives the UI in Chromium.

Run the complete build and browser smoke test:

```sh
npm run test:native-browser
```

The native build runs its CTest regressions before opening Chromium. These
include a dependency-free JavaScript MQTT broker that verifies the server's
credentials, client ID, topics, QoS, and JSON payloads for startup and status
publications. Run all JavaScript and native browser regressions with:

```sh
npm run test:regression
```

GitHub Actions runs two verification jobs on every push and pull request. One
runs the native host regressions, while a separate job performs a non-harness
Release build that compiles and links the production Zynq source path. The
latter is still an x86 compile check and does not replace validation on Zynq
hardware.

Set `WEBSDR_HARNESS_PORT` to use a port other than 8073. The native harness
does not start GPS, update, registration, LED, or other target-only services.
DRM is excluded because its decoder processes depend on the target FDK-AAC
runtime.

## Modern web UI

The browser UI uses a compatibility-first design system layered over the
existing `w3_*` helpers. The implementation is intentionally framework-free so
the receiver, admin interface, and extensions keep their existing callback,
WebSocket, canvas, and embedded-asset behavior.

- `web/kiwi/modern_ui.css` defines semantic design tokens and the shared
  receiver, admin, extension, control, focus, and responsive styles.
- `web/kiwi/modern_ui.js` applies and persists the selected color theme.
- `web/kiwi/w3_util.js` emits stable `ui-*` component hooks while retaining the
  legacy W3.CSS classes used by existing callers and external extensions.
- `web/web.cpp` and `CMakeLists.txt` must both include any new UI asset so
  development loading and release embedding stay consistent.

The built-in modern themes are **Midnight** (default), **Ember**, and
**Cloud**. **Classic** retains the legacy layout and palette.
They override semantic tokens through `data-ui-theme` on the document root.
Each uses neutral surfaces, one primary accent, and semantic status colors
instead of the legacy per-control rainbow palette. New themes should change
tokens instead of adding theme-specific component markup. Spectrum and
waterfall colormaps remain independent from the application theme.

When changing the UI:

1. Preserve existing element IDs, callback signatures, panel metadata, and
   canvas sizing behavior.
2. Prefer shared `ui-*` hooks or semantic tokens over page-specific color
   overrides.
3. Keep keyboard focus visible and respect `prefers-reduced-motion`.
4. Run `npm run test:native-browser`. The smoke test checks all themes plus
   desktop, tablet, phone portrait, and phone landscape receiver layouts, and
   desktop/tablet/phone admin layouts.
