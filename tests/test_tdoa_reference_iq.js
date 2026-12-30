// The reference TDoA project's own recordings, through the modules this server
// ships to the browser.
//
// tests/test_tdoa_dsp.js and tests/test_tdoa_stamps.js prove the parts against
// fixtures built here. This file is the only check that the whole chain -- block
// stamps to sample axis, axis accepted, windows laid out on absolute time,
// correlation, sub-sample peak, outlier cut, position fit -- reproduces a result
// nobody here chose. The recordings are github.com/jks-prv/TDoA iq/*.wav, read by
// that project's own read_kiwi_iq_wav.cc, and its gnss_pos/*.txt give the
// receiver coordinates. It publishes no expected numbers, so the comparison below
// is against that code run here: octave + the signal package + `make
// oct/read_kiwi_iq_wav.oct`, then m/tdoa_compute_lags.m with the defaults from
// proc_tdoa_kiwi.m (dt 12000, range 0.020, dk -2:2, tdoa_peak_fn_pol2fit,
// remove_outliers). Those per-pair means are the reference values pinned here.
//
// The WAV files are 1.4 MB each and are NOT in this repository. Point
// TDOA_IQ_DIR at a directory holding them and the check runs; without it the
// check says SKIP and passes, so CI (which cannot download them) is unaffected:
//
//   TDOA_IQ_DIR=/path/to/TDoA/iq npm run test:js
//
// Both sessions in the archive are exercised, including the one that must fail:
// the 2017 trio's third station has a single usable stamp interval, so it is
// rejected and the remaining pair must be refused rather than located.

const assert = require('assert');
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const IQ_DIR = process.env.TDOA_IQ_DIR;
if (!IQ_DIR) {
    console.log('SKIP: TDOA_IQ_DIR is not set, so the reference recordings are not available ' +
        '(get them from https://github.com/jks-prv/TDoA iq/*.wav and point TDOA_IQ_DIR at them)');
    process.exit(0);
}

// the archive keeps them in iq/, and people point the variable at that directory
const dir = fs.existsSync(path.join(IQ_DIR, 'iq'))? path.join(IQ_DIR, 'iq') : IQ_DIR;

const ctx = vm.createContext({ Math, Float64Array, Error });
for (const f of ['tdoa_dsp.js', 'tdoa_stamps.js'])
    vm.runInContext(fs.readFileSync(path.join(__dirname, '../web/extensions/TDoA', f), 'utf8'),
        ctx, { filename: f });

// read_kiwi_iq_wav.cc: alternating 10-byte `kiwi` chunks and 2048-byte `data`
// chunks of int16 I/Q scaled by 32768. The first data chunk is 256 samples and is
// a partial block, so it is dropped there and here.
function read_kiwi_iq_wav(file) {
    const buf = fs.readFileSync(file);
    let off = 0, rate = 0, pending = null;
    const blocks = [];
    while (off + 8 <= buf.length) {
        const id = buf.toString('ascii', off, off + 4), size = buf.readUInt32LE(off + 4);
        if (id === 'RIFF') { off += 12; continue; }
        if (id === 'fmt ') { rate = buf.readUInt32LE(off + 12); off += 8 + size; continue; }
        if (id === 'kiwi') {
            pending = { last: buf[off + 8], gpssec: buf.readUInt32LE(off + 10), gpsnsec: buf.readUInt32LE(off + 14) };
            off += 8 + size;
            continue;
        }
        if (id === 'data') {
            const n = size >> 2, re = new Float64Array(n), im = new Float64Array(n);
            for (let i = 0; i < n; i++) {
                re[i] = buf.readInt16LE(off + 8 + i * 4) / 32768;
                im[i] = buf.readInt16LE(off + 8 + i * 4 + 2) / 32768;
            }
            const b = { re, im };
            if (pending) Object.assign(b, pending);
            pending = null;
            blocks.push(b);
            off += 8 + size;
            continue;
        }
        off += 8 + size;
    }
    return { blocks, rate };
}

// from the reference's gnss_pos/<call>.txt, and from the same files its published
// example uses; DCF77 is the transmitter both sessions were tuned to
const STATIONS = {
    HB9ODP:  { lat: 46.499351, lon: 8.798828 },
    JO51xl:  { lat: 51.466044, lon: 11.977189 },
    pa0rdt:  { lat: 51.500500, lon: 3.600690 },
    DF0KL:   { lat: 53.665337, lon: 7.282766 },
    F1JEK:   { lat: 45.779290, lon: 0.614638 },
    HB9RYZ:  { lat: 47.1721, lon: 8.42683 },
    DCF77:   { lat: 50.0152, lon: 9.0112 }
};

function load(wav) {
    const parts = wav.replace(/_iq\.wav$/, '').split('_');
    const m = parts.length >= 2? [ null, parts[parts.length - 1] ] : null;
    assert.ok(m, `not a reference IQ file: ${wav}`);
    const file = path.join(dir, wav);
    assert.ok(fs.existsSync(file), `missing ${file} (TDOA_IQ_DIR points at ${dir})`);
    const w = read_kiwi_iq_wav(file);
    const st = ctx.tdoa_stamp_axis(w.blocks, { rate: w.rate });
    st.name = m[1];
    return st;
}

function measure(streams) {
    const pairs = [];
    for (let i = 0; i < streams.length; i++) for (let j = i + 1; j < streams.length; j++) {
        const r = ctx.tdoa_pair_lags(streams[i], streams[j], { win_samples: 12000, range_s: 0.020 });
        const sum = ctx.tdoa_summarize_lags(r.lag_s);
        pairs.push({ i, j, tau_s: sum.mean_s, spread_s: sum.spread_s, windows: r.lag_s.length,
                     skipped: r.skipped, peak: r.peak, background: r.background, ambiguous: sum.ambiguous });
    }
    return pairs;
}

function name2(a, b) { return `${a.name}-${b.name}`; }

// ---- the 2020 trio: three usable receivers, one known transmitter ----
const trio2020 = [ '20200813T065220Z_77500_HB9ODP_iq.wav',
                   '20200813T065220Z_77500_JO51xl_iq.wav',
                   '20200813T065220Z_77500_pa0rdt_iq.wav' ].map(load);

for (const st of trio2020) {
    const why = ctx.tdoa_axis_accept(st);
    assert.strictEqual(why, null, `${st.name} axis: ${why}`);
    // the archive was recorded on receivers reporting 12001 Hz; the axis measures
    // the real rate off the stamp anchors, and all three are within a tenth of a
    // hertz of 12001
    assert.ok(Math.abs(st.fs - 12001) < 0.1, `${st.name} measured rate ${st.fs}`);
    assert.strictEqual(st.gaps, 0, `${st.name} lost no blocks`);
    assert.strictEqual(st.anchors_dropped, 0, `${st.name} dropped no anchors`);
    assert.ok(st.anchors >= 10, `${st.name} stamp intervals: ${st.anchors}`);
}

const span = ctx.tdoa_common_span(trio2020);
assert.ok(span, 'they have a common interval');
assert.ok(span.samples / 12001 > 29, `common span ${(span.samples / 12001).toFixed(2)} s`);
assert.strictEqual(ctx.tdoa_group_accept(trio2020, span), null, 'the group is usable');

const p2020 = measure(trio2020);
assert.strictEqual(p2020.length, 3, 'three pairs');

// The reference values, and the 2 us bound is four times the largest difference
// measured between this code and that one (0.26, 0.52 and 0.82 us). 2 us is 600 m
// of path, well under the error the fit itself has here.
const REFERENCE_US = {
    'HB9ODP-JO51xl':  417.70,
    'HB9ODP-pa0rdt':  -77.43,
    'JO51xl-pa0rdt': -500.15
};
for (const p of p2020) {
    const key = name2(trio2020[p.i], trio2020[p.j]);
    assert.ok(REFERENCE_US[key] !== undefined, `unexpected pair ${key}`);
    assert.ok(Math.abs(p.tau_s * 1e6 - REFERENCE_US[key]) < 2,
        `${key}: ${ (p.tau_s * 1e6).toFixed(2) } us, reference ${ REFERENCE_US[key] }`);
    assert.ok(p.windows >= 25, `${key}: only ${p.windows} windows`);
    // the last window of each pair cannot be filled, everything else is used
    for (const k of [ 'no_time', 'no_peak', 'edge', 'weak', 'hole', 'unaligned' ])
        assert.strictEqual(p.skipped[k], 0, `${key}: ${k} refused: ${JSON.stringify(p.skipped)}`);
    assert.strictEqual(p.skipped.short, 1, `${key}: ${JSON.stringify(p.skipped)}`);
    assert.ok(!p.ambiguous, `${key}: ${p.windows} windows agree, no second peak: ${p.spread_s * 1e6} us`);
    // DCF77 is a carrier: the correlation is high at every lag in the range, which
    // is why the peak/background ratio cannot be the acceptance test here. Measured
    // peak 0.989-0.992, background 0.896-0.898.
    assert.ok(Math.min(...p.peak) > 0.98, `${key}: peak ${Math.min(...p.peak)}`);
    assert.ok(Math.min(...p.background) > 0.85, `${key}: background ${Math.min(...p.background)}`);
    assert.ok(Math.max(...p.peak.map((v, k) => v / p.background[k])) < 2,
        `${key}: a narrowband pair never clears a wideband ratio gate`);
}

// tau(A-B) - tau(A-C) + tau(B-C) must be zero for consistent measurements. It is
// not: measured -6.09 us, and the reference's own three means give -5.02 us, so
// the recordings themselves carry a few microseconds that no estimator can remove.
// Bound 15 us (4.5 km), twice what both implementations measure.
{
    const [a, b, c] = [ p2020[0], p2020[1], p2020[2] ];
    const closure = (a.tau_s - b.tau_s + c.tau_s) * 1e6;
    assert.ok(Math.abs(closure) < 15, `closure ${closure.toFixed(2)} us`);
}

{
    const rx = trio2020.map(st => STATIONS[st.name]);
    const fit = ctx.tdoa_solve_position(rx, p2020, { pad_deg: 5 });
    assert.ok(!fit.degenerate, 'three receivers with three pairs is not degenerate');
    assert.strictEqual(fit.ndf, 1, `redundancy ${fit.ndf}`);
    assert.ok(fit.chi2_ndf < 1, `chi2/ndf ${fit.chi2_ndf}`);
    assert.strictEqual(fit.stations, 3, `stations used ${fit.stations}`);
    // 927 m measured; the reference's own means through this same fit give 929 m.
    // The bound is 2 km because the fit is only this good for these three
    // stations: with a 5 us stamp error the same code puts the fix hundreds of km
    // away, which is the case test_tdoa_dsp.js pins.
    const err = ctx.tdoa_distance_m(fit.lat, fit.lon, STATIONS.DCF77.lat, STATIONS.DCF77.lon);
    assert.ok(err < 2000, `fix ${fit.lat.toFixed(5)},${fit.lon.toFixed(5)} is ${err.toFixed(0)} m from DCF77`);
    console.log(`2020 trio: taus ${p2020.map(p => (p.tau_s * 1e6).toFixed(2)).join(', ')} us, ` +
        `fix ${fit.lat.toFixed(5)},${fit.lon.toFixed(5)} ${err.toFixed(0)} m from DCF77, ` +
        `chi2/ndf ${fit.chi2_ndf.toFixed(3)}`);
}

// ---- the 2017 trio: one station cannot be stamped, and two cannot be located ----
{
    const trio2017 = [ '20171127T104156Z_77500_DF0KL_iq.wav',
                       '20171127T104156Z_77500_F1JEK_iq.wav',
                       '20171127T104156Z_77500_HB9RYZ_iq.wav' ].map(load);
    const accepted = [], refused = [];
    for (const st of trio2017) {
        const why = ctx.tdoa_axis_accept(st);
        (why ? refused : accepted).push({ st, why });
    }
    assert.strictEqual(accepted.length, 2, `accepted: ${accepted.map(a => a.st.name).join(', ')}`);
    assert.strictEqual(refused.length, 1, `refused: ${refused.map(r => `${r.st.name} (${r.why})`).join(', ')}`);
    assert.ok(/stamp intervals/.test(refused[0].why), `why F1JEK is out: ${refused[0].why}`);
    assert.strictEqual(refused[0].st.name, 'F1JEK', 'and it is the station the reference also cannot use');

    // the remaining pair is a hyperbola. Measured with them accepted anyway: a fix
    // 507 km from DCF77 with a fit cost of zero -- the perfect fit that means
    // nothing. Refusing the group is what keeps that off a map.
    const survivors = accepted.map(a => a.st);
    const why = ctx.tdoa_group_accept(survivors, ctx.tdoa_common_span(survivors));
    assert.ok(why && why.indexOf('fewer than three receivers') === 0, `a pair must be refused: ${why}`);
}

console.log('reference TDoA recordings -> client modules tests passed');
