# DSP kernels in the receiver

This receiver runs on a Cortex-A9 with no headroom for redundant math. Several
DSP libraries are already in the tree, and the same operation (an FFT, a
dot product, a FIR step) has historically been implemented three ways. This
file records which one to use so the choice does not have to be re-argued, and
lists every place that deliberately breaks the rule together with the
measurement that justifies it.

## Policy

- **Transforms go through FFTW3 (`libfftw3f`).** Do not add a hand-rolled
  FFT/DFT to first-party code. FFTW picks a codelet for the exact length on
  the target CPU, is already linked into the server, and is thread-safe for
  planning because `main.cpp` calls `fftwf_make_planner_thread_safe()`.
  Allocate transform buffers with `fftwf_alloc_complex()`/`fftwf_alloc_real()`
  so FFTW gets the alignment it wants, and create plans once at init rather
  than per block.
- **Blockwise vector kernels go through the CMSIS-DSP sources in `rx/CMSIS`**
  (`arm_dot_prod_f32`, `arm_fir_f32`, `arm_power_f32`, `arm_var_f32`,
  `arm_add_f32`, `arm_mult_f32`, `arm_negate_f32`, `arm_pid_f32`). They are
  the ARM-optimised form of "loop over a contiguous float array", which is
  what the DSP paths mostly do.
- **Do not convert a working kernel to a library call without a benchmark on
  the target.** A library call is only a win when the data is already in the
  layout the kernel expects and when the block is long enough to amortise the
  call. See the exceptions below.
- **Every DSP change needs a response test, not just a compile.** Use
  `tests/test_rx_dsp.cpp` and `tests/test_nr_spectral.cpp` as the pattern:
  feed a known stimulus, assert on gain/energy, and pin exact output sums for
  code whose numeric behaviour is load-bearing.

## FFT inventory

All transforms in first-party code now use FFTW3:

| Site | Use |
| --- | --- |
| `rx/rx_waterfall.cpp` | waterfall DFT, one plan in shared memory |
| `rx/CuteSDR/fastfir.cpp` | overlap-save convolver (3 plans per instance) |
| `rx/Teensy/NR_spectral.cpp` | spectral denoiser forward/inverse, one plan pair per channel |
| `rx/super_nr`, `rx/fldigi/rsid` | extension/local decoder transforms |
| `extensions/wspr`, `SSTV`, `FT8`, `CW_skimmer`, `DRM` | decoder transforms |

`rx/CMSIS` no longer carries the CMSIS FFT (`arm_cfft_f32`,
`arm_cfft_radix8_f32`, `arm_bitreversal2`, `arm_common_tables`,
`arm_const_structs`); those ~72k lines were unused once NR_spectral moved to
FFTW. `externals/dumphfdl` is a submodule and keeps its own FFT; leave it alone.

`rx/CuteSDR/datatypes.h` selects the double-precision FFTW API only when
`USE_DOUBLE_PRECISION` is defined (it is not). The production build is
single-precision, so all of the `MFFTW_*` macros expand to the `fftwf_*` API.

## CMSIS inventory

`CMakeLists.txt` names the compiled CMSIS sources explicitly, grouped by the
caller. The live users are:

- `zynq/peri.cpp` — `arm_pid_f32` for the ADC clock/PPS loop.
- `rx/wdsp/ANR.cpp` — `arm_dot_prod_f32`, `arm_power_f32` in the adaptive
  noise reducer.
- `rx/Teensy/NB_Wild.cpp` — `arm_fir_f32`, `arm_dot_prod_f32`, `arm_var_f32`,
  `arm_power_f32`, `arm_negate_f32`, `arm_mult_f32`, `arm_add_f32` in the
  impulse-noise blanker.

`arm_scale_f32.cpp`, `arm_lms_norm_f32.cpp` and `arm_lms_norm_init_f32.cpp`
are vendored but not compiled and have no callers; add them to the list in
`CMakeLists.txt` only when something actually uses them.

## Sample-by-sample kernels

`rx/CuteSDR/fir.cpp` (`CFir`), `rx/CuteSDR/iir.cpp` (`CIir`) and
`rx/kiwi/lms.cpp` (`CLMS`) are the CuteSDR classes that step the audio path one
sample at a time. They stay as they are:

- `CFir` is already laid out for SIMD. `m_Coef[]` is a doubled
  (`MAX_NUMCOEF * 2`) coefficient array and `m_State` is a rotating index, so
  the inner loop reads one contiguous window; GCC auto-vectorises it with
  `-mvectorize-with-neon-quad`. `arm_fir_f32` needs the delay line to be a
  single shifting `pState` buffer and float in/out, which would cost a
  per-block `memmove` and conversions on the `TYPEMONO16` paths.
- `CFir` int16 output is a plain `(TYPEMONO16) acc` cast: it truncates and
  wraps rather than saturating. `tests/test_rx_dsp.cpp` pins this so nobody
  "fixes" it silently.
- `CIir` is only reached from the AM/SSB de-emphasis path, and the one call
  site (`m_deemp_Biquad` in `rx/rx_sound_cmd.cpp`) sits inside the commented
  out `TEST_AM_SSB_BIQUAD` block (`rx/rx_sound_cmd.cpp`). The biquad response is
  pinned in the test so the dead path cannot rot into a live one unnoticed.
- `CLMS` keeps a circular `m_dline` with `INC()`/`DEC()` pointer walking, so
  its dot product cannot be expressed as a single `arm_dot_prod_f32` call
  without splitting it or copying into a scratch buffer.

## Deliberate exceptions

- `extensions/ALE_2G/decode_ff_impl.cpp` — sliding Goertzel DFTs over a short
  tone, not a transform. Measured on x86 with `-O3 -march=native`, a 64-point
  FFTW plan costs about 137 ns per sample against 17-34 ns for the sliding DFT
  (4-8x slower). The code used to build an FFTW plan that was never executed,
  and that has been removed. The ALE code needs ARM confirmation before any
  further change.
- `support/simd.cpp` — hand-written NEON for FFT-sized complex arrays. These
  are elementwise operations on FFTW buffers, not a transform, and the CMSIS
  NEON paths only compile on ARM builds (`ARM_MATH_NEON`), so switching them
  would regress the host build. Needs an ARM benchmark before it changes.

## Tests

- `tests/test_rx_dsp.cpp` — CFir lowpass/de-emphasis table design, the
  real/int16/complex `ProcessFilter` overloads, coefficient-impulse identity,
  int16 wrap behavior, the biquad de-emphasis shape, and CLMS autonotch
  convergence and denoise energy.
- `tests/test_nr_spectral.cpp` — the FFTW-based spectral denoiser: transform
  round trip, the `1/N` inverse scaling, band edits and reconstruction.

Both are registered in CTest by `tests/CMakeLists.txt`. They build in a host build by
default and in an ARM build with `-DKIWI_TESTS=ON`; run them with
`ctest --test-dir <build> -E "native_"`.
