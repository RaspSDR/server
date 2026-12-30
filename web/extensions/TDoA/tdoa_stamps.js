// Turning the IQ blocks a receiver sends into a stream whose every sample has a
// time, which is the only thing a TDoA measurement is made of.
//
// The server puts a GPS second in the header of each IQ block (snd_pkt_iq_t in
// rx/rx_sound.h: gpssec/gpsnsec and the age of the position solution the second
// was measured against). Between the block stamps, samples are assumed to be
// taken at a constant rate, so a stream becomes a time axis by measuring that
// rate from the stamps and interpolating. Everything that can go wrong with a
// receiver's clock -- no fix, a stale fix, a session that spans the boundary of
// the GPS week, stamps that jump -- has to be found here, because the correlation
// itself cannot see it: two streams whose axes are a second apart correlate
// perfectly and put the transmitter a second times the speed of light away.
//
// The pure-JS half of the reference's m/tdoa_read_data.m and
// m/proc_kiwi_iq_wav.m. It runs in a browser and in a Node vm (tests/
// test_tdoa_stamps.js), and against the reference's own recorded sessions (tests/
// test_tdoa_reference_iq.js).
//
// Deliberate departures from the reference, both because they silently corrupt a
// result rather than report one:
//
// - Its "sample rate error" is reported as gpsfix == 253, because it builds that
//   answer by setting the median sample rate to 253 -- which is also a valid
//   position-solution age. Here the two are separate fields.
// - It splices over blocks it drops: keeping only the blocks with a usable fix
//   leaves the surviving samples adjacent on the axis even when the dropped block
//   was in the middle, so a one-second correlation window can average two pieces
//   of the wavefront that are not 1 s apart. Here dropped blocks stay in place as
//   a gap (NaN times) and tdoa_pair_lags() refuses any window that is not
//   contiguous end to end.
// - Its axis is not unwrapped at the boundary of the GPS week, which the server
//   applies to every stamp (rx/iq_stamp.h), so a session crossing it is rejected
//   by the max|diff(t)| check. Here it is unwrapped.

var tdoa_stamps = {
	block_samples: 512,

	// a block whose position solution was this old or older carries nothing
	// usable: 255 is the "no fix" the receiver sends, and IQ_STAMP_MAX_SOLUTION_AGE
	// keeps every real age below it
	max_solution_age: 255,

	// the rate is measured from the stamps; with fewer intervals than this there
	// is no rate to trust
	min_rate_intervals: 3,

	// a step in the axis larger than this many sample periods means the axis and
	// the samples disagree somewhere
	max_axis_step: 2,

	// seconds in a GPS week, the modulus every stamp is taken with
	week_sec: 604800,

	// keep going when part of the session has no fix, leaving a gap, instead of
	// rejecting the whole session
	tolerate_gaps: false,

	// a station with less of this than seconds in common with the others cannot
	// contribute a usable number of one-second windows; the reference uses 10
	min_overlap_s: 10,

	// two receivers more than this fraction apart in measured sample rate are not
	// on the same grid at all (one of them is in a different rate mode), and
	// correlating them without resampling is meaningless
	max_rate_mismatch: 0.1,

	// how far a session's own measured rate may be from the rate it was opened at.
	// Much tighter than max_rate_mismatch, because the nominal rate is not a second
	// measurement of the same thing: a receiver on a GPS-corrected clock is within a
	// few parts per million of it (12001.05 Hz measured against a 12001 Hz session,
	// on the reference's recordings), so a difference of even a tenth of a percent
	// says the stamps and the samples are not describing the same clock.
	max_rate_error: 1e-3,

	// fewer blocks than this cannot produce an interval to measure
	min_blocks: 3,

	// the rate the session was opened at. It is used only to recognise stamps that
	// disagree with the samples between them; the axis itself is always built from
	// the measured rate, because the nominal one is exactly what a receiver off its
	// GPS lock does not have. 0 turns the check off.
	rate: 0
};

// blocks: [{ re, im, last, gpssec, gpsnsec }] in the order received, each of
// tdoa_stamps.block_samples complex samples (the first is usually partial and is
// dropped, as the reference does). A block the collector marks `discont` is one
// where the demodulator changed underneath the samples -- the receiver retuned, or
// its composer restarted -- so the stamps still name the right second but the
// phase of the signal does not continue across it. Those become gaps like any
// other unusable block.
//
// Returns { re, im, t, fs, rate_intervals, solution_age, gaps, dropped }:
// re/im/t are one entry per sample, t is NaN where a block was dropped, fs is the
// rate measured from the stamps (not the rate the session was opened at, which is
// what the ADC actually did only when the clock is locked), and solution_age is
// the oldest position solution any block in the session was stamped against.
function tdoa_stamp_axis(blocks, opts)
{
	var o = {}, k;
	for (k in tdoa_stamps) o[k] = tdoa_stamps[k];
	for (k in (opts || {})) o[k] = opts[k];

	var nbs = o.block_samples;
	var out = { re: new Float64Array(0), im: new Float64Array(0), t: new Float64Array(0),
	            fs: NaN, rate: o.rate, rate_intervals: 0, solution_age: 0, gaps: 0, segments: 0,
	            peak: 0, anchors: 0, anchors_dropped: 0, anchor_blocks: [], rates: [],
	            dropped: { partial: 0, stale: 0, unstamped: 0, discont: 0 } };

	// the first block is partial: a session starts mid-block, and its samples are
	// not on the grid the rest of it is
	var x = (blocks || []).slice(1);
	out.dropped.partial = (blocks || []).length - x.length;
	if (x.length < o.min_blocks) return out;

	var oldest = 0, usable = [];
	for (var i = 0; i < x.length; i++) {
		if (x[i].last > oldest) oldest = x[i].last;
		if (x[i].discont) { out.dropped.discont++; usable.push(false); continue; }
		if (x[i].last >= o.max_solution_age) { out.dropped.stale++; usable.push(false); continue; }
		// the server's "no stamp" marker: gpssec 0 with gpsnsec 0 is not a second,
		// it is the absence of one (iq_stamp_header() in rx/iq_stamp.h)
		if (x[i].gpssec === 0 && x[i].gpsnsec === 0) { out.dropped.unstamped++; usable.push(false); continue; }
		usable.push(true);
	}
	out.solution_age = oldest;

	// Stamps are seconds within the current GPS week, so a session crossing the
	// boundary reads as one huge step backwards. Unwrap on the assumption that no
	// real step is more than half a week; the errors that are bigger than that are
	// the outlier pass below removes.
	// prev starts as NaN, not null: `prev === prev` is the "is there a previous
	// stamp" test, and null passes it, which would compare the first stamp of the
	// session against zero and shift the whole axis by a week for any session in the
	// second half of one
	var ts = [], week = 0, prev = NaN;
	for (i = 0; i < x.length; i++) {
		if (!usable[i]) { ts.push(NaN); continue; }
		var s = x[i].gpssec + 1e-9 * x[i].gpsnsec;
		if (prev === prev) {			// not the first usable stamp of the session
			if (s < prev - o.week_sec / 2) week += o.week_sec;
			else if (s > prev + o.week_sec / 2) week -= o.week_sec;
		}
		prev = s;
		ts.push(s + week);
	}

	// A fresh position solution makes the reported age drop, which is how the
	// reference finds the points where the clock was re-anchored: between two of
	// them the rate is one number, and it is measured from those two stamps.
	var idx = [];
	for (i = 1; i < x.length; i++)
		if (usable[i] && usable[i-1] && x[i].last - x[i-1].last < 0) idx.push(i-1);

	// an axis needs an interval, so make one out of what is there: the first usable
	// stamp and the last usable stamp, when nothing re-anchored in between
	idx = tdoa_complete_anchors(idx, usable, x.length, o);

	// Stamps that disagree with their neighbours by more than a sample period are
	// thrown away, in pairs, exactly as tdoa_read_data does: the receiver's clock
	// was corrected without a fresh solution, so a stretch of the session is
	// described by the wrong rate.
	var dropped_anchors = 0, fake = false;

	// The outlier pass judges each stamp interval against the rate the session was
	// opened at. If the intervals as a whole already contradict that rate, that
	// judge is meaningless -- every interval looks broken, and the real finding is
	// the contradiction itself. Say that instead, and leave the anchors alone.
	var r0 = [], q0;
	for (q0 = 1; q0 < idx.idx.length; q0++) {
		var v = nbs * (idx.idx[q0] - idx.idx[q0-1]) / (ts[idx.idx[q0]] - ts[idx.idx[q0-1]]);
		if (v === v) r0.push(v);
	}
	r0.sort(function(u,v){ return u-v; });
	if (o.rate > 0 && r0.length && Math.abs(r0[r0.length >> 1] / o.rate - 1) > o.max_rate_error)
		out.rate_contradiction = r0[r0.length >> 1];

	var kept = idx.idx;
	if (!out.rate_contradiction) kept = tdoa_drop_outlier_stamps(x, ts, idx.idx, o);
	dropped_anchors = idx.idx.length - kept.length;
	// the same repair again: dropping outliers can leave one anchor or none, and an
	// axis needs a pair (this is the second make_complete of the reference)
	idx = tdoa_complete_anchors(kept, usable, x.length, o);
	if (idx.fake) fake = true;
	if (idx.idx.length < 2) return out;
	idx = idx.idx;
	out.anchors = idx.length; out.anchors_dropped = dropped_anchors; out.anchor_blocks = idx.slice();
	out.fake_anchors = fake;

	var fs_of = function(q) { return nbs * (idx[q] - idx[q-1]) / (ts[idx[q]] - ts[idx[q-1]]); };

	// Fill the flat arrays segment by segment. Segment q runs from the stamp at
	// idx[q-1] up to the one at idx[q], at the rate those two imply.
	var total = x.length * nbs, re = new Float64Array(total), im = new Float64Array(total), t = new Float64Array(total);
	var at = 0, rates = [], segs = 0;

	// before the first anchor there is no interval to measure, so the rate of the
	// first real interval is extrapolated backwards, and the axis has to end one
	// sample before that anchor's stamp
	if (idx[0] > 0) {
		var f0 = fs_of(1), q0 = 0;
		var st = ts[idx[0]] - nbs * idx[0] / f0;
		for (var b = 0; b < idx[0]; b++, q0++) {
			for (var s = 0; s < nbs; s++, at++) {
				re[at] = x[b].re[s]; im[at] = x[b].im[s];
				t[at] = usable[b]? st + (nbs * q0 + s) / f0 : NaN;
			}
		}
	}
	for (var q = 1; q < idx.length; q++) {
		var f = fs_of(q);
		rates.push(f); segs++;
		var k2 = 0;
		for (b = idx[q-1]; b < idx[q]; b++, k2++) {
			for (s = 0; s < nbs; s++, at++) {
				re[at] = x[b].re[s]; im[at] = x[b].im[s];
				t[at] = usable[b]? ts[idx[q-1]] + (nbs * k2 + s) / f : NaN;
			}
		}
	}
	// and forward from the last anchor to the end of the session
	var fl = rates[rates.length - 1], k3 = 0;
	for (b = idx[idx.length-1]; b < x.length; b++, k3++) {
		for (s = 0; s < nbs; s++, at++) {
			re[at] = x[b].re[s]; im[at] = x[b].im[s];
			t[at] = usable[b]? ts[idx[idx.length-1]] + (nbs * k3 + s) / fl : NaN;
		}
	}

	out.re = re; out.im = im; out.t = t; out.rate_intervals = rates.length;
	for (i = 0; i < t.length; i++) {
		if (!(t[i] === t[i])) { out.gaps++; continue; }
		var am = re[i] < 0 ? -re[i] : re[i], bm = im[i] < 0 ? -im[i] : im[i];
		if (am > out.peak) out.peak = am;
		if (bm > out.peak) out.peak = bm;
	}

	// the median rate, so one wrong interval cannot set the scale of the whole
	// session. This is reported whatever the interval count is; whether the count is
	// enough to trust it is the caller's decision in tdoa_axis_accept().
	rates.sort(function(u,v){ return u-v; });
	out.fs = rates.length? rates[rates.length >> 1] : NaN;
	out.rates = rates;
	out.segments = segs;
	return out;
}

/**
 * An axis needs at least a pair of anchors, so when the fresh-solution anchors (or
 * what the outlier pass leaves of them) do not make a pair, the first and last
 * usable stamps are used as anchors instead. `fake` says that happened, because an
 * axis built that way has no interval inside it that could contradict its rate.
 */
function tdoa_complete_anchors(idx, usable, n, o)
{
	var first = -1, last = -1;
	for (var i = 0; i < n; i++) if (usable[i]) { if (first < 0) first = i; last = i; }
	if (first < 0 || n < 2) return { idx: idx, fake: false };

	if (idx.length === 0) { idx = [ first, last ]; return { idx: idx, fake: true }; }
	if (idx.length === 1) {
		if (last - idx[0] > idx[0] - first) idx.push(last); else idx.unshift(first);
		return { idx: idx, fake: true };
	}
	return { idx: idx, fake: false };
}

// The reference's outlier pass over the anchor indices: an anchor whose stamp does
// not agree with the previous one by the number of blocks between them, at the
// session's rate, is bad, and everything between two bad ones is dropped.
function tdoa_drop_outlier_stamps(x, ts, idx, o)
{
	if (!(o.rate > 0)) return idx.slice();	// nothing to measure the stamps against
	var bad = [];
	for (var i = 1; i < idx.length; i++) {
		var dt = ts[idx[i]] - ts[idx[i-1]];
		var expect = o.block_samples * (idx[i] - idx[i-1]);
		if (!(Math.abs(dt * o.rate - expect) > 1)) continue;	// NaN counts as bad
		bad.push(i-1);
	}
	var keep = idx.slice();
	for (i = 0; i < bad.length; i += 2) {
		var from = bad[i] + 1, to = (i + 1 < bad.length)? bad[i+1] + 1 : idx.length - 1;
		for (var q = from; q <= to && q < idx.length; q++) keep[q] = -1;
	}
	var out = [];
	for (q = 0; q < idx.length; q++) if (keep[q] >= 0) out.push(keep[q]);
	return out;
}

// Why this stream cannot be used, or null if it can. The reason is a string
// because the operator has to be told which of the four things is wrong: the
// receiver has no fix, its fix is old, its stamps do not describe its sample rate,
// or the session is too short to measure anything.
function tdoa_axis_accept(stream, opts)
{
	var o = {}, k;
	for (k in tdoa_stamps) o[k] = tdoa_stamps[k];
	for (k in (opts || {})) o[k] = opts[k];

	if (!stream || stream.t.length === 0) return 'no samples';
	if (stream.solution_age >= o.max_solution_age && !o.tolerate_gaps)
		return 'part of the session arrived without a GNSS fix';
	if (!(stream.peak > 0)) return 'the stream is silent';

	// The rate the stamps describe has to be the rate the session was opened at. A
	// receiver whose ADC is not corrected to GPS runs at its own rate, which is not
	// on the grid the other receivers are on, and stamps that have been corrected
	// without an anchor to show it describe a rate that is not the sample rate
	// either. Both come back here as the same contradiction.
	var nominal = (opts && opts.rate > 0)? opts.rate : stream.rate;
	if (nominal > 0 && isFinite(stream.fs) && Math.abs(stream.fs / nominal - 1) > o.max_rate_error)
		return 'the stamps measure ' + stream.fs.toFixed(3) + ' Hz, the session was opened at ' +
		       nominal.toFixed(3) + ' Hz';

	if (!(stream.rate_intervals >= o.min_rate_intervals))
		return 'too few usable stamp intervals to measure the sample rate: ' + stream.rate_intervals;

	var maxd = 0;
	for (var i = 1; i < stream.t.length; i++) {
		if (!(stream.t[i] === stream.t[i]) || !(stream.t[i-1] === stream.t[i-1])) continue;
		var d = Math.abs(stream.t[i] - stream.t[i-1]);
		if (d > maxd) maxd = d;
	}
	if (maxd > o.max_axis_step / stream.fs)
		return 'the sample axis steps ' + maxd.toFixed(6) + ' s, more than ' +
		       (o.max_axis_step / stream.fs).toFixed(6) + ' s at ' + stream.fs.toFixed(3) + ' Hz';
	return null;
}

// The stamps are seconds within the current GPS week, so two streams are only
// comparable once they are known to be in the same week. `utc_sec` is the time the
// session was taken to within a few hours; the offset that puts it in the nearest
// week is added to the axis, so a session that started before the boundary and one
// that started after it end up on the same scale.
//
// Leap seconds are deliberately not applied. The only thing being chosen here is
// which multiple of a week, and the tolerance is half a week: the GPS/UTC offset is
// tens of seconds, and it shifts both streams by the same amount anyway, which
// cancels in a time difference.
function tdoa_week_align(streams, utc_sec)
{
	var week = tdoa_stamps.week_sec, aligned = 0;
	for (var i = 0; streams && i < streams.length; i++) {
		var t = streams[i].t;
		if (!t || t.length === 0) continue;
		var first = NaN;
		for (var q = 0; q < t.length; q++) if (t[q] === t[q]) { first = t[q]; break; }
		if (!(first === first)) continue;
		var k = Math.round((utc_sec - first) / week);
		if (k === 0) { aligned++; continue; }
		for (q = 0; q < t.length; q++) if (t[q] === t[q]) t[q] += k * week;
		streams[i].week_offset = k;
		aligned++;
	}
	return aligned;
}

/**
 * The interval every stream in the group covers, and where that starts in each
 * stream's own arrays. A stream that started late or ended early contributes
 * fewer windows rather than making the others shift, and the seconds each one
 * has in common with the rest is reported so the caller can refuse the group.
 */
function tdoa_common_span(streams, opts)
{
	var o = {}, k;
	for (k in tdoa_stamps) o[k] = tdoa_stamps[k];
	for (k in (opts || {})) o[k] = opts[k];

	var t0 = -Infinity, t1 = Infinity;
	for (var i = 0; streams && i < streams.length; i++) {
		var t = streams[i].t, first = NaN, last = NaN, q;
		for (q = 0; q < t.length; q++) if (t[q] === t[q]) { first = t[q]; break; }
		for (q = t.length - 1; q >= 0; q--) if (t[q] === t[q]) { last = t[q]; break; }
		if (!(last === last)) return null;
		if (first > t0) t0 = first;
		if (last < t1) t1 = last;
	}
	if (!(t1 > t0)) return null;

	var span = { t0: t0, t1: t1, start: [], stop: [], overlap_s: [] };
	for (i = 0; i < streams.length; i++) {
		t = streams[i].t;
		var s2 = 0;
		while (s2 < t.length && !(t[s2] === t[s2] && t[s2] >= t0)) s2++;
		var e2 = t.length;
		while (e2 > s2 && !(t[e2-1] === t[e2-1] && t[e2-1] <= t1)) e2--;
		span.start.push(s2);
		span.stop.push(e2);
		span.overlap_s.push((e2 - s2) / (streams[i].fs > 0? streams[i].fs : 1));
	}
	span.samples = Infinity;
	for (i = 0; i < streams.length; i++) if (span.stop[i] - span.start[i] < span.samples)
		span.samples = span.stop[i] - span.start[i];
	return span;
}

/**
 * Why this group of streams cannot be TDoA'd together, or null. Each reason names
 * the station it is about, because the operator's next action is to look at that
 * receiver.
 */
function tdoa_group_accept(streams, span, opts)
{
	var o = {}, k;
	for (k in tdoa_stamps) o[k] = tdoa_stamps[k];
	for (k in (opts || {})) o[k] = opts[k];

	// Three is the minimum, not two: a pair of stations constrains the transmitter
	// to a hyperbola, and tdoa_solve_position fits that exactly (chi2/ndf 0 with
	// ndf 0) while the position it prints is arbitrary. Measured on the reference's
	// 2017 recordings, where one of the three stations was unusable: the surviving
	// pair gave a fix 507 km from the transmitter being located, with a cost of 0.
	// Refusing here is what stops that number reaching the map.
	if (!streams || streams.length < 3) return 'fewer than three receivers';
	if (!span) return 'the receivers have no time in common';

	var i, short = [], mismatch = [];
	for (i = 0; i < streams.length; i++)
		if (span.overlap_s[i] < o.min_overlap_s) short.push(streams[i].name + ' ' + span.overlap_s[i].toFixed(2) + ' s');
	if (short.length) return 'less than ' + o.min_overlap_s + ' s in common: ' + short.join(', ');

	var fs0 = Infinity;
	for (i = 0; i < streams.length; i++) if (streams[i].fs < fs0) fs0 = streams[i].fs;
	for (i = 0; i < streams.length; i++)
		if (Math.abs(streams[i].fs / fs0 - 1) > o.max_rate_mismatch)
			mismatch.push(streams[i].name + ' ' + streams[i].fs.toFixed(3) + ' Hz');
	if (mismatch.length)
		return 'sample rates differ by more than ' + (100 * o.max_rate_mismatch).toFixed(0) +
		       '%: ' + mismatch.join(', ');
	return null;
}
