// The arithmetic a browser does when it works out where a transmitter is from the
// arrival differences at several receivers (web/extensions/TDoA/tdoa_dsp.js).
// Nothing in that file touches a socket, the DOM or a timer, so the whole
// computation runs here with synthesized streams whose delay is known exactly.
//
// Four properties decide whether a TDoA fix is real, and all four are invisible
// in the output -- a wrong sign, a quantized lag, a peak picked out of noise or a
// station dropped from the fit still produces a plausible-looking map point:
//
// * sign and sub-sample size of a delay: at 12 kHz complex, one sample is 83 us,
//   i.e. 25 km of path, so a correlation that only found whole-sample lags could
//   not locate anything;
// * what the search range does when the two receivers' GPS stamps disagree: the
//   peak is only looked for near the offset the stamps imply, and outside it the
//   answer must be "nothing", not the largest noise fluctuation;
// * that an unstamped block contributes no lag rather than a guessed one;
// * that a station whose clock is off makes chi2/ndf blow up instead of being
//   averaged into a confident wrong position;
// * that the lag does not depend on where the two streams' arrays happen to
//   start: the reference pairs them by index, which is only equivalent once both
//   have been cut to the same interval.
//
// The bounds below are measured, not invented, and are stated where they are.
// They are deliberately looser than the noise-free analytic bound in the first
// case, because a single realization of white noise fluctuates; the tight case is
// the band-limited one, which is what an actual emission looks like.
const assert = require('assert');
const fs = require('fs');
const vm = require('vm');

function load_dsp() {
    const context = { console, Math, Float64Array, Float32Array, Array, Number, JSON };
    vm.createContext(context);
    vm.runInContext(fs.readFileSync('web/extensions/TDoA/tdoa_dsp.js', 'utf8'), context,
        { filename: 'tdoa_dsp.js' });
    return context;
}

const dsp = load_dsp();
// the tunables live on the module's own object, not on the vm global: reading
// CFG.C_M_PER_S is undefined and quietly turns every expected lag into NaN
const CFG = dsp.tdoa_dsp;
const FS = 12000;                              // the IQ rate of every Kiwi receiver
const mean = v => v.reduce((a, b) => a + b, 0) / v.length;

// mulberry32, a deterministic 32-bit generator. Deterministic matters (a measured
// bound means nothing if the runs differ), and `s * 1103515245` would not: with a
// 31-bit state that product reaches 2.4e18, past the 2^53 a JS double represents
// exactly, so the low bits the modulus needs are already gone and the "noise"
// comes out correlated with itself. A 1024-sample window of that has a
// correlation background of 0.66 instead of 0.03, which is enough to make every
// threshold in this file measure the generator instead of the estimator.
function rng(seed) {
    let s = seed >>> 0;
    return () => {
        s = (s + 0x6d2b79f5) >>> 0;
        let t = s;
        t = Math.imul(t ^ (t >>> 15), t | 1);
        t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
        return ((t ^ (t >>> 14)) >>> 0) / 4294967296 * 2 - 1;
    };
}

// windowed-sinc FIR, `cut` cycles/sample (0.5 = full band), applied to white
// complex noise. K taps, group delay (K-1)/2, which cancels in the delay below.
function fir(n, cut, K, rand) {
    const c = (K - 1) / 2, h = new Float64Array(K);
    let sum = 0;
    for (let k = 0; k < K; k++) {
        const x = k - c;
        h[k] = (Math.abs(x) < 1e-12 ? 2 * cut : Math.sin(2 * Math.PI * cut * x) / (Math.PI * x)) *
               (0.5 - 0.5 * Math.cos(2 * Math.PI * (k + 0.5) / K));
        sum += h[k];
    }
    for (let k = 0; k < K; k++) h[k] /= sum;
    // one white noise realization, filtered once: both streams must be the same
    // signal heard at different times, not two independent smoothings
    const wre = new Float64Array(n), wim = new Float64Array(n);
    for (let i = 0; i < n; i++) { wre[i] = rand(); wim[i] = rand(); }
    const re = new Float64Array(n), im = new Float64Array(n);
    for (let i = 0; i < n; i++) {
        let ar = 0, ai = 0;
        for (let k = 0; k < K; k++) {
            const j = i - (k - c);
            if (j < 0 || j >= n) continue;
            ar += h[k] * wre[j]; ai += h[k] * wim[j];
        }
        re[i] = ar; im[i] = ai;
    }
    return { re, im };
}

// A near-CW emission: one carrier plus a little noise. DCF77, the signal the
// reference's recorded iq/*.wav files are, is exactly this kind of thing inside a
// 12 kHz IQ stream, and it behaves completely differently from white noise: the
// correlation stays near its peak value at every lag in the +-20 ms search range,
// which is what makes the peak-to-background ratio useless as a default gate.
function tone(n, f0, noise, rand) {
    const re = new Float64Array(n), im = new Float64Array(n);
    for (let i = 0; i < n; i++) {
        re[i] = Math.cos(2 * Math.PI * f0 * i / FS) + noise * rand();
        im[i] = Math.sin(2 * Math.PI * f0 * i / FS) + noise * rand();
    }
    return { re, im };
}

// Same signal heard `delay_samples` late. y[i] = sum_k h[k] x[i-d_int-(k-c)] with
// h[k] = sinc(frac-(k-c)) windowed, whose effective shift is exactly d_int+frac,
// so the correlation peak tdoa_pair_lags has to find sits at that lag.
function delayed(src, delay_samples) {
    const n = src.re.length, K = 65, c = (K - 1) / 2;
    const d_int = Math.floor(delay_samples), frac = delay_samples - d_int;
    const h = new Float64Array(K);
    let sum = 0;
    for (let k = 0; k < K; k++) {
        const x = frac - (k - c);
        h[k] = (Math.abs(x) < 1e-12 ? 1 : Math.sin(Math.PI * x) / (Math.PI * x)) *
               (0.5 - 0.5 * Math.cos(2 * Math.PI * (k + 0.5) / K));
        sum += h[k];
    }
    for (let k = 0; k < K; k++) h[k] /= sum;
    const re = new Float64Array(n), im = new Float64Array(n);
    for (let i = 0; i < n; i++) {
        let ar = 0, ai = 0;
        for (let k = 0; k < K; k++) {
            const j = i - d_int - (k - c);
            if (j < 0 || j >= n) continue;
            ar += h[k] * src.re[j]; ai += h[k] * src.im[j];
        }
        re[i] = ar; im[i] = ai;
    }
    return { re, im };
}

// a stream with an absolute time axis, as tdoa_time_axis() builds one from the
// per-block GPS stamps
function stream(re, im, stamp_sec) {
    const n = re.length, t = new Float64Array(n);
    for (let i = 0; i < n; i++) t[i] = stamp_sec + i / FS;
    return { re, im, fs: FS, t };
}

// pair the late-heard version against the original; returns lag_s in samples
function pair_lag_samples(late, early, opts) {
    const res = dsp.tdoa_pair_lags(late, early, Object.assign({ win_samples: 1024, range_s: 0.020 }, opts));
    return { res, samples: mean(res.lag_s.map(v => v * FS)), n: res.lag_s.length };
}

// ---- the FFT is the transform the comment says it is ----
{
    const n = 256, re = new Float64Array(n), im = new Float64Array(n);
    re[10] = 1;                                     // an impulse: flat spectrum
    dsp.tdoa_fft(re, im, false);
    for (let i = 0; i < 256; i++)
        assert.ok(Math.abs(Math.hypot(re[i], im[i]) - 1) < 1e-9, `FFT of an impulse is flat at bin ${i}`);
    dsp.tdoa_fft(re, im, true);
    for (let i = 0; i < 256; i++)
        assert.ok(Math.abs(re[i] - (i === 10 ? 1 : 0)) < 1e-9 && Math.abs(im[i]) < 1e-9, `inverse FFT at ${i}`);

    // a known pair of tones, forward then back
    const a = new Float64Array(64), b = new Float64Array(64);
    for (let i = 0; i < 64; i++) { a[i] = Math.cos(2 * Math.PI * 3 * i / 64); b[i] = Math.sin(2 * Math.PI * 7 * i / 64); }
    const orig_a = a.slice(), orig_b = b.slice();
    dsp.tdoa_fft(a, b, false);
    dsp.tdoa_fft(a, b, true);
    for (let i = 0; i < 64; i++) {
        assert.ok(Math.abs(a[i] - orig_a[i]) < 1e-9 && Math.abs(b[i] - orig_b[i]) < 1e-9, `round trip at ${i}`);
    }
    for (let i = 0; i < 64; i++) assert.ok(Math.abs(a[i] - Math.cos(2 * Math.PI * 3 * i / 64)) < 1e-9, `tone 3 at ${i}`);

    assert.throws(() => dsp.tdoa_fft(new Float64Array(6), new Float64Array(6), false), /power of two/);
    assert.throws(() => dsp.tdoa_fft(new Float64Array(1), new Float64Array(1), false), /power of two/);
}

// ---- the sub-sample estimator, on a noise-free peak ----
// For white noise delayed by a fraction of a sample, the expected correlation at
// integer lag j is sinc(frac-j), so this feeds the fit that exact shape and
// measures what a least-squares quadratic through five points of a sinc is worth.
// Measured over frac in [-0.5,0.5): worst case 0.22 samples, and the value at
// frac = +-0.5 is meaningless because |sinc| is tied at three consecutive lags
// there. That is the limit of the reference's pol2fit estimator, not of the code
// around it, and it is pinned here so a change of fit or fit width that makes it
// worse is caught instead of quietly accepted.
{
    const sinc = x => Math.abs(x) < 1e-12 ? 1 : Math.sin(Math.PI * x) / (Math.PI * x);
    let worst = 0, worst_frac = 0;
    for (let frac = -0.45; frac <= 0.45; frac += 0.05) {
        const y = [-2, -1, 0, 1, 2].map(j => Math.abs(sinc(frac - j)));
        const v = dsp.tdoa_parabola_vertex(y);
        if (Math.abs(v.offset - frac) > worst) { worst = Math.abs(v.offset - frac); worst_frac = frac; }
    }
    console.log(`pol2fit on a sinc peak: worst bias ${worst.toFixed(4)} samples (at frac ${worst_frac})`);
    assert.ok(worst < 0.25, `bias grew to ${worst} samples`);

    // the sign of the vertex, pinned separately: an asymmetric peak with a known
    // vertex must move that way
    const right = dsp.tdoa_parabola_vertex([ 1, 2, 3, 2.4, 1 ]);
    const left = dsp.tdoa_parabola_vertex([ 1, 2.4, 3, 2, 1 ]);
    assert.ok(right.offset > 0 && left.offset < 0, `${right.offset} ${left.offset}`);
    assert.ok(Math.abs(dsp.tdoa_parabola_vertex([ 0, 1, 0 ]).offset) < 1e-12);
    // a flat top has no vertex to trust
    assert.strictEqual(dsp.tdoa_parabola_vertex([ 1, 1, 1, 1, 1 ]).offset, 0);
    assert.strictEqual(dsp.tdoa_parabola_vertex([ 5 ]).peak, 5);
    // a vertex outside the fitted points is not a vertex, it is an extrapolation
    const wild = dsp.tdoa_parabola_vertex([ 1, 1.0001, 1.0002, 1.0003, 1.0004 ]);
    assert.ok(Math.abs(wild.offset) <= 2, `vertex left the fit range: ${wild.offset}`);
}

// ---- the estimator this file actually uses, on the same noise-free peak ----
// The same exact sinc peak, through tdoa_sinc_peak: the correlation is the
// transform of a bandlimited product, so its samples determine its continuous
// form, and the maximum of that form is the delay being measured. Measured over
// frac in [-0.45, 0.45] with the default fit_width: worst 0.0015 samples, against
// the 0.22 of the quadratic above -- 0.4 m of path instead of 18 m. The residual
// is the finite kernel (fit_width samples each side of the peak), not a bias, and
// it scales with that width: 0.0118 at 8, 0.0030 at 32, 0.0015 at 64, 0.0008 at
// 128. The array is sized from the default so the fixture cannot stop being wide
// enough for the kernel it is exercising.
{
    const sinc = x => Math.abs(x) < 1e-12 ? 1 : Math.sin(Math.PI * x) / (Math.PI * x);
    const N = 16 * CFG.fit_width, centre = 8 * CFG.fit_width;
    assert.ok(N >= 4 * CFG.fit_width + 8, `fixture ${N} too narrow for a +-${CFG.fit_width} kernel`);
    let worst = 0, worst_frac = 0;
    for (let frac = -0.45; frac <= 0.45; frac += 0.05) {
        const re = new Float64Array(N), im = new Float64Array(N);
        for (let i = 0; i < N; i++) re[i] = sinc(frac - (i - centre));
        const v = dsp.tdoa_sinc_peak(re, im, N, centre, {});
        if (Math.abs(v.offset - frac) > worst) { worst = Math.abs(v.offset - frac); worst_frac = frac; }
    }
    console.log(`sinc peak on the same analytic peak: worst bias ${worst.toFixed(4)} samples (at frac ${worst_frac.toFixed(2)}, fit_width ${CFG.fit_width})`);
    assert.ok(worst < 0.003, `sinc-peak bias grew to ${worst} samples`);

    // the negative-lag half of the correlation lives at the end of the array, so
    // the kernel has to read across that wrap: a peak just below index N must be
    // refined downwards, not pulled back over the top of the array
    const re2 = new Float64Array(N), im2 = new Float64Array(N);
    const at = N - 5;
    for (let i = 0; i < N; i++) {
        const d = (i - at + N) % N;
        re2[i] = sinc(-0.3 - (d > N/2? d - N : d));
    }
    const wrapped = dsp.tdoa_sinc_peak(re2, im2, N, at, {});
    // 0.0015 measured at the default fit_width, the same residual as the centred
    // case above: the kernel reads the wrapped half as easily as the unwrapped one
    assert.ok(Math.abs(wrapped.offset + 0.3) < 0.003, `wrapped peak offset ${wrapped.offset}`);
}

// ---- a sub-sample delay, recovered with the right sign ----
// Full-band noise, the worst case for a sub-sample estimator because its
// correlation peak is one sample wide. Measured worst over these delays: 0.010
// samples (0.8 us, 250 m) at the default fit_width, 0.012 at 32 -- 0.21 samples
// through the reference's five-point quadratic on the same fixture. The bound is
// 0.05; the residual is the
// fluctuation of one noise realization plus the windowed-sinc `delayed()` helper,
// which is not exactly bandlimited. Positive result must mean "the wavefront
// reached `late` later", which is what tdoa_solve_position's (d_i - d_j)/C
// convention needs.
for (const delay of [-3.5, -0.5, 0.37, 1.0, 2.75, 61.25]) {
    const src = fir(12000, 0.5, 129, rng(999));
    const late = delayed(src, delay);
    const { res, samples, n } = pair_lag_samples(stream(late.re, late.im, 200000), stream(src.re, src.im, 200000));
    assert.ok(n >= 10, `many windows at delay ${delay}, got ${n}`);
    assert.strictEqual(res.skipped.no_time, 0);
    assert.ok(Math.abs(samples - delay) < 0.05,
        `delay ${delay} samples -> ${samples.toFixed(4)}, err ${(samples - delay).toFixed(4)}`);
    assert.ok(Math.min(...res.peak) > 0.6, `peak height at delay ${delay}: ${Math.min(...res.peak)}`);
    // the detector has to see a real match as a real match: measured ratio 24-38
    // against a default floor of 8, so no accepted window here is near the gate
    assert.ok(Math.min(...res.peak.map((v, i) => v / res.background[i])) > 12,
        `matched windows clear the peak floor at delay ${delay}`);
}

// A 2 kHz emission in the 12 kHz IQ stream, which is what a real TDoA target
// looks like: the correlation peak is four samples wide instead of one. Measured
// worst case 0.002 samples (0.18 us, 55 m) with peaks of 0.99-1.00; the same
// fixture through the five-point quadratic measured 0.041.
for (const delay of [0.25, 0.37, -0.5, 2.75]) {
    const src = fir(12000, 1 / 6, 129, rng(777));
    const late = delayed(src, delay);
    const { res: res2, samples } = pair_lag_samples(stream(late.re, late.im, 200000), stream(src.re, src.im, 200000));
    assert.ok(Math.abs(samples - delay) < 0.02,
        `band-limited delay ${delay} -> ${samples.toFixed(4)}, err ${(samples - delay).toFixed(4)}`);
    assert.ok(Math.min(...res2.peak) > 0.9, `band-limited peak: ${Math.min(...res2.peak)}`);
}

// ---- the search range: what a stamp error does depends on the signal ----
// A delay of 100 samples is 8.3 ms, inside the +-20 ms range. Push the stamps
// 40 ms out of agreement and the wavefront is outside the range the search
// covers, so on a wideband pair every candidate |r| there is the correlation of
// one window of noise with another.
{
    const src = fir(6000, 0.5, 129, rng(7));
    const late = delayed(src, 100);
    const ok = pair_lag_samples(stream(late.re, late.im, 200000), stream(src.re, src.im, 200000));
    assert.ok(Math.abs(ok.samples - 100) < 0.35, `stamps agreeing: ${ok.samples}`);

    // With the default gates off (the reference's behaviour) a stamp error that big
    // does produce lags -- and they are pure background. The reported peak and
    // background are what make that visible: 0.06-0.07 over 0.019, a ratio under 5,
    // against the 0.9 over 0.02 the matching pair above measures.
    const biased = pair_lag_samples(stream(late.re, late.im, 200000), stream(src.re, src.im, 200000 + 0.040));
    assert.strictEqual(biased.n, 5, 'nothing is rejected by default, as in the reference');
    assert.ok(Math.max(...biased.res.peak) < 0.1, `background-height peaks: ${Math.max(...biased.res.peak)}`);
    assert.ok(Math.max(...biased.res.peak.map((v, i) => v / biased.res.background[i])) < 5);

    // raise the ratio gate and the same windows go away. Measured over 20 white
    // noise realizations: a match is never under 32.8, a window with nothing in
    // range never over 4.7 -- but that separation only exists for wideband
    // signals, see the narrowband case below
    const gated = pair_lag_samples(stream(late.re, late.im, 200000), stream(src.re, src.im, 200000 + 0.040),
        { peak_floor_ratio: 8 });
    assert.strictEqual(gated.n, 0, 'the ratio gate discards the background windows');
    assert.strictEqual(gated.res.skipped.weak, 5);
    const still_there = pair_lag_samples(stream(late.re, late.im, 200000), stream(src.re, src.im, 200000),
        { peak_floor_ratio: 8 });
    assert.strictEqual(still_there.n, 5, 'and keeps the real match');

    // two receivers watching unrelated noise produce nothing at any threshold
    const other = fir(6000, 0.5, 129, rng(4242));
    const unrelated = pair_lag_samples(stream(late.re, late.im, 200000), stream(other.re, other.im, 200000));
    assert.strictEqual(unrelated.n, 5, 'nothing is rejected by default');
    assert.ok(Math.max(...unrelated.res.peak) < 0.1, String(Math.max(...unrelated.res.peak)));

    // Widening range_s brings the wavefront back inside the search, so the caller
    // that knows its clocks are bad has a way to say so
    const near = pair_lag_samples(stream(late.re, late.im, 200000), stream(src.re, src.im, 200000 + 0.025),
        { range_s: 0.050 });
    assert.strictEqual(near.n, 5, `a peak exists in the wider range: ${near.n}`);
    // 0.80, not the 0.90 the same fixture gave when the two windows were matched
    // by array index: tdoa_pair_lags() now walks the two streams to the same
    // absolute second, so the pair covers the same interval and the peak height is
    // the overlap of the contents it actually holds, (win-200)/win. The wavefront is
    // the same distance away either way; the number that moved is the height of the
    // peak, which has to be judged against the background, not against 1
    assert.ok(Math.min(...near.res.peak) > 0.75, `a real match, not background: ${Math.min(...near.res.peak)}`);
    assert.ok(Math.abs(near.samples - (100 - 0.025 * FS)) < 0.35, `the stamp offset is still in it: ${near.samples}`);

    // min_peak is the absolute gate. Once the windows sit on the same absolute
    // second the pair's contents are 200 samples apart, so a 1024-sample window
    // shares 824 of them with its partner: measured peaks 0.799-0.808, and 0.75
    // keeps all five, 0.805 keeps one and 0.82 keeps none
    assert.strictEqual(pair_lag_samples(stream(late.re, late.im, 200000), stream(src.re, src.im, 200000 + 0.025),
        { range_s: 0.050, min_peak: 0.75 }).n, 5);
    assert.strictEqual(pair_lag_samples(stream(late.re, late.im, 200000), stream(src.re, src.im, 200000 + 0.025),
        { range_s: 0.050, min_peak: 0.805 }).n, 1);
    const tight = pair_lag_samples(stream(late.re, late.im, 200000), stream(src.re, src.im, 200000 + 0.025),
        { range_s: 0.050, min_peak: 0.82 });
    assert.strictEqual(tight.n, 0, '0.82 discards them');
    assert.strictEqual(tight.res.skipped.weak, 5);
}

// ---- the answer must not depend on where the two arrays start ----
// Two receivers are opened at different seconds, so index i of one is not index i
// of the other in time. Pairing them by index and adding the difference of the two
// axes at that index is what the reference does, and it is only safe once the
// caller has cut both streams to the same interval. Measured on the reference's
// own recorded DCF77 trio: the same three streams gave a mean of 417.7 us for pair
// HB9ODP/JO51xl cut to the common interval and 384.1 us not cut -- 34 us, 10 km,
// and the fix moved from 925 m to 6898 m from the transmitter. The lag has to be a
// property of the wavefront, not of the buffer it was read into.
{
    const src = fir(12000, 1 / 6, 129, rng(2024));
    const late = delayed(src, 137);
    for (const off of [ 0, 0.004, 0.025, -0.020, 0.0833 ]) {
        // 0.080 s is as wide as a search of a 1024-sample (0.083 s) window can go:
        // beyond that the +-range_s interval is not inside the lags the correlation
        // has, and tdoa_pair_lags says so instead of answering
        const r = dsp.tdoa_pair_lags(stream(late.re, late.im, 200000),
            stream(src.re, src.im, 200000 + off), { win_samples: 1024, range_s: 0.080 });
        assert.ok(r.lag_s.length >= 4, `windows at start offset ${off}: ${r.lag_s.length}`);
        // 137 samples of wavefront, off*FS samples of disagreement between the
        // stamps: both belong in the answer, once each
        const want = 137 - off * FS;
        let sum = 0;
        for (const v of r.lag_s) {
            // 0.06 samples is the fluctuation of this one noise realization over a
            // 1024-sample window, not an offset between the runs: every window of
            // every offset lands in the same band
            assert.ok(Math.abs(v * FS - want) < 0.06,
                `start offset ${off}: ${(v*FS).toFixed(3)} samples, want ${want}`);
            sum += v * FS;
        }
        // measured spread of the mean over these offsets: 0.005 samples when the
        // offset falls on the sample grid, 0.02 when it lands half-way between two
        // samples (two independent grids cannot be put on the same instant exactly,
        // and the 0.0833 s offset here is 999.6 samples)
        assert.ok(Math.abs(sum / r.lag_s.length - want) < 0.03,
            `start offset ${off}: mean ${(sum / r.lag_s.length).toFixed(4)} samples, want ${want}`);
        assert.ok(Math.abs(r.max_align_gap_s) < 1 / FS,
            `the two windows did not start on the same second: ${r.max_align_gap_s} s`);
    }

    // ask for a +-range_s wider than the window can hold and there is no honest
    // answer: every candidate inside the range is the shoulder of a peak the search
    // never covered. Refusing is the only correct output.
    const src2 = fir(12000, 1 / 6, 129, rng(2024));
    const late2 = delayed(src2, 137);
    const too_wide = dsp.tdoa_pair_lags(stream(late2.re, late2.im, 200000),
        stream(src2.re, src2.im, 200000), { win_samples: 1024, range_s: 0.200 });
    assert.strictEqual(too_wide.lag_s.length, 0, 'a range wider than the window yields nothing');
    // every window the two sessions can fill is refused; the one after them is
    // refused because the samples run out, which is a different answer
    assert.strictEqual(too_wide.skipped.unaligned, 11, `all of it: ${JSON.stringify(too_wide.skipped)}`);
    assert.strictEqual(too_wide.skipped.short, 1, `all of it: ${JSON.stringify(too_wide.skipped)}`);
}

// ---- a narrowband pair, where the ratio gate would have destroyed the answer ----
// Measured on the reference's own recorded DCF77 IQ (github.com/jks-prv/TDoA
// iq/*.wav, 12000-sample windows, the 2020 HB9ODP/JO51xl/pa0rdt trio): peak
// 0.994-0.999, background 0.903-0.918, ratio 1.08-1.11 for every good pair. This
// reproduces it: peak 0.991-1.000, background 0.964-0.965, ratio 1.03-1.04. A
// carrier correlates at nearly its wavefront value at every lag in the range, so
// any ratio threshold that separates white-noise windows also rejects it.
for (const delay of [0.37, 5, -2.5, 40]) {
    const src = tone(24000, 700, 0.2, rng(31));
    const late = delayed(src, delay);
    const { res, samples, n } = pair_lag_samples(stream(late.re, late.im, 200000),
        stream(src.re, src.im, 200000), { win_samples: 12000 });
    assert.ok(n >= 2, `two 1 s windows from 24000 samples, got ${n}`);
    assert.ok(Math.min(...res.peak) > 0.99, `peak: ${Math.min(...res.peak)}`);
    assert.ok(Math.min(...res.background) > 0.9, `the background does not fall away: ${Math.min(...res.background)}`);
    const ratio = Math.max(...res.peak.map((v, i) => v / res.background[i]));
    assert.ok(ratio < 2, `ratio ${ratio} would be under any wideband threshold`);
    assert.ok(Math.abs(samples - delay) < 0.45, `narrowband delay ${delay} -> ${samples}`);

    // and this is exactly the case the default-off choice protects: the same pair
    // with the wideband threshold enabled returns nothing at all
    const killed = pair_lag_samples(stream(late.re, late.im, 200000), stream(src.re, src.im, 200000),
        { win_samples: 12000, peak_floor_ratio: 8 });
    assert.strictEqual(killed.n, 0, 'a ratio gate tuned for wideband rejects a narrowband match');
    assert.strictEqual(killed.res.skipped.weak, n);

    // the absolute gate is the one that still means something here: two receivers
    // on different carriers peak at 0.004, this pair peaks at 0.995
    const other = tone(24000, 900, 0.2, rng(77));
    const diff = pair_lag_samples(stream(late.re, late.im, 200000), stream(other.re, other.im, 200000),
        { win_samples: 12000, min_peak: 0.5 });
    assert.strictEqual(diff.n, 0, `a different carrier is rejected: ${diff.n}`);
    assert.ok(Math.max(...diff.res.peak) < 0.01, `and its peak says so: ${Math.max(...diff.res.peak)}`);
}

// ---- a narrowband stamp error cannot be seen per window, only in the fit ----
// The worst case in the whole file: a near-CW pair whose stamps disagree by 12 ms
// returns a confident lag that is 12 ms wrong, with a peak of 1.000 and a ratio of
// 1.04 -- indistinguishable from a good measurement. Nothing at window level
// separates them, which is why the position fit's chi2/ndf and the per-pair
// spread are reported and the caller has to show them.
{
    const src = tone(24000, 700, 0.2, rng(31));
    const late = delayed(src, 5);
    const wrong = pair_lag_samples(stream(late.re, late.im, 200000), stream(src.re, src.im, 200000 + 0.012),
        { win_samples: 12000 });
    // one window, not two: the two axes are 12 ms out of agreement, so of the two
    // 2 s sessions only 1.988 s is common to both and a second 12000-sample window
    // does not fit. The windows are laid out on absolute time, which is what makes
    // the count say how much time the two stations really have in common
    assert.ok(wrong.n >= 1, `${wrong.n} windows`);
    // measured -11584 us: the answer is the stamp error, not the 0.4 us that is
    // really there. It is not exactly 12 ms because on a near-CW pair the peak is
    // broad and the fit slides along it -- a further 400 us of its own
    assert.ok(Math.abs(wrong.samples / FS * 1e6 + 12000) < 1000,
        `the 12 ms stamp error is now the measured TDoA: ${wrong.samples / FS * 1e6} us`);
    // 0.988 measured: the peak of the wrong answer is as high as the peak of the
    // right one, which is the whole point of this case
    assert.ok(Math.min(...wrong.res.peak) > 0.98, 'and it looks perfectly healthy');

    // three receivers, one of them 12 ms off: the lags are individually plausible
    // and jointly impossible, which is what chi2/ndf is for
    const rx = [ { lat: 47.0, lon: 11.0 }, { lat: 48.0, lon: 12.0 }, { lat: 47.5, lon: 10.0 } ];
    const src_ll = { lat: 48.9, lon: 13.4 };
    const pl = [];
    for (let i = 0; i < rx.length; i++) for (let j = i + 1; j < rx.length; j++) {
        const di = dsp.tdoa_distance_m(src_ll.lat, src_ll.lon, rx[i].lat, rx[i].lon);
        const dj = dsp.tdoa_distance_m(src_ll.lat, src_ll.lon, rx[j].lat, rx[j].lon);
        let tau = (di - dj) / CFG.C_M_PER_S;
        if (i === 2 || j === 2) tau += 0.012;
        pl.push({ i, j, tau_s: tau, spread_s: 2e-6 });
    }
    const fit = dsp.tdoa_solve_position(rx, pl, { pad_deg: 5 });
    assert.ok(fit.chi2_ndf > 1e6, `an inconsistent triple cannot fit: ${fit.chi2_ndf}`);
    assert.ok(dsp.tdoa_distance_m(fit.lat, fit.lon, src_ll.lat, src_ll.lon) > 1e5,
        'and the point it returns is nonsense, as it must be');
}

// ---- a stamp bias passes straight through, unhidden ----
// 3 ms of stamp error is 900 km of position error, and no amount of correlating
// removes it. This is the whole reason init/sample_clock.cpp and rx/iq_stamp.h
// exist, so it is asserted here rather than assumed.
{
    const src = fir(6000, 0.5, 129, rng(5));
    const late = delayed(src, 10);
    const { samples } = pair_lag_samples(stream(late.re, late.im, 200000), stream(src.re, src.im, 200000 + 0.003));
    // 3 ms of stamp error is exactly 36 samples of the lag: measured -25.9997
    // against the expected -26, so the correlation part was right to 0.0003 samples
    // and the whole 3 ms is still sitting there in the answer
    assert.ok(Math.abs(samples - (10 - 0.003 * FS)) < 0.35, `the stamp bias passes through: ${samples}`);
}

// ---- samples with no stamp contribute nothing ----
{
    const src = fir(6000, 0.5, 129, rng(11));
    const late = delayed(src, 20);
    const a = stream(late.re, late.im, 200000), b = stream(src.re, src.im, 200000);
    for (let i = 2048; i < 4096; i++) { a.t[i] = NaN; b.t[i] = NaN; }
    const res = dsp.tdoa_pair_lags(a, b, { win_samples: 1024, range_s: 0.020 });
    // samples 2048..4095 are 2.5 windows of unstamped samples, so the two window
    // intervals that start inside them cannot be filled and are refused once each;
    // the interval that starts on the first stamped sample after them is fine, and
    // the one after that does not fit in the session
    assert.strictEqual(res.skipped.hole, 2, `the intervals with no samples: ${JSON.stringify(res.skipped)}`);
    assert.strictEqual(res.skipped.no_time, 0, JSON.stringify(res.skipped));
    assert.strictEqual(res.lag_s.length, 3, `the stamped intervals still count: ${res.lag_s.length}`);
    assert.ok(Math.abs(mean(res.lag_s.map(v => v * FS)) - 20) < 0.5);

    // a channel that heard nothing at all must not be allowed to "match"
    const dead = stream(new Float64Array(6000), new Float64Array(6000), 200000);
    const dr = dsp.tdoa_pair_lags(dead, b, { win_samples: 1024, range_s: 0.020 });
    assert.strictEqual(dr.lag_s.length, 0, 'a silent channel gives no lag');
    assert.ok(dr.skipped.no_peak >= 1);
}

// ---- outlier rejection, and the bimodality flag ----
{
    const lags = [];
    for (let i = 0; i < 40; i++) lags.push(1e-5 + 1e-7 * Math.sin(i));
    const dirty = lags.concat([ 8e-5, -6e-5, 9e-5 ]);
    const clean = dsp.tdoa_summarize_lags(lags);
    assert.ok(Math.abs(clean.mean_s - 1e-5) < 1e-7 && clean.count === 40, JSON.stringify(clean));
    const fixed = dsp.tdoa_summarize_lags(dirty);
    assert.ok(Math.abs(fixed.mean_s - 1e-5) < 1e-7, `the three strays were cut: ${fixed.mean_s}`);
    assert.ok(fixed.count < dirty.length && !fixed.ambiguous);

    // two clear populations is not something to average
    const bimodal = [ ...lags, ...lags.map(v => v + 1.2e-4) ];
    const amb = dsp.tdoa_summarize_lags(bimodal);
    assert.ok(amb.ambiguous, `bimodal lags flagged: ${JSON.stringify(amb.groups)}`);
    assert.strictEqual(amb.groups.length, 2);
    assert.ok(Math.abs(Math.abs(amb.groups[1].mean_s - amb.groups[0].mean_s) - 1.2e-4) < 1e-6);
    assert.strictEqual(amb.groups[0].count + amb.groups[1].count, amb.count);

    // NaNs and too-few results
    assert.ok(Number.isNaN(dsp.tdoa_summarize_lags([ 1 ]).mean_s), 'one window is not a result');
    assert.ok(Number.isNaN(dsp.tdoa_summarize_lags([ 1, NaN ]).mean_s));
    assert.strictEqual(dsp.tdoa_summarize_lags([]).count, 0);
    // the +-max_dist_median_s cut, so a lag the stamps cannot mean is dropped
    // before sigma clipping can settle on it
    const wild = [ 1e-5, 1.1e-5, 0.9e-5, 5e-3, -5e-3 ];
    const cut = dsp.tdoa_summarize_lags(wild);
    assert.ok(Math.abs(cut.mean_s - 1e-5) < 1e-6 && cut.count === 3, JSON.stringify(cut));

    // Windows that agree to the last bit are the clean case, not an empty one. Two
    // GPS-locked receivers watching one wavefront give exactly that, and a 3-sigma
    // clip against a spread of zero called every window an outlier: with three
    // receivers on a synthetic wavefront it discarded all seven windows of one pair,
    // and the pair was then reported as having no usable lag.
    const exact = dsp.tdoa_summarize_lags([ 2e-5, 2e-5, 2e-5, 2e-5, 2e-5, 2e-5, 2e-5 ]);
    assert.strictEqual(exact.count, 7, JSON.stringify(exact));
    assert.strictEqual(exact.mean_s, 2e-5);
    assert.strictEqual(exact.spread_s, 0);
    assert.ok(!exact.ambiguous && exact.groups.length === 0, JSON.stringify(exact));
    // and the count still means the windows the answer is made of when there are not
    // enough of them to have one
    // ... and when nothing survives the cut, the count says nothing survived: it is
    // the number the answer is made of, not the number of windows that were tried
    assert.strictEqual(dsp.tdoa_summarize_lags([ 1e-5, 5e-3, -5e-3, 9e-3 ]).count, 0);
}

// ---- the weights: a spread of no-confidence is not a certainty ----
{
    // Three stations, the exact lags for a known transmitter, and one pair whose
    // windows agree to the last bit. That pair's 1/spread^2 weight used to swamp the
    // other two and the position came back hundreds of kilometres away.
    const R = [ { lat: 47.0, lon: 8.0 }, { lat: 48.5, lon: 2.5 }, { lat: 51.5, lon: 5.0 } ];
    const TX = { lat: 49.0, lon: 4.0 };
    const idx = [ { i: 0, j: 1 }, { i: 0, j: 2 }, { i: 1, j: 2 } ];
    const taus = dsp.tdoa_expected_taus(R, idx, TX.lat, TX.lon);
    for (const spread of [ 1e-6, 1e-9, 1e-20, 0 ]) {
        const pr = idx.map((q, k) => ({ i: q.i, j: q.j, tau_s: taus[k], spread_s: spread }));
        const s = dsp.tdoa_solve_position(R, pr, {});
        const err = dsp.tdoa_distance_m(s.lat, s.lon, TX.lat, TX.lon);
        assert.ok(err < 10, `spread ${spread}: ${err} m from the transmitter (chi2/ndf ${s.chi2_ndf})`);
    }
    // one group whose spreads span the whole range: a pair that agreed exactly (0),
    // one that agreed to the last bit (5.9e-20) and one that is a microsecond sloppy
    // (1e-3). Weighted, that is 1e14 next to 1e6, and the curvature of the fit is
    // eight orders of magnitude stiffer in one direction than the other. An undamped
    // Gauss-Newton step from a coarse scan point then overshoots so badly that no
    // fraction of it down to 1/512 lowers the cost: measured before the step was
    // damped, this group came back 280 km from the transmitter at chi2/ndf 8e23.
    const mixed = idx.map((q, k) => ({ i: q.i, j: q.j, tau_s: taus[k],
                                       spread_s: [ 0, 5.9e-20, 1e-3 ][k] }));
    const sm = dsp.tdoa_solve_position(R, mixed, {});
    const sm_err = dsp.tdoa_distance_m(sm.lat, sm.lon, TX.lat, TX.lon);
    assert.ok(sm_err < 10, `mixed spreads: ${sm_err} m, chi2/ndf ${sm.chi2_ndf}`);
    assert.strictEqual(sm.used, 3, 'no pair was dropped on the way');
    assert.ok(isFinite(sm.chi2_ndf), 'and the residuals are explainable by those spreads');

    // a pair with no spread reported is still a measurement, and a group with no
    // spread anywhere has no uncertainty scale: chi2 is then not a number that means
    // anything, so it is reported as one that is missing rather than as the bare sum
    // of squared residuals
    const noscale = idx.map((q, k) => ({ i: q.i, j: q.j, tau_s: taus[k] }));
    const sn = dsp.tdoa_solve_position(R, noscale, {});
    assert.strictEqual(sn.used, 3, 'the pairs are fitted');
    assert.ok(Number.isNaN(sn.chi2) && Number.isNaN(sn.chi2_ndf),
        `no spread, no chi2: ${sn.chi2} / ${sn.chi2_ndf}`);

    // a pair that is genuinely noisier still pulls the answer less
    const noisy = idx.map((q, k) => ({ i: q.i, j: q.j, tau_s: taus[k] + (k === 0 ? 1e-6 : 0),
                                       spread_s: k === 0 ? 1e-3 : 1e-6 }));
    const moved = dsp.tdoa_solve_position(R, noisy, {});
    const kept = dsp.tdoa_solve_position(R, idx.map((q, k) => ({ i: q.i, j: q.j, tau_s: taus[k], spread_s: 1e-6 })), {});
    assert.ok(dsp.tdoa_distance_m(moved.lat, moved.lon, kept.lat, kept.lon) < 50,
        `a 1e-3 s spread pair barely moves the fit: ${dsp.tdoa_distance_m(moved.lat, moved.lon, kept.lat, kept.lon)} m`);
}

// ---- distances on the same sphere the reference uses ----
{
    // one degree of latitude on a 6371 km sphere
    assert.ok(Math.abs(dsp.tdoa_distance_m(0, 0, 1, 0) - 111194.92664455873) < 1e-3,
        String(dsp.tdoa_distance_m(0, 0, 1, 0)));
    assert.strictEqual(dsp.tdoa_distance_m(10, 20, 10, 20), 0);
    assert.ok(Math.abs(dsp.tdoa_distance_m(0, 0, 0, 1) - 111194.92664455873 * Math.cos(0)) < 1e-3);

    // The reason the haversine form is used instead of the reference's acos of a
    // dot product, measured: for two receivers 0.11 m apart (1e-6 degrees) the
    // haversine is right to 2.5e-9 relative and acos is 21% wrong, because
    // 1 - dot is 2.2e-16, one double-precision ulp; at 11 m (1e-4 degrees) they
    // are 2.7e-5 and 3.3e-11. A receiver group spans tens of degrees and a TDoA
    // fix is resolved by differences between those distances, so the acos form's
    // error is exactly where it hurts.
    const DEG_M = 111194.92664455873;
    function acos_form_m(lat1, lon1, lat2, lon2) {
        const p1 = lat1 * Math.PI / 180, t1 = lon1 * Math.PI / 180;
        const p2 = lat2 * Math.PI / 180, t2 = lon2 * Math.PI / 180;
        const dot = Math.sin(p1) * Math.sin(p2) + Math.cos(p1) * Math.cos(p2) * Math.cos(t1 - t2);
        return Math.acos(Math.min(1, Math.max(-1, dot))) * CFG.EARTH_RADIUS_M;
    }
    for (const step of [ 1e-6, 1e-4, 1e-2 ]) {
        const want = step * DEG_M;
        const got = dsp.tdoa_distance_m(45.0, 10.0, 45.0 + step, 10.0);
        const hv_err = Math.abs(got - want) / want;
        assert.ok(hv_err < 1e-6, `${step} deg: haversine ${got}, want ${want}, rel ${hv_err}`);
        const ac_err = Math.abs(acos_form_m(45.0, 10.0, 45.0 + step, 10.0) - want) / want;
        if (step < 1e-2)
            assert.ok(ac_err > 1e4 * hv_err,
                `${step} deg: acos rel ${ac_err}, haversine rel ${hv_err}`);
    }

    // longitude is periodic, so a group across the antimeridian is 4 degrees wide
    assert.ok(dsp.tdoa_distance_m(0, 179, 0, -179) < 2 * 111195 * (1 + 1e-9));
}

// ---- the position the arrival differences imply ----
{
    const rx = [
        { lat: 47.0, lon: 11.0 },
        { lat: 47.5, lon: 12.0 },
        { lat: 48.0, lon: 11.2 },
        { lat: 47.2, lon: 10.2 }
    ];
    const src = { lat: 48.9, lon: 13.4 };

    function pairs_from(src_ll, jitter_ns, corrupt_station) {
        const out = [];
        for (let i = 0; i < rx.length; i++) {
            for (let j = i + 1; j < rx.length; j++) {
                const di = dsp.tdoa_distance_m(src_ll.lat, src_ll.lon, rx[i].lat, rx[i].lon);
                const dj = dsp.tdoa_distance_m(src_ll.lat, src_ll.lon, rx[j].lat, rx[j].lon);
                let tau = (di - dj) / CFG.C_M_PER_S;
                if (jitter_ns) tau += ((i * 7 + j * 13) % 5) * jitter_ns * 1e-9;
                if (corrupt_station !== undefined && (i === corrupt_station || j === corrupt_station))
                    tau += 2e-5;
                out.push({ i, j, tau_s: tau, spread_s: 1e-6 });
            }
        }
        return out;
    }

    // exact lags from four stations: measured 0.0 m from the true source, largest
    // residual 0 ns and chi2/ndf 0. Every hollow the coarse scan finds is refined
    // to convergence, so the position is limited by the arithmetic and not by the
    // scan step -- see the padding/scan checks below.
    const exact = dsp.tdoa_solve_position(rx, pairs_from(src, 0), { pad_deg: 5 });
    assert.ok(dsp.tdoa_distance_m(exact.lat, exact.lon, src.lat, src.lon) < 10,
        `exact lags -> within 10 m, got ${dsp.tdoa_distance_m(exact.lat, exact.lon, src.lat, src.lon)} m`);
    assert.ok(exact.chi2_ndf < 1e-6, `exact lags -> chi2/ndf ~ 0, got ${exact.chi2_ndf}`);
    // six pairs, two unknowns: ndf is the difference, not the pair count
    assert.strictEqual(exact.used, 6);
    assert.strictEqual(exact.stations, 4);
    assert.strictEqual(exact.ndf, 4);
    assert.strictEqual(exact.degenerate, false);
    assert.ok(exact.residual_ns.every(v => Math.abs(v) < 0.2), `residuals in ns: ${exact.residual_ns}`);
    assert.strictEqual(exact.minima.length, 1, 'one minimum for a well-placed group');

    // the same geometry with up to 300 ns of lag error: measured 648 m, and
    // chi2/ndf 0.80 says the fit is at the noise level rather than perfect
    const noisy = dsp.tdoa_solve_position(rx, pairs_from(src, 300), { pad_deg: 5 });
    const d2 = dsp.tdoa_distance_m(noisy.lat, noisy.lon, src.lat, src.lon);
    assert.ok(d2 < 5e3, `+-300 ns lags -> within 5 km, got ${d2} m`);
    assert.strictEqual(noisy.residual_ns.length, 6);
    assert.ok(noisy.chi2_ndf > 0.1 && noisy.chi2_ndf < 5,
        `the residuals say the lags were not exact: ${noisy.chi2_ndf}`);

    // a station 20 us off its own clock cannot be fitted: the answer must announce
    // itself as garbage rather than becoming a confident point on the map
    const bad = dsp.tdoa_solve_position(rx, pairs_from(src, 0, 3), { pad_deg: 5 });
    // measured: chi2/ndf 181 against 0 for the fit that worked, residuals up to
    // 1.77e4 ns, and the position 81.9 km from the real one. The number of minima
    // does not grow -- these lags have one least-squares answer, reached from every
    // hollow the scan found -- so chi2/ndf is the thing an operator has to be
    // shown: nothing about the point on the map says it is wrong.
    assert.ok(bad.chi2_ndf > 20, `a station 20 us off cannot fit: ${bad.chi2_ndf}`);
    assert.ok(Math.max(...bad.residual_ns.map(Math.abs)) > 1e4,
        `the residuals point at the broken pairs: ${bad.residual_ns}`);
    assert.strictEqual(bad.minima.length, 1, 'a unique least-squares answer, a wrong one');

    // The padding and the scan step must not be able to choose the answer. A
    // search that only zooms from the best grid point does depend on them: measured
    // before the Gauss-Newton refinement was added, the exact lags above came back
    // 1.0 m out with pad_deg 5 (8 km steps) and 5866 m out with pad_deg 10 (17 km
    // steps), from the same pairs, because the step was larger than the basin.
    for (const pad of [ 2, 5, 10, 30 ]) {
        for (const npts of [ 21, 61, 121 ]) {
            const o = { pad_deg: pad, scan_points: npts };
            const e = dsp.tdoa_solve_position(rx, pairs_from(src, 0), o);
            assert.ok(dsp.tdoa_distance_m(e.lat, e.lon, src.lat, src.lon) < 10,
                `exact lags, pad ${pad} / ${npts} points: ${dsp.tdoa_distance_m(e.lat, e.lon, src.lat, src.lon)} m`);
            const q = dsp.tdoa_solve_position(rx, pairs_from(src, 300), o);
            assert.ok(dsp.tdoa_distance_m(q.lat, q.lon, noisy.lat, noisy.lon) < 10,
                `noisy lags, pad ${pad} / ${npts} points: answer moved ${dsp.tdoa_distance_m(q.lat, q.lon, noisy.lat, noisy.lon)} m`);
        }
    }

    // a source well outside the receiver group is normal, and the padding has to
    // be able to reach it: 52.0 N 20.0 E is 700 km from the nearest station and
    // comes back exact with pad_deg 5 (measured 0.0 m)
    const far = { lat: 52.0, lon: 20.0 };
    const far_fix = dsp.tdoa_solve_position(rx, pairs_from(far, 0), { pad_deg: 5 });
    assert.ok(dsp.tdoa_distance_m(far_fix.lat, far_fix.lon, far.lat, far.lon) < 10,
        `outside the group -> ${dsp.tdoa_distance_m(far_fix.lat, far_fix.lon, far.lat, far.lon)} m`);

    // weighting: one pair with a 10x worse spread must not be able to drag the fix
    // (measured 117 m, against 81.9 km for the same 2 us error at full weight)
    const skewed = pairs_from(src, 0);
    skewed[0].spread_s = 1e-5;
    skewed[0].tau_s += 2e-6;
    const weighted = dsp.tdoa_solve_position(rx, skewed, { pad_deg: 5 });
    assert.ok(dsp.tdoa_distance_m(weighted.lat, weighted.lon, src.lat, src.lon) < 500,
        `the noisy pair contributed little: ${dsp.tdoa_distance_m(weighted.lat, weighted.lon, src.lat, src.lon)} m`);

    // unweighted is not the same as absent: with no spread given every pair still
    // enters the fit, so the degrees of freedom and the residuals are unchanged
    // measured: 1.0 m, ndf 6

    // a pair with no spread given is still a measurement, and still counted
    const unspread = pairs_from(src, 0).map(p => ({ i: p.i, j: p.j, tau_s: p.tau_s }));
    const uns = dsp.tdoa_solve_position(rx, unspread, { pad_deg: 5 });
    assert.strictEqual(uns.ndf, 4, 'no pair was silently dropped from the fit');
    assert.ok(dsp.tdoa_distance_m(uns.lat, uns.lon, src.lat, src.lon) < 2e3);

    // a group straddling the antimeridian: 178E and 178W are four degrees apart,
    // and the search box has to know that
    const am = [
        { lat: 0.0, lon: 178.0 }, { lat: 1.0, lon: -179.0 },
        { lat: 0.5, lon: 179.5 }, { lat: -0.5, lon: -178.5 }
    ];
    const am_src = { lat: 0.9, lon: -177.0 };
    const am_fix = dsp.tdoa_solve_position(am, pairs_from_src(am, am_src), { pad_deg: 3 });
    // measured 0.0 m with the longitudes unwrapped; before that it searched a box
    // running backwards from 178E to 178W and returned a point on the far side
    assert.ok(dsp.tdoa_distance_m(am_fix.lat, am_fix.lon, am_src.lat, am_src.lon) < 100,
        `antimeridian group -> ${am_fix.lat}, ${am_fix.lon}`);
    assert.ok(am_fix.lon >= -180 && am_fix.lon <= 180, `the answer is a usable longitude: ${am_fix.lon}`);
    assert.ok(am_fix.lon < -170 && am_fix.lon > -180, `and it is the right side of the globe: ${am_fix.lon}`);

    // fewer than three receivers cannot be located by, and the solver must not
    // invent a point: with two stations every position on a hyperbola fits
    const two = dsp.tdoa_solve_position([ rx[0], rx[1] ], [ { i: 0, j: 1, tau_s: 1e-3, spread_s: 1e-6 } ],
        { pad_deg: 2 });
    assert.ok(Number.isFinite(two.lat) && Number.isFinite(two.lon));
    // one pair has nothing to spare once the position is fitted, so there is no
    // chi2 per degree of freedom to quote at all: a single pair fits a hyperbola
    // exactly. On the reference recordings the two-station case returned
    // chi2/ndf 1.75e-17 for a point 558 km from the transmitter -- a perfect fit
    // and a meaningless one, which is why ndf is 0 and chi2_ndf is not a number
    assert.strictEqual(two.used, 1);
    assert.strictEqual(two.ndf, 0);
    assert.ok(Number.isNaN(two.chi2_ndf), 'no redundancy, no chi2/ndf');
    assert.strictEqual(two.degenerate, true, 'the answer says it is not a fix');
    // with three stations there is one degree of freedom left, and a tau that
    // cannot be produced by any position shows up as a huge chi2/ndf
    const three = dsp.tdoa_solve_position([ rx[0], rx[1], rx[2] ],
        [ { i: 0, j: 1, tau_s: 1e-3, spread_s: 1e-6 }, { i: 1, j: 2, tau_s: 1e-3, spread_s: 1e-6 },
          { i: 0, j: 2, tau_s: 1e-3, spread_s: 1e-6 } ], { pad_deg: 2 });
    assert.strictEqual(three.ndf, 1);
    assert.strictEqual(three.degenerate, false);
    assert.ok(three.chi2_ndf > 1e4, `a pair 300 km out of balance: ${three.chi2_ndf}`);
}

// pairs for the antimeridian case, kept separate so the loop above stays readable
function pairs_from_src(rx_list, src_ll) {
    const out = [];
    for (let i = 0; i < rx_list.length; i++) {
        for (let j = i + 1; j < rx_list.length; j++) {
            const di = dsp.tdoa_distance_m(src_ll.lat, src_ll.lon, rx_list[i].lat, rx_list[i].lon);
            const dj = dsp.tdoa_distance_m(src_ll.lat, src_ll.lon, rx_list[j].lat, rx_list[j].lon);
            out.push({ i, j, tau_s: (di - dj) / CFG.C_M_PER_S, spread_s: 1e-6 });
        }
    }
    return out;
}

console.log('client-side TDoA dsp tests passed');
