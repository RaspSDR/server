// The stamps a receiver puts on its IQ blocks -> a time axis for every sample.
//
// Nothing here needs a receiver: each case states what the receiver's clock did
// (kept its fix, lost it, was re-anchored, crossed the boundary of the GPS week,
// stamped the same block twice) and checks what the caller is allowed to conclude.
// The reference's own recorded sessions are exercised by
// tests/test_tdoa_reference_iq.js, which needs the recordings downloaded.

const assert = require('assert');
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const ctx = vm.createContext({ Math, Float64Array, Error });
for (const f of ['tdoa_dsp.js', 'tdoa_stamps.js'])
    vm.runInContext(fs.readFileSync(path.join(__dirname, '../web/extensions/TDoA', f), 'utf8'),
        ctx, { filename: f });
const dsp = ctx.tdoa_dsp, axis = ctx.tdoa_stamps;
const CFG = Object.assign({}, dsp, axis);

const NBS = CFG.block_samples;

// one block, stamped at GPS-week second `sec` with a position solution `last` s
// old. The wire carries whole seconds and integer ns (snd_pkt_iq_t), so the
// stamps are quantised here exactly as they are there.
function blk(sec, last, rate, hole) {
    const re = new Float64Array(NBS), im = new Float64Array(NBS);
    for (let i = 0; i < NBS; i++) {
        re[i] = Math.sin(2 * Math.PI * 0.01 * i);
        im[i] = Math.cos(2 * Math.PI * 0.01 * i);
    }
    const g = Math.floor(sec), ns = Math.round((sec - g) * 1e9);
    if (hole === 'stale') last = 255;
    if (hole === 'unstamped') return { re, im, last: 0, gpssec: 0, gpsnsec: 0 };
    return { re, im, last, gpssec: g, gpsnsec: ns };
}

// `n` blocks of samples, one every NBS/rate seconds, the first at `t0`. `anchors`
// are the block indices where the receiver got a fresh position solution, which is
// what makes its reported solution age drop. `age` is the age of the solution in
// use at that block, so a gap in `ages` means the clock kept running against an
// older solution.
function session(n, opts) {
    const rate = opts.rate || 12000, t0 = opts.t0 === undefined? 300000 : opts.t0;
    const anchors = opts.anchors === undefined? [] : opts.anchors;
    const out = [];
    for (let b = 0; b < n; b++) {
        const sec = t0 + b * NBS / rate;
        let last;
        if (opts.ages) last = opts.ages(b);
        else {
            let prev = 0;
            for (const a of anchors) if (a <= b) prev = a;
            last = b - prev;
        }
        const hole = (opts.holes || {})[b];
        let s = sec;
        if (opts.skew && b >= opts.skew[0] && b <= opts.skew[1]) s += opts.skew[2] * (b - opts.skew[0] + 1);
        out.push(blk(s, last, rate, hole));
    }
    return out;
}

function steps(t) {
    let mn = Infinity, mx = 0;
    for (let i = 1; i < t.length; i++) {
        if (!(t[i] === t[i]) || !(t[i - 1] === t[i - 1])) continue;
        const d = t[i] - t[i - 1];
        if (d < mn) mn = d;
        if (d > mx) mx = d;
    }
    return { min: mn, max: mx };
}

// ---- a session whose receiver kept getting solutions ----
{
    const blocks = session(21, { rate: 12000, t0: 300000, anchors: [ 3, 7, 11, 15, 19 ] });
    const st = ctx.tdoa_stamp_axis(blocks, { rate: 12000 });
    assert.strictEqual(st.t.length, 20 * NBS, 'every sample of every kept block is on the axis');
    assert.ok(Math.abs(st.fs - 12000) < 1e-4, `measured fs ${st.fs}`);
    const s = steps(st.t);
    assert.ok(Math.abs(s.min - 1 / 12000) < 1e-9 && Math.abs(s.max - 1 / 12000) < 1e-9,
        `the axis is one grid: min ${s.min} max ${s.max}`);
    assert.strictEqual(ctx.tdoa_axis_accept(st), null, 'a locked session is usable');
    assert.strictEqual(st.solution_age, 3, 'the oldest solution any block was stamped against');
    assert.strictEqual(st.gaps, 0);
    assert.ok(st.peak > 0);

    // The anchor is the block before a fresh solution, because that is the pair of
    // stamps the interval between them is measured from. Each anchor's stamp has to
    // sit exactly on the sample it names: shifted by one block, the axis is
    // plausible and every lag taken from it is wrong by 42.7 ms.
    assert.ok(st.anchors >= 4 && st.anchors_dropped === 0, `${st.anchors} anchors, ${st.anchors_dropped} dropped`);
    for (const a of st.anchor_blocks) {
        // the block before a fresh solution, which is the pair of stamps the
        // interval to the next anchor is measured from
        // anchor_blocks are indices into the kept blocks, so a is blocks[a + 1]
        assert.ok(blocks[a + 1].last > 0 && blocks[a + 2].last === 0,
            `anchor ${a} is the block before a fresh solution (ages ${blocks[a + 1].last}, ${blocks[a + 2].last})`);
        const got = st.t[a * NBS], want = 300000 + (a + 1) * NBS / 12000;
        assert.ok(Math.abs(got - want) < 1e-6, `block ${a}: axis ${got} vs stamp ${want}`);
    }
}

// ---- a session with no fresh solution in it at all ----
{
    // Two ends and nothing in between: the rate is one number measured over the
    // whole session, which no stamp inside it can contradict. The reference refuses
    // this (fewer than 3 measured intervals) and so does this, because the
    // alternative is to interpolate a clock that may have drifted anywhere in
    // between and present the result as a measurement.
    const blocks = session(21, { rate: 12000, t0: 300000 });
    const st = ctx.tdoa_stamp_axis(blocks, { rate: 12000 });
    assert.strictEqual(st.t.length, 20 * NBS, 'the axis is still built, so the caller can see it');
    assert.ok(Math.abs(st.fs - 12000) < 1e-4, 'the rate it claims is plausible, and unverifiable');
    assert.strictEqual(st.anchors, 2);
    assert.strictEqual(ctx.tdoa_axis_accept(st),
        'too few usable stamp intervals to measure the sample rate: 1');
}

// ---- the first samples of a session are before its first anchor ----
{
    // The reference extrapolates that region backwards at the rate of the first
    // measured interval. It is written in 1-based Octave, where the region has to
    // end one sample before the anchor; a 0-based port that keeps the same
    // expression puts it one sample *at* the anchor instead, and every sample
    // before the anchor moves a whole sample period.
    const blocks = session(21, { rate: 12000, t0: 300000, anchors: [ 9, 12, 15, 18 ] });
    const st = ctx.tdoa_stamp_axis(blocks, { rate: 12000 });
    assert.ok(st.anchor_blocks[0] > 0, `the session starts ${st.anchor_blocks[0]} blocks before its first anchor`);
    const s = steps(st.t);
    assert.ok(Math.abs(s.min - 1 / 12000) < 1e-8 && Math.abs(s.max - 1 / 12000) < 1e-8,
        `the extrapolated region joins the axis without a step: min ${s.min} max ${s.max}`);
    const anchor_sample = st.anchor_blocks[0] * NBS;
    const stamp = 300000 + (st.anchor_blocks[0] + 1) * NBS / 12000;
    assert.ok(Math.abs(st.t[anchor_sample] - stamp) < 1e-6,
        `the anchor's own sample carries its stamp: ${st.t[anchor_sample]} vs ${stamp}`);
    assert.ok(Math.abs(st.t[anchor_sample - 1] - (stamp - 1 / 12000)) < 1e-6,
        `and the sample before it is one period earlier, not the same one: ${st.t[anchor_sample - 1]}`);
    assert.strictEqual(ctx.tdoa_axis_accept(st), null);
}

// ---- blocks that arrived without a usable stamp ----
{
    const holes = { 5: 'stale', 6: 'unstamped' };
    // one of the fresh solutions lands on the unstamped block and cannot anchor an
    // interval, so it is dropped rather than used as a stamp of 0
    const blocks = session(21, { rate: 12000, t0: 300000, anchors: [ 3, 5, 7, 9, 12, 16, 19 ], holes });
    const st = ctx.tdoa_stamp_axis(blocks, { rate: 12000 });
    assert.strictEqual(st.dropped.stale, 1);
    assert.strictEqual(st.dropped.unstamped, 1);
    // the fresh solution at block 7 cannot anchor an interval, because the block
    // before it has no stamp to measure from; the rest of the session is unaffected
    assert.strictEqual(st.anchors, 5, `${st.anchor_blocks}`);
    assert.strictEqual(st.anchors_dropped, 0);

    // the reference reports "sample rate error" for this because it signals that
    // condition by setting its median rate to 253, which is also a valid solution
    // age; here the two are separate numbers and the reason is the reason
    assert.strictEqual(st.solution_age, 255);
    assert.strictEqual(ctx.tdoa_axis_accept(st), 'part of the session arrived without a GNSS fix');

    // told to tolerate it, the two blocks stay where they are as a gap: the samples
    // either side are 2 blocks apart in time, and nothing may pretend they are next
    // to each other
    const ok = ctx.tdoa_stamp_axis(blocks, { rate: 12000, tolerate_gaps: true });
    assert.strictEqual(ok.gaps, 2 * NBS, `${ok.gaps} samples without a time`);
    assert.strictEqual(ctx.tdoa_axis_accept(ok, { tolerate_gaps: true }), null);
    const first_gap = 4 * NBS;		// kept block 5 is the first hole
    assert.ok(!(ok.t[first_gap] === ok.t[first_gap]) && !(ok.t[first_gap + 2 * NBS - 1] === ok.t[first_gap + 2 * NBS - 1]));
    assert.ok(ok.t[first_gap + 2 * NBS] - ok.t[first_gap - 1] > 2 * NBS / 12000 * 0.99,
        'the axis jumps over the gap by the time the gap is worth');
    assert.strictEqual(ok.re[first_gap], blocks[6].re[0], 'the samples are still aligned with their times');
}

// ---- a session that crosses the boundary of the GPS week ----
{
    // the server sends seconds within the current week (rx/iq_stamp.h refuses
    // anything else), so a session over the boundary reads as one step backwards
    // `last` repeats every four blocks, i.e. a fresh solution every four blocks, so
    // the session has intervals to measure its rate from
    const blocks = [];
    for (let b = 0; b < 21; b++)
        blocks.push(blk((300000 + b * NBS / 12000) % CFG.week_sec, b % 4, 12000));
    const st = ctx.tdoa_stamp_axis(blocks, { rate: 12000 });
    const s = steps(st.t);
    assert.ok(Math.abs(s.max - 1 / 12000) < 1e-6,
        `the axis unwraps the week: max step ${s.max}, one period is ${1 / 12000}`);
    assert.ok(st.t[st.t.length - 1] > st.t[0], 'and runs forwards');
    assert.ok(Math.abs(st.fs - 12000) < 1e-3, `fs still measured: ${st.fs}`);
    assert.strictEqual(ctx.tdoa_axis_accept(st), null);
}

// ---- stamps that do not describe the samples between them ----
{
    // A clock corrected in the middle of a session with no fresh solution anywhere
    // in it: the correction is between the two ends, so it cannot be seen from them,
    // and the axis is interpolated between those ends. That is the honest answer --
    // the samples really are one per 1/12000 s between two stamps that do agree --
    // and it is why the stamps of the corrected blocks are not used at all.
    const inside = ctx.tdoa_stamp_axis(session(21, { rate: 12000, t0: 300000, skew: [ 6, 12, 30 ] }), { rate: 12000 });
    assert.strictEqual(inside.anchors, 2);
    assert.ok(Math.abs(inside.fs - 12000) < 1e-3, `the two ends still agree: ${inside.fs}`);

    // The same kind of correction landing on the anchors themselves is a different
    // matter: now the rate measured from the stamps contradicts the rate the session
    // was opened at, and nothing else can notice it.
    const blocks = session(21, { rate: 12000, t0: 300000, skew: [ 17, 20, 30 ] });
    const st = ctx.tdoa_stamp_axis(blocks, { rate: 12000 });
    assert.ok(st.fs > 0, 'an axis is still built, so the caller can see what it claims');
    // the stamps now describe a clock 150 times slower than the one that recorded
    assert.ok(st.fs < 12000 / 50, `the rate the stamps imply: ${st.fs}`);
    const why = ctx.tdoa_axis_accept(st);
    assert.ok(why.indexOf('the stamps measure') === 0, why);
    assert.ok(why.indexOf('opened at 12000.000 Hz') > 0, why);
    // and a receiver free-running at its own rate is refused by the same check,
    // because its samples are not on the grid the others are
    const off = ctx.tdoa_stamp_axis(session(21, { rate: 13000, t0: 300000, anchors: [ 2, 4, 6, 8, 10 ] }), { rate: 12000 });
    assert.ok(ctx.tdoa_axis_accept(off).indexOf('the stamps measure') === 0, ctx.tdoa_axis_accept(off));

    // the same skew with anchors all through it: the intervals the skew breaks are
    // dropped and the rest of the session survives, instead of the whole thing being
    // measured at a rate the stamps do not support
    const anchored = session(21, { rate: 12000, t0: 300000, anchors: [ 2, 4, 6, 8, 10, 12, 14, 16, 18 ],
        skew: [ 6, 12, 30 ] });
    const st2 = ctx.tdoa_stamp_axis(anchored, { rate: 12000 });
    assert.ok(st2.t.length > 0, 'the session is not thrown away wholesale');
    assert.ok(st2.anchors_dropped >= 1, `${st2.anchors} anchors kept, ${st2.anchors_dropped} dropped`);
    assert.ok(isFinite(st2.fs) && Math.abs(st2.fs - 12000) < 1,
        `the rate is still the one the intact intervals say: ${st2.fs}`);
    const s2 = steps(st2.t);
    assert.ok(s2.max < CFG.max_axis_step / st2.fs, `and the axis still steps one period: ${s2.max}`);
    assert.strictEqual(ctx.tdoa_axis_accept(st2), null);
}

// ---- a receiver that hears nothing ----
{
    const blocks = session(21, { rate: 12000, t0: 300000 });
    for (const b of blocks) { b.re.fill(0); b.im.fill(0); }
    const st = ctx.tdoa_stamp_axis(blocks, { rate: 12000 });
    assert.strictEqual(st.peak, 0);
    assert.strictEqual(ctx.tdoa_axis_accept(st), 'the stream is silent',
        'a silent station must not contribute a correlation at all');
}

// ---- too few blocks to measure anything ----
{
    const st = ctx.tdoa_stamp_axis(session(3, { rate: 12000 }), { rate: 12000 });
    assert.strictEqual(st.t.length, 0, 'the first block is partial, two more cannot be fitted');
    assert.strictEqual(ctx.tdoa_axis_accept(st), 'no samples');
}

// ---- two stations, two different weeks ----
{
    // A GPS week boundary between two sessions: the stamps of one run up to 604800
    // and the other's start again from 0, so unaligned they look 604800 s apart. The
    // builder unwraps each axis internally; tdoa_week_align() puts the two axes in
    // the same week.
    const o = { rate: 12000, ages: function (b) { return b % 8; } };
    const before = ctx.tdoa_stamp_axis(session(241, Object.assign({ t0: CFG.week_sec - 4 }, o)), { rate: 12000 });
    const after = ctx.tdoa_stamp_axis(session(241, Object.assign({ t0: 0 }, o)), { rate: 12000 });
    assert.ok(before.t.length > 0 && after.t.length > 0);
    assert.ok(before.t[before.t.length - 1] > CFG.week_sec,
        `the first session axis already runs across the boundary: ${before.t[before.t.length - 1]}`);
    // the axis is in GPS seconds, not seconds-from-an-arbitrary-zero: a session in
    // the second half of a week must not be slid down a whole week by the unwrapping
    assert.ok(Math.abs(before.t[0] - (CFG.week_sec - 4 + NBS / 12000)) < 1e-6,
        `the axis starts at the stamp it was given: ${before.t[0]}`);

    const naive = ctx.tdoa_common_span([ before, after ]);
    assert.ok(naive === null, 'unaligned, the two sessions have no time in common at all');

    const utc = CFG.week_sec;		// any time within half a week of either session
    ctx.tdoa_week_align([ before, after ], utc);
    assert.strictEqual(after.week_offset, 1, 'the later session is put in the later week');
    assert.ok(before.week_offset === undefined, 'the one already in that week is left alone');
    const span = ctx.tdoa_common_span([ before, after ]);
    assert.ok(span.t1 - span.t0 > 6 && span.t1 - span.t0 < 6.5,
        `aligned, they share the 6.2 s at the boundary: ${span.t1 - span.t0}`);

    // and a session already near `utc` is not shifted at all
    const same = ctx.tdoa_stamp_axis(session(241, Object.assign({ t0: 300000 }, o)), { rate: 12000 });
    const t_before = same.t[0];
    ctx.tdoa_week_align([ same ], 300000.5);
    assert.strictEqual(same.t[0], t_before, 'an axis already in the right week is left alone');

    // the choice of week tolerates a clock that is wrong by hours, because the
    // tolerance is half a week: 12 h either way of the boundary still lands on the
    // same answer
    for (const skew_h of [ -12, 12 ]) {
        const b2 = ctx.tdoa_stamp_axis(session(241, Object.assign({ t0: CFG.week_sec - 4 }, o)), { rate: 12000 });
        const a2 = ctx.tdoa_stamp_axis(session(241, Object.assign({ t0: 0 }, o)), { rate: 12000 });
        ctx.tdoa_week_align([ b2, a2 ], CFG.week_sec + skew_h * 3600);
        assert.strictEqual(a2.week_offset, 1, `${skew_h} h of clock error still chooses the same week`);
        assert.strictEqual(b2.week_offset, undefined);
    }
}

// ---- what the group as a whole is allowed to do ----
{
    // two stations on the same second, one of them started 20 blocks later: the
    // common part begins 20 blocks into the first station's samples and at the
    // start of the second one's
    const a = ctx.tdoa_stamp_axis(session(41, { rate: 12000, t0: 300000, ages: b => b % 4 }), { rate: 12000 });
    const b = ctx.tdoa_stamp_axis(session(21, { rate: 12000, t0: 300000 + 20 * NBS / 12000, ages: b2 => b2 % 4 }), { rate: 12000 });
    a.name = 'A'; b.name = 'B';
    const span = ctx.tdoa_common_span([ a, b ]);
    assert.ok(span, 'they do have a common interval');
    assert.deepStrictEqual(Array.from(span.start), [ 20 * NBS, 0 ], `${span.start}`);
    assert.ok(Math.abs(span.overlap_s[0] - 20 * NBS / 12000) < 1 / 12000 &&
              Math.abs(span.overlap_s[1] - 20 * NBS / 12000) < 1 / 12000,
        `both have ${span.overlap_s[0]} s in common`);
    assert.strictEqual(span.samples, 20 * NBS);

    // A pair is refused before anything else is looked at: two stations put the
    // transmitter on a hyperbola, which tdoa_solve_position fits exactly (cost 0,
    // ndf 0) while the position on it is arbitrary. The reference's own 2017
    // recordings are that case -- one of its three stations is unusable, and the
    // surviving pair put the fix 507 km from DCF77 with a cost of zero.
    assert.ok(ctx.tdoa_group_accept([ a, b ], span).indexOf('fewer than three receivers') === 0,
        `${a.name} + ${b.name} only`);

    // 0.85 s of it is not enough windows to average over. Every station of the
    // group is named with the same figure, because the number is the width of the
    // interval all of them share, not the length of each recording
    const nb = 1 + Math.ceil(12000 * 12 / NBS);
    const z = ctx.tdoa_stamp_axis(session(nb, { rate: 12000, t0: 300000, ages: qz => qz % 4 }), { rate: 12000 });
    z.name = 'Z';
    const why = ctx.tdoa_group_accept([ a, b, z ], ctx.tdoa_common_span([ a, b, z ]));
    assert.ok(why.indexOf('less than 10 s in common') === 0, why);
    assert.ok(why.indexOf('A ') > 0 && why.indexOf('B ') > 0 && why.indexOf('Z ') > 0, why);

    // long enough, the group is accepted
    const c = ctx.tdoa_stamp_axis(session(nb, { rate: 12000, t0: 300000, ages: q => q % 4 }), { rate: 12000 });
    const d = ctx.tdoa_stamp_axis(session(nb, { rate: 12000, t0: 300000, ages: q2 => q2 % 4 }), { rate: 12000 });
    c.name = 'C'; d.name = 'D';
    assert.strictEqual(ctx.tdoa_group_accept([ c, d, z ], ctx.tdoa_common_span([ c, d, z ])), null);

    // a receiver in a different sample-rate mode is not on the same grid at all: the
    // reference resamples it, which is not implemented here, so the group has to be
    // refused rather than quietly correlating 12 kHz against 20.25 kHz
    const e = ctx.tdoa_stamp_axis(session(1 + Math.ceil(20250 * 12 / NBS), { rate: 20250, t0: 300000, ages: q3 => q3 % 4 }), { rate: 20250 });
    e.name = 'E';
    const why2 = ctx.tdoa_group_accept([ c, d, e ], ctx.tdoa_common_span([ c, d, e ]));
    assert.ok(why2 && why2.indexOf('sample rates differ') === 0, `rate mismatch: ${why2}`);
    assert.ok(why2.indexOf('E 20250') > 0, `and it names the station: ${why2}`);
}

// ---- a hole in a stream must not be correlated across ----
{
    // A broadband signal, so the correlation peak is narrow and the delay is
    // checkable to well under a sample. Blocks are cut out of one continuous
    // sequence: a tone whose phase restarts at every block boundary is not one
    // signal at all, and its correlation peak says so by moving around.
    function lcg(seed) {
        var s = seed >>> 0;
        return function () {
            // 32-bit multiplies only: s * 1103515245 is larger than 2^53, so the
            // low bits are not what a 32-bit generator would produce and the
            // "noise" comes out correlated
            s = (Math.imul(s, 1103515245) + 12345) >>> 0;
            return ((s >>> 8) & 0xffffff) / 0x1000000 - 0.5;
        };
    }
    function blocks_of(gen, n, holes) {
        const out = [];
        for (let b = 0; b < n; b++) {
            const re = new Float64Array(NBS), im = new Float64Array(NBS);
            for (let i = 0; i < NBS; i++) { re[i] = gen(); im[i] = gen(); }
            const g = Math.floor(500000 + b * NBS / 12000), ns = Math.round(((b * NBS / 12000) % 1) * 1e9);
            const h = (holes || {})[b];
            if (h === 'unstamped') out.push({ re, im, last: 0, gpssec: 0, gpsnsec: 0 });
            else out.push({ re, im, last: h === 'stale' ? 255 : b % 4, gpssec: 500000 + b * NBS / 12000 > g ? g : g, gpsnsec: Math.round((500000 + b * NBS / 12000 - g) * 1e9) });
        }
        return out;
    }
    const rate = 12000, win = 1200, delay = 137;
    // the same sequence for both stations: two different seeds are two unrelated
    // signals, and the peak their correlation finds is whatever the noise says
    function stream(holes, shift) {
        const gen = lcg(0x5eed);
        const st = ctx.tdoa_stamp_axis(blocks_of(gen, 11, holes), { rate: 12000 });
        // shift the samples by `shift` without touching the stamps: the second
        // station hears the same wavefront `shift` samples later
        const re = new Float64Array(st.re.length), im = new Float64Array(st.im.length);
        for (let i = shift; i < st.re.length; i++) { re[i] = st.re[i - shift]; im[i] = st.im[i - shift]; }
        return { re, im, t: st.t, fs: st.fs };
    }
    const clean_a = stream({}, 0);
    const clean_b = stream({}, delay);
    assert.ok(isFinite(clean_a.fs) && Math.abs(clean_a.fs - 12000) < 1e-3, `fs ${clean_a.fs}`);
    const plain = ctx.tdoa_pair_lags(clean_a, clean_b, { win_samples: win, range_s: 0.02 });
    assert.strictEqual(plain.lag_s.length, 4, `four windows of ${win} samples`);
    // b is the delayed stream, and r = sum a[n+lag] conj(b[n]) peaks when a's index
    // catches up with b's, i.e. at lag = -delay
    const want = -delay / 12000;
    for (const l of plain.lag_s)
        assert.ok(Math.abs(l - want) < 1e-6, `the delay is recovered: ${l} vs ${want}`);

    // The same pair with one block of the first stream dropped: blocks[k] is kept
    // block k-1, so dropping block 4 leaves samples 1536..2047 without a time, in
    // the middle of the window that starts at 1200. Both of that window's own
    // samples are stamped, so only looking at every sample in the window can see it
    // -- and correlating across it would return a delay for a signal that was never
    // continuous there.
    const hole_a = stream({ 4: 'stale' }, 0);
    assert.strictEqual(hole_a.t.length, clean_a.t.length, 'the gap keeps the samples in place');
    const holed = ctx.tdoa_pair_lags(hole_a, clean_b, { win_samples: win, range_s: 0.02 });
    assert.strictEqual(holed.lag_s.length, 3, `${holed.lag_s.length} windows survived`);
    assert.strictEqual(holed.skipped.hole, 1, `the window with a hole inside it: ${JSON.stringify(holed.skipped)}`);
    assert.strictEqual(holed.skipped.no_time, 0, JSON.stringify(holed.skipped));
    for (const l of holed.lag_s)
        assert.ok(Math.abs(l - want) < 1e-6, `and still measured the same delay: ${l} vs ${want}`);

    // and a gap sitting on a window boundary is refused as well: dropping block 8
    // takes samples 3584..4095, so the third window's last sample has no time and
    // the endpoint test refuses it. The window after that one is not started at
    // index 3600 inside the gap -- the windows are laid out on absolute time, and
    // the first window wholly after the gap would need samples 4096..5295, which
    // run past the end of the session -- so it is refused as short, and only two
    // windows are left.
    const edge_a = stream({ 8: 'stale' }, 0);
    const edged = ctx.tdoa_pair_lags(edge_a, clean_b, { win_samples: win, range_s: 0.02 });
    assert.strictEqual(edged.lag_s.length, 2, `${edged.lag_s.length} windows survived`);
    assert.strictEqual(edged.skipped.no_time, 1, JSON.stringify(edged.skipped));
    assert.strictEqual(edged.skipped.hole, 0, JSON.stringify(edged.skipped));
    assert.strictEqual(edged.skipped.short, 1, JSON.stringify(edged.skipped));
    for (const l of edged.lag_s)
        assert.ok(Math.abs(l - want) < 1e-6, `and still measured the same delay: ${l} vs ${want}`);
}

// A receiver that retunes mid-session, or whose composer restarts, moves the phase
// of what is being correlated while leaving the stamps correct. The collector marks
// such a block `discont` (web/extensions/TDoA/tdoa_collect.js sets it from
// SND_FLAG_NEW_FREQ / SND_FLAG_RESTART), and the axis has to make it a gap: the
// samples are still there, but a correlation window straddling the change averages
// two different signals and still reports a single delay.
{
    let seed = 0xb00b;
    const noise = () => ((seed = (Math.imul(seed, 1103515245) + 12345) >>> 0) / 4294967296 - 0.5);

    function blocks(hole_at) {
        const out = [];
        for (let b = 0; b < 12; b++) {
            const re = new Float64Array(NBS), im = new Float64Array(NBS);
            for (let i = 0; i < NBS; i++) { re[i] = noise(); im[i] = noise(); }
            const sec = 500000 + b * NBS / 12000;
            const blk2 = { re, im, last: b % 4, gpssec: Math.floor(sec), gpsnsec: Math.round((sec % 1) * 1e9) };
            if (b === hole_at) blk2.discont = true;
            out.push(blk2);
        }
        return out;
    }

    const st = ctx.tdoa_stamp_axis(blocks(6), { rate: 12000 });
    assert.strictEqual(st.dropped.discont, 1, JSON.stringify(st.dropped));
    assert.strictEqual(st.dropped.stale, 0, JSON.stringify(st.dropped));
    let nan = 0;
    for (let i = 0; i < st.t.length; i++) if (st.t[i] !== st.t[i]) nan++;
    assert.strictEqual(nan, NBS, `${nan} samples without a time, expected one block`);
    // the rest of the session is still one session at the right rate
    assert.ok(isFinite(st.fs) && Math.abs(st.fs - 12000) < 1, `fs ${st.fs}`);
    assert.ok(st.peak > 0, 'and it is not silent');

    // an unmarked session of the same shape has no gap at all, so the gap above is
    // the mark doing its job rather than the stamps
    const plain = ctx.tdoa_stamp_axis(blocks(-1), { rate: 12000 });
    assert.strictEqual(plain.dropped.discont, 0, JSON.stringify(plain.dropped));
    for (let i = 0; i < plain.t.length; i++)
        assert.ok(plain.t[i] === plain.t[i], `sample ${i} unexpectedly without a time`);
}

console.log('iq block stamps -> sample axis tests passed');
