// TDoA computed here, in the browser, from the IQ streams of two or more
// receivers.
//
// Nothing in this file touches the DOM, a socket or a timer, so the whole
// computation can be run -- and pinned -- outside a browser (tests/
// test_tdoa_dsp.js loads it in a Node vm). The acquisition half lives in
// tdoa_client.js; keeping the two apart is what lets the arithmetic be tested at
// all, and the arithmetic is the part that decides whether a fix is real.
//
// This replaces the remote TDoA service. The Kiwi network has always handed this
// job to tdoa.server, which connected to each receiver as "TDoA_service",
// recorded IQ, ran the correlation in Octave (github.com/jks-prv/TDoA) over a
// socket and returned the answer. The browser is already holding everything that
// computation needs: the IQ of each receiver, the GPS second of every block of
// it, and a position for each station. The correlation is a few FFTs and a search
// over a few tens of thousands of map points, which is browser-sized work.
//
// What it needs from the receivers is exactly what init/sample_clock.cpp and
// rx/iq_stamp.h provide: samples on a grid whose named second is the second the
// samples were taken. Two streams whose stamps are internally consistent but
// seconds apart in absolute terms correlate perfectly and put the transmitter
// nowhere sensible, so the stamp work is a precondition of this, not an
// optimization of it.
//
// The method follows the reference implementation: a one-second correlation
// window per pair, a +-20 ms search for the peak around the offset the stamps
// already imply, median-plus-sigma outlier rejection over the per-window results,
// and a search over the map for the position that explains all the pairwise
// differences at once.
//
// Deliberate departures, each noted where it is made:
//
// - tdoa_sinc_peak() replaces the reference's least-squares quadratic through
//   five samples of the correlation peak. That fit is biased by a fraction of a
//   sample depending on where the true maximum falls between the samples, which
//   is tens of microseconds of path error and does not cancel between the pairs
//   of a station group; tdoa_sinc_peak's comment has the measured numbers.
// - tdoa_pair_lags() lays its windows out on absolute time instead of pairing
//   index i of one stream with index i of the other, so the lags do not depend on
//   where the caller happened to start each stream.
// - its station distances use acos of a dot product, which loses most of its
//   significant digits for the small angles a receiver group actually spans, so
//   the equivalent haversine form is used;
// - its ambiguity resolution (tdoa_cluster_lags/tdoa_verify_lags, which pick
//   between several candidate lags per pair and drop stations combinatorially) is
//   not reproduced. This reports one mean lag per pair with its spread, and flags
//   a pair whose window results are clearly bimodal instead of silently choosing
//   between them.

var tdoa_dsp = {
	// speed of light and the spherical-earth radius, in metres, as the reference
	// uses them (it corrects neither; both are good to well under a kilometre over
	// the baselines a receiver group has)
	C_M_PER_S: 299792458,
	EARTH_RADIUS_M: 6371e3,

	// peak_search defaults, as in proc_tdoa_kiwi.m
	win_samples: 0,		// 0 means "one second of the stream's own rate"
	range_s: 0.020,		// how far from the stamp-implied offset a peak may sit
	fit_points: 5,		// points through the peak the reference fits

	// the sub-sample position comes from the bandlimited maximum of the
	// correlation, not from a polynomial through fit_points samples of it:
	// correlation samples around the peak used for that, and how many
	// golden-section steps locate the maximum (20 steps bracket 1e-3 samples,
	// which is 83 ns of path and 25 m at the speed of light)
	//
	// fit_width is measured, not guessed. On an analytic bandlimited peak the
	// bias is 0.0118 samples at 8, 0.0031 at 32 and 0.0015 at 64, so past 32 the
	// synthetic cases stop improving. On the reference's own recorded DCF77 IQ
	// (the 2020 HB9ODP/JO51xl/pa0rdt trio, 12000-sample windows) the peak is
	// broad instead, and the width is what decides how much of it is used:
	// the per-window spread over the three pairs is 24.9/1.4/21.9 us at 16,
	// 19.2/2.0/16.8 at 32, 10.0/3.1/8.6 at 64 and 5.3/3.1/4.0 at 128 us, while
	// the position error against the DCF77 transmitter is 2995 m at 16,
	// 1928 m at 32, 927 m at 64 and 1378 m at 128 m. The reference's own
	// polynomial fit on the same recordings gives 4.6/4.1/2.7 us and 929 m, so
	// 64 is the width at which this reproduces it; wider starts finding the
	// shoulder of a neighbouring correlation lobe instead.
	fit_width: 64,
	refine_steps: 20,

	min_peak: 0.0,		// drop a window whose best |r| is below this (0 = never;
				// the caller can raise it once it knows how weak
				// its signals are)
	peak_floor_ratio: 0,	// ... and unless that peak also stands this many
				// times above the |r| of the rest of the
				// allowed lag range (0 = off, which is what
				// the reference does and what the default has
				// to stay: see tdoa_pair_lags)

	// The smallest pair spread the position fit takes as an uncertainty.
	//
	// The spread tdoa_summarize_lags reports is the scatter of one pair's windows
	// around their own mean, which is not the error a lag has. Two GPS-locked
	// receivers watching a steady emission agree to the last bit and report a spread
	// of zero, while the mean itself sits wherever the correlation peak was fitted:
	// measured with three receivers on a noise-free synthetic wavefront whose pair
	// lags are known exactly, seven 2.6 s windows agreed to 5.9e-20 s and their means
	// were still 4.4 ns off the geometric lag, because the peak of a bandlimited
	// emission is fitted, not measured. Weighted as 1/spread^2 with no floor such a
	// pair becomes the whole fit -- that same group came back at a chi2/ndf of 57, a
	// "wrong lag" flag on a measurement that was good to 1.5 m.
	//
	// 100 ns is 30 m of path, about a thousandth of a sample of the 8-12 kHz IQ the
	// correlation runs on, i.e. what a sub-sample peak fit can be trusted to. Every
	// lag that is wrong for a reason -- a station off its clock, an aliased peak --
	// is wrong by microseconds or more, so the floor costs nothing that matters and
	// keeps 1/spread^2 inside a range the fit can step around.
	min_spread_s: 1e-7,

	// tdoa_remove_outliers defaults
	nsigma: 3,
	max_dist_median_s: 1e-3,

	// tdoa_solve_position search. The scan only has to find the basins, because
	// every basin it finds is refined to convergence afterwards, so a scan coarser
	// than the basin is not fatal -- see the comment on refine().
	scan_points: 61,		// points per side of the rectangular scan
	max_seeds: 64,		// scan minima refined, cheapest scan cost first
	max_minima: 16,		// distinct answers reported
	minima_merge_m: 1e3,	// refined points closer than this are one answer
	minima_max_cost: 4	// how far above the best scan cost a hollow still counts
};

function tdoa_pow2_at_least(n)
{
	var p = 1;
	while (p < n) p <<= 1;
	return p;
}

// In-place iterative radix-2 complex FFT. `re` and `im` are same-length arrays of
// a length that is a power of two. Iterative rather than recursive because this
// runs once per correlation window per pair, and the recursive form allocates on
// every level.
function tdoa_fft(re, im, inverse)
{
	var n = re.length;
	if (n < 2 || (n & (n - 1)) !== 0)
		throw new Error('tdoa_fft: length ' + n + ' is not a power of two >= 2');

	for (var i = 1, j = 0; i < n; i++) {
		var bit = n >> 1;
		for (; j & bit; bit >>= 1) j ^= bit;
		j ^= bit;
		if (i < j) {
			var tr = re[i]; re[i] = re[j]; re[j] = tr;
			var ti = im[i]; im[i] = im[j]; im[j] = ti;
		}
	}

	for (var len = 2; len <= n; len <<= 1) {
		var ang = (inverse? 2 : -2) * Math.PI / len;
		var wr = Math.cos(ang), wi = Math.sin(ang);
		for (var off = 0; off < n; off += len) {
			var cur_r = 1, cur_i = 0;
			for (var k = 0; k < (len >> 1); k++) {
				var ur = re[off+k], ui = im[off+k];
				var vr = re[off+k+(len>>1)] * cur_r - im[off+k+(len>>1)] * cur_i;
				var vi = re[off+k+(len>>1)] * cur_i + im[off+k+(len>>1)] * cur_r;
				re[off+k] = ur + vr;            im[off+k] = ui + vi;
				re[off+k+(len>>1)] = ur - vr;   im[off+k+(len>>1)] = ui - vi;
				var nr = cur_r * wr - cur_i * wi;
				cur_i = cur_r * wi + cur_i * wr;
				cur_r = nr;
			}
		}
	}

	if (inverse) {
		for (var q = 0; q < n; q++) { re[q] /= n; im[q] /= n; }
	}
}

// The absolute time axis of a stream, in seconds, from the GPS stamp of one of
// its blocks. `block_sec` is the second that block's samples were taken in
// (snd_pkt_iq_t.gpssec + gpsnsec/1e9), `block_start` the index of its first
// sample in the array being built, and `fs` the complex sample rate.
//
// Every sample of a channel gets a time this way because a TDoA is a difference
// of times of arrival: an unstamped block has no time to differ by, so its
// samples are left as NaN and every window that touches them is dropped rather
// than guessed at.
function tdoa_time_axis(stream, n_out)
{
	var t = new Float64Array(stream.blocks.length === 0? 0 : n_out);
	var at = 0;
	for (var bi = 0; bi < stream.blocks.length; bi++) {
		var blk = stream.blocks[bi];
		var count = blk.re.length;
		if (blk.unstamped) {
			for (var u = 0; u < count; u++) t[at++] = NaN;
			continue;
		}
		var sec = blk.gpssec + blk.gpsnsec / 1e9 - blk.first / stream.fs;
		for (var k = 0; k < count; k++) t[at++] = sec + k / stream.fs;
	}
	return t;
}

// Least-squares quadratic through `y` sampled at equally spaced points, returning
// the position of its vertex relative to y[0] (in units of the spacing) and the
// value there. This is tdoa_peak_fn_pol2fit of the reference: fitting the
// polynomial and taking -b/2c, rather than the three-point shortcut, so the same
// number of points and the same weighting are used.
function tdoa_parabola_vertex(y)
{
	var m = y.length;
	if (m < 3) return { offset: 0, peak: (m? Math.max.apply(null, y) : 0) };

	// centered on the middle point, which keeps the normal equations
	// well-conditioned for m = 3 and m = 5 without a scaling trick
	var c = (m - 1) / 2;
	var s0 = 0, s1 = 0, s2 = 0, s3 = 0, s4 = 0, b0 = 0, b1 = 0, b2 = 0;
	for (var i = 0; i < m; i++) {
		var x = i - c, x2 = x * x;
		s0 += 1;        s1 += x;      s2 += x2;     s3 += x2 * x;   s4 += x2 * x2;
		b0 += y[i];     b1 += x * y[i]; b2 += x2 * y[i];
	}

	// s1 and s3 are zero by symmetry about the centre, so the normal equations are
	// 3x3 diagonal-ish; solve the small system rather than generalizing
	var a0, a1, a2;
	var det = s0 * s4 - s2 * s2;		// from the even terms
	if (Math.abs(det) < 1e-12) return { offset: 0, peak: y[Math.round(c)] };
	a2 = (s0 * b2 - s2 * b0) / det;
	a0 = (b0 - a2 * s2) / s0;
	a1 = Math.abs(s2) > 1e-12? b1 / s2 : 0;

	if (Math.abs(a2) < 1e-12) return { offset: 0, peak: a0 };

	var offset = -a1 / (2 * a2);		// vertex of a0 + a1*x + a2*x^2, relative to the centre point
	if (!(offset >= -c && offset <= c)) return { offset: 0, peak: y[Math.round(c)] };
	return { offset: offset, peak: a0 + a1 * offset + a2 * offset * offset };
}

// The sub-sample position of a correlation peak.
//
// The correlation is the inverse transform of a product of spectra that are zero
// outside the signal band, so the sequence of its samples determines the
// continuous curve uniquely, and the maximum of that curve is the time
// difference being measured. Reconstructing it with sinc interpolation and
// searching for the maximum finds the delay; fitting a polynomial to a few
// samples of it finds the maximum of the polynomial, which is not the same place.
//
// That is not a refinement worth arguing about, it is the error budget: measured
// with an analytic bandlimited signal at a known delay, the least-squares
// quadratic through five |r| samples -- what the reference's tdoa_peak_fn_pol2fit
// does, and what this file did -- is off by 0.178 samples at a quarter-sample
// offset, 0.542 at half, and 0.926 samples at the half-way point between two
// samples. At 12000 Hz that last one is 77 us, 23 km of path, and because it
// depends on where the true peak happens to fall between the samples it does not
// cancel between the pairs of a station group: it moves the fix rather than
// widening it. The same signal through this function comes back to within 0.002
// samples.
//
// cre/cim are the complex correlation in the wrapped layout tdoa_pair_lags()
// builds (lag L is at index L for L >= 0 and at nfft + L below that), peak is the
// index of the integer maximum, and the answer is an offset from that index in
// samples. |r| is maximized rather than its square root, which puts the maximum in
// the same place and keeps the kernel sums real-valued in the caller.
function tdoa_sinc_peak(cre, cim, nfft, peak, opts)
{
	var o = {}, k;
	for (k in tdoa_dsp) o[k] = tdoa_dsp[k];
	for (k in (opts || {})) o[k] = opts[k];

	var M = o.fit_width;
	var value = function(d)
	{
		var rr = 0, ii = 0;
		for (var q = -M; q <= M; q++) {
			var idx = peak + q;
			if (idx < 0) idx += nfft; else if (idx >= nfft) idx -= nfft;
			var x = d - q;
			var w = (x === 0)? 1 : Math.sin(Math.PI * x) / (Math.PI * x);
			rr += cre[idx] * w;
			ii += cim[idx] * w;
		}
		return rr * rr + ii * ii;
	};

	// The integer maximum is the largest sampled value, so the continuous one is
	// within a sample of it; golden section shrinks that bracket without needing a
	// derivative, which a noisy correlation peak does not behave well under.
	var gr = (Math.sqrt(5) - 1) / 2;
	var lo = -1, hi = 1;
	var c1 = hi - gr * (hi - lo), c2 = lo + gr * (hi - lo);
	var f1 = value(c1), f2 = value(c2);
	for (var it = 0; it < o.refine_steps; it++) {
		if (f1 < f2) {
			lo = c1; c1 = c2; f1 = f2;
			c2 = lo + gr * (hi - lo); f2 = value(c2);
		} else {
			hi = c2; c2 = c1; f2 = f1;
			c1 = hi - gr * (hi - lo); f1 = value(c1);
		}
	}
	var d = (lo + hi) / 2;
	return { offset: d, peak: Math.sqrt(value(d)) };
}

// Pairwise time differences between two streams, one per correlation window.
//
// `lag_s` and `at_sec` come back for the windows that were accepted; `peak` and
// `background` come back for every window the search reached, so the caller can
// tell "rejected by a threshold" from "nothing there", and `skipped` says which
// windows went where.
//
// `a` and `b` are { re, im, fs, t }: the complex samples and their absolute time
// axis (NaN where a block carried no stamp). The correlation convention is
//
//     r(lag) = sum_n a[n+lag] * conj(b[n])
//
// so a positive lag means the wavefront reached a later than it reached b, and a
// positive result is therefore tau(a) - tau(b), the same sign as
// (distance_to_a - distance_to_b)/C used by tdoa_solve_position().
//
// The window's lag in seconds is added to the difference of the two time axes at
// that window, which is what makes the answer absolute: the correlation only has
// to find the part of the delay the stamps do not already say, which is why the
// +-20 ms range is enough for baselines of thousands of kilometres.
//
// peak_floor_ratio is reported but off by default, because what the correlation
// background is depends entirely on the emission, and for the narrowband signals
// TDoA is usually done on it is not small. Measured on the reference's own
// recorded DCF77 pairs (github.com/jks-prv/TDoA iq/*.wav, 12000-sample windows):
// peak 0.99-1.00 and background 0.90-0.92, a ratio of 1.08-1.11, on the good 2020
// trio and on the 2017 pair that had usable stamps. A near-CW carrier correlates
// at almost the wavefront value at every lag in the search range, so a ratio gate
// tuned to a wideband background of 0.02-0.03 -- where a real match measures 32.8
// and a window with nothing in range measures at most 4.7 -- would discard every
// real match on a narrowband one. It is available for the wideband case and off
// otherwise.
//
// What is always reported is peak and background for every window, the spread
// across windows, and the chi2/ndf of the position: those say whether a fix is
// trustworthy without assuming what kind of emission was being watched.
function tdoa_pair_lags(a, b, opts)
{
	var o = {}, k;
	for (k in tdoa_dsp) o[k] = tdoa_dsp[k];
	for (k in (opts || {})) o[k] = opts[k];

	var fs = a.fs;
	var win = o.win_samples? o.win_samples : Math.round(fs);
	var max_lag = win - 1;
	var nfft = tdoa_pow2_at_least(2 * win - 1);
	var half = (o.fit_points - 1) / 2;
	var bfs = (b.fs === b.fs && b.fs > 0)? b.fs : fs;

	var out = { lag_s: [], peak: [], background: [], at_sec: [], fs: fs, win: win,
	            skipped: { short: 0, no_time: 0, no_peak: 0, edge: 0, weak: 0, hole: 0, unaligned: 0 },
	            max_align_gap_s: 0 };

	var are = new Float64Array(nfft), aim = new Float64Array(nfft);
	var bre = new Float64Array(nfft), bim = new Float64Array(nfft);
	var cre = new Float64Array(nfft), cim = new Float64Array(nfft);

	// Index i of one stream is not index i of the other in time: each was started
	// at its own second and read at its own rate. The windows are therefore laid
	// out on absolute time and both streams are walked to the start of each one,
	// which keeps the correlation peak near the middle of the +-range_s search
	// instead of at an edge of it and makes the lags independent of where the
	// caller happened to start each stream. Measured on a known 100-sample delay
	// with the two sets of stamps 25 ms out of agreement: every window comes back
	// at -200.00 samples, the stamp offset included once and not twice.
	//
	// tdoa_common_span() is still what decides how long a group has to work with;
	// it is no longer what decides whether the lags are right.
	var ia = 0, ib = 0;
	while (ia < a.t.length && !(a.t[ia] == a.t[ia])) ia++;
	while (ib < b.t.length && !(b.t[ib] == b.t[ib])) ib++;
	if (ia >= a.t.length || ib >= b.t.length) { out.skipped.short++; return out; }

	var t_start = (a.t[ia] > b.t[ib]? a.t[ia] : b.t[ia]);
	var half_win_s = win / (2 * fs);
	for (var w = 0;; w++) {
		var target = t_start + w * win / fs;
		// !(x >= target) is true for a sample before the interval and for a sample
		// with no time at all, so the walk crosses a hole instead of stopping on it:
		// stopping there would leave every later window starting at the same hole,
		// counting one hole many times and throwing away clean windows behind it.
		while (ia < a.t.length && !(a.t[ia] >= target)) ia++;
		while (ib < b.t.length && !(b.t[ib] >= target)) ib++;
		// the sample of each grid nearest the start of the interval
		if (ia > 0 && a.t[ia-1] == a.t[ia-1] && target - a.t[ia-1] < a.t[ia] - target) ia--;
		if (ib > 0 && b.t[ib-1] == b.t[ib-1] && target - b.t[ib-1] < b.t[ib] - target) ib--;
		if (ia + win > a.t.length || ib + win > b.t.length) { out.skipped.short++; break; }

		// An interval the walk could not reach: the nearest stamped sample of one
		// stream lies more than half a window past the start of the interval, so the
		// samples that belong here are not there at all (a dropped block of a rebuilt
		// axis leaves its samples without a time). The window the walk landed on
		// belongs to a later interval, so this interval is refused once rather than
		// correlating the same samples for two intervals.
		if (Math.abs(a.t[ia] - target) > half_win_s || Math.abs(b.t[ib] - target) > half_win_s)
			{ out.skipped.hole++; continue; }

		var gap = a.t[ia] - b.t[ib];
		if (Math.abs(gap) > out.max_align_gap_s) out.max_align_gap_s = Math.abs(gap);

		var t1 = a.t[ia + win - 1], t2 = b.t[ib + win - 1];
		var t0a = a.t[ia], t0b = b.t[ib];
		if (!(t1 == t1) || !(t2 == t2) || !(t0b == t0b)) { out.skipped.no_time++; continue; }

		// The window has to lie inside one uninterrupted piece of each stream. A
		// stream whose stamps are rebuilt from blocks (tdoa_stamp_axis in
		// tdoa_stamps.js) leaves its dropped blocks as NaN times instead of splicing
		// the samples around them, and a window with a hole in the middle correlates
		// two pieces of wavefront that were never consecutive -- which comes back as
		// a confident lag rather than as a window that was not used.
		if (Math.abs((t1 - t0a) * fs - (win - 1)) > 1 ||
		    Math.abs((t2 - t0b) * bfs - (win - 1)) > 1)
			{ out.skipped.hole++; continue; }

		var e1 = 0, e2 = 0, hole = false;
		for (var s = 0; s < win; s++) {
			if (!(a.t[ia+s] == a.t[ia+s]) || !(b.t[ib+s] == b.t[ib+s])) hole = true;
			are[s] = a.re[ia+s]; aim[s] = a.im[ia+s];
			bre[s] = b.re[ib+s]; bim[s] = b.im[ib+s];
			e1 += are[s]*are[s] + aim[s]*aim[s];
			e2 += bre[s]*bre[s] + bim[s]*bim[s];
		}
		if (hole) { out.skipped.hole++; continue; }
		for (s = win; s < nfft; s++) { are[s] = 0; aim[s] = 0; bre[s] = 0; bim[s] = 0; }

		// one receiver hearing nothing at all has no correlation to find; without
		// this a window of noise matches another window of noise with a peak near 1
		// and contributes a confident wrong lag
		if (e1 <= 0 || e2 <= 0) { out.skipped.no_peak++; continue; }
		var norm = Math.sqrt(e1 * e2);

		tdoa_fft(are, aim, false); tdoa_fft(bre, bim, false);
		// r = ifft(fft(a) * conj(fft(b))) is exactly sum_n a[n+lag] conj(b[n]),
		// with negative lags wrapped to the end of the array
		for (s = 0; s < nfft; s++) {
			var rr = are[s] * bre[s] + aim[s] * bim[s];
			var ri = aim[s] * bre[s] - are[s] * bim[s];
			cre[s] = rr / norm; cim[s] = ri / norm;
		}
		tdoa_fft(cre, cim, true);

		// |r| over the allowed lag range, with the time each lag implies
		var best = -1, best_j = -1, vals = [], allow_lo = -1, allow_hi = -1;
		for (var L = -max_lag; L <= max_lag; L++) {
			var idx = (L >= 0)? L : (nfft + L);
			var mag = Math.sqrt(cre[idx]*cre[idx] + cim[idx]*cim[idx]);
			var t = (t1 - t2) + L / fs;
			if (Math.abs(t) > o.range_s) { vals.push(NaN); continue; }
			if (allow_lo < 0) allow_lo = vals.length;
			vals.push(mag);
			if (mag > best) { best = mag; best_j = vals.length - 1; }
			allow_hi = vals.length;
		}

		// Nothing in the allowed range: the stamps put the wavefront more than
		// range_s away from what the two axes say, so there is no lag to find here
		if (best_j < 0) { out.skipped.no_peak++; continue; }

		// The allowed range itself has to fit inside the search. If it does not, the
		// wavefront is further from the aligned start of the windows than one window
		// of samples, and the largest |r| inside the range is the shoulder of a peak
		// that was never searched: it comes back as a delay, and it is not one.
		if (allow_lo < half || allow_hi > vals.length - half) { out.skipped.unaligned++; continue; }

		// ... and the peak has to be inside the allowed range for the same reason,
		// one which only the +-range_s gate can see
		if (best_j - allow_lo < half || allow_hi - best_j <= half) { out.skipped.edge++; continue; }

		// The refinement reads the correlation samples +-fit_width around the peak.
		// Outside +-max_lag there are no such samples -- the zero padding makes the
		// correlation read zero there, and a kernel built on zeros interpolates a
		// slope that is not the wavefront's -- so a peak at the edge of the search is
		// reported without a sub-sample part rather than with a made-up one.
		var peak_lag = best_j - max_lag;
		var sub_sample = true;
		if (Math.abs(peak_lag) + o.fit_width > max_lag) sub_sample = false;

		// Whether that peak is a match at all. When the stamps put the wavefront
		// outside the +-range_s the search covers, the largest |r| in the allowed
		// lags is only the largest of the correlation-background samples, and
		// returning it would be a lag out of thin air -- worse than returning
		// nothing, because it looks like a measurement.
		//
		// The median |r| over the allowed lags is that background, so the ratio
		// judges a window without knowing how strong its signal is: a genuine match
		// of coefficient 0.2 against a sqrt(1/win) background is a ratio of about 8,
		// while the best of a few hundred background samples is around 3.
		var mags = [];
		for (var q = 0; q < vals.length; q++) if (vals[q] == vals[q]) mags.push(vals[q]);
		mags.sort(function(x,y){ return x-y; });
		var background = mags.length? (mags.length & 1? mags[(mags.length-1)/2]
		    : (mags[mags.length/2-1] + mags[mags.length/2]) / 2) : 0;

		// both are reported for every window the search reached, accepted or not:
		// a pair that returns nothing but peaked at 0.9 over a 0.03 background was
		// rejected by a threshold, and one that peaked at 0.05 heard nothing. Those
		// are different things to say to an operator
		out.peak.push(best);
		out.background.push(background);
		if (best < o.min_peak || best < o.peak_floor_ratio * background) {
		    out.skipped.weak++;
		    continue;
		}

		// which in the wrapped correlation array sits at that index for a
		// non-negative lag
		var peak_idx = (peak_lag >= 0)? peak_lag : (nfft + peak_lag);
		var lag_samples = peak_lag + (sub_sample? tdoa_sinc_peak(cre, cim, nfft, peak_idx, o).offset : 0);

		out.lag_s.push((t1 - t2) + lag_samples / fs);
		out.at_sec.push(t1);
	}

	return out;
}

// Sample standard deviation of a list of numbers.
function std_of(v)
{
	if (v.length < 2) return 0;
	var m = 0, q;
	for (q = 0; q < v.length; q++) m += v[q];
	m /= v.length;
	var s = 0;
	for (q = 0; q < v.length; q++) s += (v[q] - m) * (v[q] - m);
	return Math.sqrt(s / (v.length - 1));
}

// Reduce a pair's per-window results to one number and an error bar.
//
// The median cut then iterative sigma clipping is the reference's
// tdoa_remove_outliers. `spread_s` is the error bar of the pair and the reason a
// TDoA result is or is not believable, so it is reported, not hidden.
//
// `ambiguous` is the honest flag in place of the reference's cluster machinery:
// if the surviving windows fall into two clearly separated groups, choosing one
// of them is a guess, so both group means are returned and the caller is expected
// to say so.
function tdoa_summarize_lags(lags, opts)
{
	var o = {}, k;
	for (k in tdoa_dsp) o[k] = tdoa_dsp[k];
	for (k in (opts || {})) o[k] = opts[k];

	var v = [];
	for (var i = 0; i < lags.length; i++) if (lags[i] == lags[i]) v.push(lags[i]);
	var res = { count: v.length, mean_s: NaN, spread_s: NaN, keep: [],
	            ambiguous: false, groups: [] };
	if (v.length < 2) return res;

	var sorted = v.slice().sort(function(x,y){ return x-y; });
	var median = sorted.length & 1? sorted[(sorted.length-1)/2]
	                             : (sorted[sorted.length/2-1] + sorted[sorted.length/2]) / 2;

	var keep = [];
	for (i = 0; i < v.length; i++) keep.push(Math.abs(v[i] - median) < o.max_dist_median_s);

	var mean = 0, std = 0;
	for (var pass = 0; pass < 20; pass++) {
		var sel = [], sum = 0;
		for (i = 0; i < v.length; i++) if (keep[i]) { sel.push(v[i]); sum += v[i]; }
		if (sel.length < 2) break;
		mean = sum / sel.length;
		var vs = 0;
		for (var q = 0; q < sel.length; q++) vs += (sel[q] - mean) * (sel[q] - mean);
		std = Math.sqrt(vs / (sel.length - 1));
		var changed = false;
		for (i = 0; i < v.length; i++) {
			// A spread of zero is not a spread of no confidence. Windows that agree to
			// the last bit are what a clean pair of GPS-locked receivers gives, and
			// nsigma * 0 would call every one of them an outlier: measured with three
			// receivers on a synthetic wavefront, that discarded all seven windows of
			// one pair and the panel then reported a two-station group.
			var in2 = (std > 0)? Math.abs(v[i] - mean) < o.nsigma * std : v[i] === mean;
			if (in2 != keep[i]) { keep[i] = in2; changed = true; }
		}
		if (!changed) break;
	}

	var kept = [];
	for (i = 0; i < v.length; i++) if (keep[i]) kept.push(v[i]);

	// the count is the number the result is made of, including when the answer is
	// that there is not enough of it to have one
	res.count = kept.length;
	if (kept.length < 2) { res.keep = keep; return res; }

	var m2 = 0;
	for (q = 0; q < kept.length; q++) m2 += kept[q];
	m2 /= kept.length;

	res.mean_s = m2;
	res.spread_s = std_of(kept);
	res.keep = keep;

	// Bimodality: the largest gap in the sorted survivors, with both sides holding
	// a real share of the windows, compared against the spread of each side.
	//
	// It has to be the side spreads and not res.spread_s: a two-population set is
	// only bimodal because of the gap, so the overall spread is mostly gap and
	// comparing the gap with it cancels exactly the case being looked for. Each
	// side's own spread is what a single population would have to be compared with,
	// and one population's largest interior gap is small against its own sigma.
	kept.sort(function(x,y){ return x-y; });
	var gap_at = -1, gap = 0;
	for (q = 1; q < kept.length; q++) {
		var g = kept[q] - kept[q-1];
		if (g > gap) { gap = g; gap_at = q; }
	}
	if (gap_at >= kept.length * 0.2 && kept.length - gap_at >= kept.length * 0.2) {
		var side = [ std_of(kept.slice(0, gap_at)), std_of(kept.slice(gap_at)) ];
		if (gap > 4 * Math.max(side[0], side[1])) {
			res.ambiguous = true;
			res.groups = [ kept.slice(0, gap_at), kept.slice(gap_at) ].map(function(gv, gi) {
				var gm = 0; for (var z = 0; z < gv.length; z++) gm += gv[z];
				return { count: gv.length, mean_s: gm / gv.length, spread_s: side[gi] };
			});
		}
	}

	return res;
}

// Great-circle distance in metres. Same spherical model as the reference, computed
// with the haversine form: acos of a dot product is exactly the thing that loses
// precision as the angle goes to zero, and a receiver group spans small angles.
function tdoa_distance_m(lat1, lon1, lat2, lon2)
{
	var rad = Math.PI / 180;
	var dlat = (lat2 - lat1) * rad, dlon = (lon2 - lon1) * rad;
	var s = Math.sin(dlat/2), sc = Math.sin(dlon/2);
	var h = s*s + Math.cos(lat1*rad) * Math.cos(lat2*rad) * sc*sc;
	return 2 * tdoa_dsp.EARTH_RADIUS_M * Math.atan2(Math.sqrt(h), Math.sqrt(Math.max(0, 1 - h)));
}

// Wrap a longitude into [-180,180] for the caller to display or compare.
function tdoa_norm_lon(lon)
{
	var x = (lon + 180) % 360;
	if (x < 0) x += 360;
	return x - 180;
}

// The pairwise time differences a position would produce, with the same
// convention as tdoa_pair_lags: tau(i) - tau(j) = (d_i - d_j)/C.
function tdoa_expected_taus(receivers, pairs, lat, lon)
{
	var d = [];
	for (var r = 0; r < receivers.length; r++)
		d.push(tdoa_distance_m(lat, lon, receivers[r].lat, receivers[r].lon));
	var out = [];
	for (var p = 0; p < pairs.length; p++) {
		var pr = pairs[p];
		out.push((d[pr.i] - d[pr.j]) / tdoa_dsp.C_M_PER_S);
	}
	return out;
}

// Where the transmitter is.
//
// `receivers` is [{lat, lon}], `pairs` is [{i, j, tau_s, spread_s}] with tau_s the
// measured arrival difference for (i) - (j). Weighted by 1/spread^2, so a pair
// that is internally noisy pulls the answer less.
//
// Solved by scanning the map the receivers sit in and refining every hollow that
// scan turns up to convergence, rather than by a closed-form multilateration plus
// Newton from one guess: a scan cannot be started in the wrong place, and
// refining every hollow means the answer is the cheapest minimum rather than
// whichever one the iteration happened to fall into. A scan alone is not enough:
// its step is many times the width of the basin a one-second TDoA pair resolves,
// so the step size would decide the answer. Measured before the refinement was
// added, on four stations with exact lags, pad_deg 5 (8 km steps) put the source
// 1.0 m out and pad_deg 10 (17 km steps) 5866 m out, from the same pairs; with the
// refinement both come back to within a metre and the padding stops mattering.
//
// Returns the best position, the residuals per pair in nanoseconds, chi2/ndf over
// the pairs, and the distinct refined minima the lags support, cheapest first.
function tdoa_solve_position(receivers, pairs, opts)
{
	var o = {}, k;
	for (k in tdoa_dsp) o[k] = tdoa_dsp[k];
	for (k in (opts || {})) o[k] = opts[k];

	// Longitudes are unwrapped relative to the first receiver before the box is
	// built. A group that straddles the antimeridian (178E and 178W are 4 degrees
	// apart) would otherwise give a box running backwards across the whole globe,
	// and clamping the box to +-180 after padding cannot fix that. cost() is
	// periodic in longitude, so the box is simply allowed to leave that range and
	// the answer is normalized back into it.
	var ref_lon = receivers[0].lon;
	var lat_min = Infinity, lat_max = -Infinity, lon_min = Infinity, lon_max = -Infinity;
	for (var r = 0; r < receivers.length; r++) {
		var lon = receivers[r].lon - ref_lon;
		while (lon > 180) lon -= 360;
		while (lon < -180) lon += 360;
		lon += ref_lon;
		if (receivers[r].lat < lat_min) lat_min = receivers[r].lat;
		if (receivers[r].lat > lat_max) lat_max = receivers[r].lat;
		if (lon < lon_min) lon_min = lon;
		if (lon > lon_max) lon_max = lon;
	}
	var pad = (o.pad_deg === undefined)? 5 : o.pad_deg;
	lon_min -= pad; lon_max += pad;
	lat_min -= pad; lat_max += pad;
	if (lat_min < -90) lat_min = -90;
	if (lat_max > 90) lat_max = 90;

	// 1/spread^2, so a pair whose windows disagree among themselves pulls the answer
	// less. Two things have to be said about that before the weights are usable.
	//
	// A pair whose spread was not reported is still a measurement, so it is given the
	// weight of a typical pair rather than a bare 1: next to a 1/spread^2 of 1e18 a
	// weight of 1 counts for nothing, and dropping pairs until one is left leaves the
	// transmitter somewhere on a hyperbola -- which the chi2/ndf of such a fit reports
	// as perfect.
	//
	// And the spread is floored before it is inverted, but the weights are otherwise
	// left absolute: chi2 is sum(residual/spread)^2 over the pairs, which is only the
	// number that says "the residuals are as large as the pairs claim" if w really is
	// 1/spread^2. Rescaling the weights to make the arithmetic kinder rescales chi2
	// with them -- a triple with one station 12 ms off its clock came back at
	// chi2/ndf 2.6e-4 instead of 3.6e7, a perfect fit for an impossible set of lags.
	// What the large spans actually break is the step, and refine() dampens that
	// instead of hiding it in the weights.
	var w = [], unknown = [], wsum = 0, wn = 0;
	for (var p = 0; p < pairs.length; p++) {
		var sp = pairs[p].spread_s;
		// a spread of zero is an observation (the windows agreed), not a missing one,
		// so it is floored and counted like any other; only a spread that was never
		// reported is unknown
		if (!(sp >= 0)) {
			w.push(0);
			unknown.push(p);
			continue;
		}
		if (sp < o.min_spread_s) sp = o.min_spread_s;
		w.push(1 / (sp * sp));
		wsum += w[p];
		wn++;
	}
	if (wn) {
		var typical = wsum / wn;
		for (var u = 0; u < unknown.length; u++) w[unknown[u]] = typical;
	}
	// with no spread anywhere there is no uncertainty scale to divide by, and
	// chi2 = sum(residual/spread)^2 is then not a number with a meaning: it is
	// reported as NaN rather than as whatever the unscaled residuals happen to sum to
	var scale_known = (wn > 0);
	if (!scale_known) for (p = 0; p < w.length; p++) w[p] = 1;
	// weighted residuals in seconds, so the cost is sum(r*r) and chi2 is the same
	// number divided by ndf
	function resid_w(lat, lon) {
		var e = tdoa_expected_taus(receivers, pairs, lat, lon), out = [];
		for (var q = 0; q < pairs.length; q++)
			out.push(w[q]? Math.sqrt(w[q]) * (e[q] - pairs[q].tau_s) : 0);
		return out;
	}

	function cost(lat, lon) {
		var r = resid_w(lat, lon), s = 0;
		for (var q = 0; q < r.length; q++) s += r[q] * r[q];
		return s;
	}

	// Gauss-Newton refinement, seeded from the grid. The grid alone cannot be the
	// answer: a one-second TDoA pair localises to a few hundred metres, so a coarse
	// scan of a padded box has a step many times larger than the basin it has to
	// land in, and a zoom limited to one step per round falls into whichever
	// minimum its grid happened to favour. Measured before this was added, on four
	// stations with exact lags: pad_deg 5 (8 km steps) returned the source to 1.0 m,
	// pad_deg 10 (17 km steps) to 5866 m, from the same pairs. The refinement
	// converges from wherever the scan starts, so the padding stops mattering.
	function refine(lat, lon) {
		var h = 1e-7, c = cost(lat, lon), mu = 1;
		for (var it = 0; it < 60; it++) {
			var r = resid_w(lat, lon);
			var rp = resid_w(lat + h, lon), rm = resid_w(lat - h, lon);
			// longitude converges at the same rate in degrees, and the box is never
			// taken past +-180, so no cos(lat) scaling is needed for the difference
			var qp = resid_w(lat, lon + h), qm = resid_w(lat, lon - h);
			var a = 0, b = 0, d = 0, g1 = 0, g2 = 0;
			for (var q = 0; q < r.length; q++) {
				var j1 = (rp[q] - rm[q]) / (2 * h), j2 = (qp[q] - qm[q]) / (2 * h);
				a += j1 * j1; b += j1 * j2; d += j2 * j2;
				g1 += j1 * r[q]; g2 += j2 * r[q];
			}
			// no curvature at all: nothing anywhere can improve this point
			if (!(a > 0 || d > 0)) break;

			// Levenberg-Marquardt damping rather than a step along the plain
			// Gauss-Newton direction. The un-damped step is a linear extrapolation of
			// hyperbolas, so far from the answer it can name a step bigger than the
			// box the search is inside; and the weights are 1/spread^2, which spans
			// many orders of magnitude across a group, so the curvature -- and with it
			// the step -- is enormously stiffer in one direction than the other. Both
			// make the bare step useless rather than merely imprecise: measured with
			// three receivers on a synthetic wavefront, one pair floored to 1e-18 of
			// weight next to another at 1e6, no fraction of it down to 1/512 lowered
			// the cost, the refinement quit where the scan had left it and the
			// transmitter came back 280 km away.
			//
			// Adding mu to the diagonal interpolates between the Gauss-Newton step
			// (mu small, fast near the answer) and a short gradient step (mu large,
			// always downhill), and mu is scaled by the curvature so it means the same
			// thing for any group of stations or any set of weights. It goes down when
			// a step is accepted and up when one is refused, so a step is refused at
			// most a bounded number of times before the next is tiny enough to work.
			var improved = false, curv = (a + d) / 2;
			for (var try_mu = mu; try_mu < 1e14; try_mu *= 10) {
				var damp = try_mu * curv;
				var la = a + damp, ld = d + damp, ldet = la * ld - b * b;
				if (!(Math.abs(ldet) > 1e-30)) break;
				var step_lat = -(ld * g1 - b * g2) / ldet, step_lon = -(la * g2 - b * g1) / ldet;
				if (!isFinite(step_lat) || !isFinite(step_lon)) break;

				var nl = lat + step_lat, no = lon + step_lon;
				if (nl < -90 || nl > 90) { mu = try_mu; continue; }
				var nc = cost(nl, no);
				if (!isFinite(nc)) { mu = try_mu; continue; }
				if (nc < c) {
					lat = nl; lon = no; c = nc; improved = true;
					mu = try_mu / 3;
					break;
				}
				mu = try_mu;
			}
			if (!improved) break;
			if (Math.abs(step_lat) < 1e-12 && Math.abs(step_lon) < 1e-12) break;
		}
		return { lat: lat, lon: lon, cost: c };
	}

	// Coarse scan to find the basins, then refine every distinct minimum the scan
	// turned up rather than only the best one: with four stations a bad set of lags
	// has several plausible-looking answers, and which one is best is decided by
	// cost after refinement, not by grid luck.
	var npts = o.scan_points;
	var dlat = (lat_max - lat_min) / (npts - 1), dlon = (lon_max - lon_min) / (npts - 1);
	var grid = new Float64Array(npts * npts), gbest = 0;
	for (var a = 0; a < npts; a++) {
		for (var bb = 0; bb < npts; bb++) {
			var c = cost(lat_min + a * dlat, lon_min + bb * dlon);
			grid[a * npts + bb] = c;
			if (c < grid[gbest]) gbest = a * npts + bb;
		}
	}

	// the scan's local minima, cheapest scan cost first, plus its best point in
	// case the box contains no interior hollow at all
	var seeds = [ gbest ];
	for (a = 1; a < npts - 1; a++) {
		for (bb = 1; bb < npts - 1; bb++) {
			var at = a * npts + bb;
			var cc = grid[at];
			if (cc <= grid[at-1] && cc <= grid[at+1] && cc <= grid[at-npts] && cc <= grid[at+npts] &&
			    cc <= o.minima_max_cost * grid[gbest])
				seeds.push(at);
		}
	}
	seeds.sort(function(x,y){ return grid[x] - grid[y]; });
	if (seeds.length > o.max_seeds) seeds.length = o.max_seeds;

	var found = [];
	for (var si = 0; si < seeds.length; si++) {
		var f = refine(lat_min + Math.floor(seeds[si] / npts) * dlat,
		               lon_min + (seeds[si] % npts) * dlon);
		if (!isFinite(f.lat) || !isFinite(f.lon)) continue;

		// the same answer found from two neighbouring hollows is one answer
		var same = null;
		for (var ni = 0; ni < found.length; ni++)
			if (tdoa_distance_m(found[ni].lat, found[ni].lon, f.lat, f.lon) < o.minima_merge_m) { same = found[ni]; break; }
		if (same) { if (f.cost < same.cost) { same.cost = f.cost; same.lat = f.lat; same.lon = f.lon; } continue; }
		found.push({ lat: f.lat, lon: f.lon, cost: f.cost });
	}
	found.sort(function(x,y){ return x.cost - y.cost; });

	var best = found[0];

	// Every distinct answer these lags support, cheapest first. With four stations
	// and a station off its clock there is more than one plausible position, and
	// showing the caller that is the difference between a map point and an honest
	// measurement. The count is a property of the lags, not of the scan: every
	// hollow refines to the same point when the lags are consistent, so the same
	// number comes back whatever pad_deg and scan_points are.
	var minima = [];
	for (var mi = 0; mi < found.length && mi < o.max_minima; mi++) {
		minima.push({ lat: found[mi].lat,
		              lon: tdoa_norm_lon(found[mi].lon),
		              cost: found[mi].cost,
		              distance_m: tdoa_distance_m(best.lat, best.lon, found[mi].lat, found[mi].lon) });
	}

	var taus = tdoa_expected_taus(receivers, pairs, best.lat, best.lon);
	var resid = [], chi2 = 0, used = 0;
	for (p = 0; p < pairs.length; p++) {
		resid.push((taus[p] - pairs[p].tau_s) * 1e9);
		if (w[p]) { chi2 += scale_known? resid[p] * resid[p] * w[p] * 1e-18 : 0; used++; }
	}

	// chi2 per degree of freedom, and the degrees of freedom are the pairs minus
	// the two numbers being fitted. Counting the pairs instead reports chi2/ndf of
	// about zero for a two-receiver group: one pair fits a hyperbola exactly, so
	// the fit looks perfect while the position is meaningless. Measured on the
	// reference recordings, JO51xl + pa0rdt alone gave chi2/ndf 1.75e-17 for a
	// point 558 km from the transmitter actually being located.
	var ndf = used - 2;
	if (ndf < 0) ndf = 0;

	var stations = {}, n_stations = 0;
	for (var zi = 0; zi < pairs.length; zi++) {
	    if (!w[zi]) continue;
	    var ends = [ pairs[zi].i, pairs[zi].j ];
	    for (var ei = 0; ei < 2; ei++)
	        if (!stations[ends[ei]]) { stations[ends[ei]] = 1; n_stations++; }
	}

	return { lat: best.lat, lon: tdoa_norm_lon(best.lon), cost: best.cost,
	         residual_ns: resid, chi2: scale_known ? chi2 : NaN, used: used, ndf: ndf, stations: n_stations,
	         chi2_ndf: (scale_known && ndf)? chi2 / ndf : NaN,
	         // no redundancy: three receivers is the fewest that can be located, and
	         // saying so is better than leaving the caller to notice a perfect fit
	         degenerate: used <= 2,
	         minima: minima,
	         scan_cost: grid[gbest] };
}
