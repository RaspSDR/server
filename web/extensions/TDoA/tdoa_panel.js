// The operator's half of a browser-side TDoA measurement.
//
// tdoa_collect.js opens the streams, tdoa_stamps.js puts a time on every sample and
// tdoa_dsp.js correlates the pairs and solves the position. What is here is the part
// in between: the station list a person types, the decision about whether that list
// is worth spending channels on, and the numbers the answer is reported as.
//
// The three things it is strict about, each because the alternative is a number that
// looks like a measurement:
//
// - a row needs an origin, a frequency and a position. There is no place in this tree
//   to get another receiver's position from: /status publishes no lat/lon (only the
//   free-text loc= line), and the upstream TDoA service kept its own host list on its
//   own server. So the positions are typed by the operator and they are part of the
//   measurement's error, which the panel says next to the answer.
// - every station is collected whether or not it turns out to be usable, and each one
//   keeps its own reason. Dropping a station before solving is what makes a bad group
//   look good: the upstream service measured a two-station group as a perfect fit
//   (chi2/ndf of zero because the degrees of freedom are zero) and printed a position
//   507 km from the transmitter.
// - the answer comes with its error: the spread of each pair, the residuals, the
//   chi2/ndf, the number of distinct positions the same lags support, and the
//   ambiguity flags. A fix with no numbers beside it is not a measurement.

var tdoa_panel = {
	// the stamped IQ stream is HF-only (the sample anchor has no room in the VHF
	// bitstream), so a row outside HF can be collected but can never be part of a fix
	freq_max_khz: 30500,

	// three receivers, and the three pairs between them: two stations constrain the
	// transmitter to a hyperbola that a fit satisfies exactly, so the position it
	// prints is arbitrary (see tdoa_group_accept in tdoa_stamps.js)
	min_stations: 3,
	min_pairs: 3,

	// a pair needs more than one window before its spread means anything
	min_lag_windows: 2,

	// Above this, the residuals of the fit are not explainable by the spread the
	// pairs reported: at least one lag is wrong, and the position is a description
	// of nothing. It is still printed, because refusing to print it would hide which
	// pair to go and look at.
	max_chi2_ndf: 10,

	// GPS epoch (1980-01-06) minus the unix epoch, in seconds. Not a whole number of
	// weeks: 315964800 / 604800 is 522.4, which is why the page clock cannot be
	// handed to tdoa_week_align unconverted
	gps_epoch_unix_s: 315964800,

	// the GPS/UTC offset used only to name the current week. It is good to tens of
	// seconds and the tolerance here is half a week, so the table in
	// gps/gps_time.h is not needed on the client side
	leap_s: 18
};

function tdoa_panel_cfg(cfg)
{
	var o = {}, k;
	for (k in tdoa_panel) o[k] = tdoa_panel[k];
	for (k in (cfg || {})) o[k] = cfg[k];
	return o;
}

// A form field is text. Accept what an operator types with a decimal point and
// nothing else: a thousands separator or a hemisphere letter is ambiguous, and a
// silent guess about the position of a station is in the result.
function tdoa_number(text)
{
	if (typeof text == 'number') return isFinite(text)? text : NaN;
	if (typeof text != 'string') return NaN;
	var s = text.replace(/^\s+|\s+$/g, '');
	if (!/^[+-]?[0-9]+(\.[0-9]+)?$/.test(s)) return NaN;
	return parseFloat(s);
}

// Seconds within the current GPS week, from the page clock. tdoa_week_align picks
// the multiple of a week nearest to this, so it has to be on the same scale as the
// stamps: with the raw unix clock the nearest week is 522 weeks away and the
// rounding boundary falls mid-week, which is exactly where two sessions on either
// side of a week boundary stop lining up.
function tdoa_utc_week_sec(now_ms, leap_s)
{
	var week = (typeof tdoa_stamps != 'undefined' && tdoa_stamps.week_sec)? tdoa_stamps.week_sec : 604800;
	var s = Math.floor((now_ms / 1000) - tdoa_panel.gps_epoch_unix_s + ((leap_s === undefined)? tdoa_panel.leap_s : leap_s));
	s = s % week;
	if (s < 0) s += week;
	return s;
}

// Which part of a typed origin is wrong. tdoa_collect.tdoa_parse_origin() rejects
// every form that is not scheme://host[:port]; naming the part here is what makes
// the reason usable, because a rejected paste of a whole Kiwi URL is the common case.
function tdoa_origin_problem(origin)
{
	if (typeof origin != 'string' || origin === '') return 'an origin is http(s)://host[:port]';
	if (origin.indexOf('@') >= 0) return 'the origin must not carry credentials';
	if (origin.indexOf('#') >= 0) return 'the origin must not carry a fragment';
	if (origin.indexOf('?') >= 0) return 'the origin must not carry a query';
	if (!/^https?:\/\//.test(origin)) return 'the origin must start with http:// or https://';
	if (origin.slice(origin.indexOf('://') + 3).indexOf('/') >= 0) return 'the origin must not carry a path';
	return null;
}

// Why a row cannot be sampled, or null. The origin rules are tdoa_collect's; the
// rest is what has to be true for the row to be in a position fix at all.
function tdoa_row_check(fields, cfg)
{
	var o = tdoa_panel_cfg(cfg), row = tdoa_row_norm(fields, o);
	var bad = tdoa_origin_problem(row.origin);
	if (bad) return bad;
	var p = tdoa_parse_origin(row.origin);
	if (p.error) return p.error;
	if (!(row.freq_khz > 0) || row.freq_khz > o.freq_max_khz)
		return 'frequency must be a positive number of kHz up to '+ o.freq_max_khz +
		       ' (the GPS-stamped IQ stream is HF-only)';
	if (row.lat === null || row.lon === null)
		return 'a position is needed: type the station latitude and longitude in decimal degrees';
	if (row.lat < -90 || row.lat > 90) return 'latitude must be between -90 and 90 degrees';
	if (row.lon < -180 || row.lon > 180) return 'longitude must be between -180 and 180 degrees';
	return null;
}

// Text fields -> the numbers the rest of the panel works with. Invalid numbers stay
// null so the reason can name the field that was wrong.
function tdoa_row_norm(fields, cfg)
{
	var f = fields || {};
	var lat = tdoa_number(f.lat), lon = tdoa_number(f.lon), freq = tdoa_number(f.freq_khz);
	return {
		origin: (typeof f.origin == 'string')? f.origin.replace(/^\s+|\s+$/g, '') : f.origin,
		name: (typeof f.name == 'string' && f.name.replace(/^\s+|\s+$/g, '') !== '')?
		      f.name.replace(/^\s+|\s+$/g, '') : null,
		// the connection password for that receiver, if it asks for one. Kept in the
		// row so a collection can offer it, and rendered nowhere: a station list is
		// something an operator shows other people.
		pwd: (typeof f.pwd == 'string' && f.pwd !== '')? f.pwd : null,
		freq_khz: isFinite(freq)? freq : null,
		lat: isFinite(lat)? lat : null,
		lon: isFinite(lon)? lon : null
	};
}

// Which windows a pair's correlation threw away, in the words an operator can act
// on. The reasons are tdoa_pair_lags' own counters.
function tdoa_skip_note(skipped)
{
	var names = { short: 'short of the window', no_time: 'no time on either side',
	              no_peak: 'no correlation peak', edge: 'past the lag limit',
	              weak: 'peak below the floor', hole: 'a gap in the samples',
	              unaligned: 'a time hole over a window' };
	var out = [], k;
	for (k in names) if (skipped && skipped[k]) out.push(skipped[k] + ' ' + names[k]);
	return out.join(', ') || 'nothing skipped';
}

/**
 * The answer, from the streams a collection left behind.
 *
 * `axes` is what tdoa_group.result() accepted (each with its .origin and .name);
 * `positions` maps an origin to { lat, lon }. Every pair between the usable streams
 * is correlated, a pair whose windows disagree is reported rather than dropped
 * quietly, and the position is fitted from the pairs that are left.
 *
 * It never returns a position it cannot defend: fewer than three usable streams, a
 * stream with no position, or fewer than three usable pairs each come back with a
 * reason and no lat/lon.
 */
function tdoa_fix(axes, positions, opts)
{
	var o = tdoa_panel_cfg(opts), dsp = o.dsp || {}, i, j;
	var out = { ok: false, reason: null, stage: null, pairs: [], receivers: [],
	          lat: NaN, lon: NaN, chi2_ndf: NaN, ndf: 0, used: 0, stations: 0,
	          degenerate: true, ambiguous: false, minima: [], distance_km: [], windows: 0 };

	if (!axes || axes.length < o.min_stations) {
		out.stage = 'group';
		out.reason = 'fewer than '+ o.min_stations +' stamped streams; two receivers put the' +
		             ' transmitter on a hyperbola, so the position printed for them is arbitrary';
		return out;
	}

	var recs = [];
	for (i = 0; i < axes.length; i++) {
		var where = (positions || {})[axes[i].origin];
		if (!where || !(where.lat >= -90 && where.lat <= 90) || !(where.lon >= -180 && where.lon <= 180)) {
			out.stage = 'position';
			out.reason = 'no position given for '+ (axes[i].name || axes[i].origin);
			return out;
		}
		recs.push({ lat: where.lat, lon: where.lon, name: axes[i].name || axes[i].origin });
	}
	out.receivers = recs;

	for (i = 0; i < axes.length; i++) {
		for (j = i + 1; j < axes.length; j++) {
			var pl = tdoa_pair_lags(axes[i], axes[j], dsp);
			var sm = tdoa_summarize_lags(pl.lag_s, dsp);
			var pair = {
				i: i, j: j, name: recs[i].name +' - '+ recs[j].name,
				windows: pl.lag_s.length, used: sm.count,
				mean_s: sm.mean_s, spread_s: sm.spread_s,
				ambiguous: sm.ambiguous, groups: sm.groups,
				skipped: pl.skipped, note: tdoa_skip_note(pl.skipped),
				max_align_gap_s: pl.max_align_gap_s, usable: false, why: null
			};
			pair.usable = (sm.count >= o.min_lag_windows && sm.mean_s === sm.mean_s);
			if (!pair.usable) pair.why = 'no usable lag: '+ pl.lag_s.length +' windows, '+
			                             sm.count +' kept ('+ pair.note +')';
			out.pairs.push(pair);
		}
	}

	// the pairs that go into the fit, still addressed by receiver index
	var used = [];
	for (i = 0; i < out.pairs.length; i++) {
		var q = out.pairs[i];
		if (!q.usable) continue;
		used.push({ i: q.i, j: q.j, tau_s: q.mean_s, spread_s: q.spread_s });
		out.windows += q.used;
	}
	if (used.length < o.min_pairs) {
		var bad = [];
		for (i = 0; i < out.pairs.length; i++) if (!out.pairs[i].usable) bad.push(out.pairs[i].why);
		out.stage = 'pairs';
		out.reason = 'fewer than '+ o.min_pairs +' usable pairs ('+ used.length +' of '+
		             out.pairs.length +'): '+ bad.join('; ');
		return out;
	}

	var sol = tdoa_solve_position(recs, used, dsp);
	out.lat = sol.lat;
	out.lon = sol.lon;
	out.chi2_ndf = sol.chi2_ndf;
	out.chi2 = sol.chi2;
	out.ndf = sol.ndf;
	out.used = sol.used;
	out.stations = sol.stations;
	out.degenerate = sol.degenerate;
	out.residual_ns = sol.residual_ns;
	out.minima = sol.minima;
	out.scan_cost = sol.scan_cost;

	for (i = 0; i < recs.length; i++)
		out.distance_km.push(tdoa_distance_m(out.lat, out.lon, recs[i].lat, recs[i].lon) / 1000);

	// a pair whose surviving windows fall into two populations is a pair whose lag
	// was chosen, not measured. Choosing between them is a decision (T44), so the
	// fix says it was ambiguous instead of hiding it.
	for (i = 0; i < out.pairs.length; i++) if (out.pairs[i].usable && out.pairs[i].ambiguous) out.ambiguous = true;

	out.ok = true;
	out.reason = null;
	return out;
}

/**
 * The panel: rows in, verdicts out.
 *
 * dep is what tdoa_group needs (fetch, open_ws, now) plus the page scheme, and is
 * injected so the whole thing runs under Node against fake receivers. cfg is passed
 * through to tdoa_collect as well, so a caller can change the collection defaults
 * in one place.
 */
function tdoa_panel_new(dep, cfg)
{
	if (!dep || typeof dep.fetch != 'function' || typeof dep.open_ws != 'function' || typeof dep.now != 'function') {
		throw new Error('tdoa_panel needs dep.fetch, dep.open_ws and dep.now');
	}

	var p = {
		cfg: tdoa_panel_cfg(cfg), dep: dep, rows: [], next_id: 1,
		group: null, running: false, result: null, fix: null,
		started_ms: null, finished_ms: null, aligned: 0, notes: []
	};

	p.cfg.max_stations = (p.cfg.max_stations !== undefined)? p.cfg.max_stations : tdoa_collect.max_stations;

	// add a station. A rejected row stays visible with its reason: an operator who
	// typed one thing and got another has to be able to see the difference.
	p.add = function(fields)
	{
		var row = tdoa_row_norm(fields, p.cfg);
		row.id = p.next_id++;
		row.error = tdoa_row_check(fields, p.cfg);
		for (var i = 0; i < p.rows.length && !row.error; i++) {
			if (p.rows[i].origin === row.origin && !p.rows[i].error) {
				row.error = row.origin +' is already in the list; TDoA measures between places,' +
				            ' not between channels of one receiver';
			}
		}
		p.rows.push(row);
		return row;
	};

	p.remove = function(id)
	{
		for (var i = 0; i < p.rows.length; i++) {
			if (p.rows[i].id === id) { p.rows.splice(i, 1); return true; }
		}
		return false;
	};

	p.valid = function()
	{
		var out = [];
		for (var i = 0; i < p.rows.length; i++) if (!p.rows[i].error) out.push(p.rows[i]);
		return out;
	};

	p.positions = function()
	{
		var m = {};
		for (var i = 0; i < p.rows.length; i++) {
			var r = p.rows[i];
			if (!r.error) m[r.origin] = { lat: r.lat, lon: r.lon, name: r.name || r.origin };
		}
		return m;
	};

	// why Start would be refused, or null. Checked before anything is connected,
	// because every station this reaches takes a channel from somebody's receiver.
	p.can_start = function()
	{
		if (p.running) return 'a collection is already running';
		var v = p.valid(), bad = [];
		for (var i = 0; i < p.rows.length; i++) if (p.rows[i].error) bad.push(p.rows[i].origin +' ('+ p.rows[i].error +')');
		if (bad.length) return 'fix the rows first: '+ bad.join('; ');
		if (v.length < p.cfg.min_stations) {
			return 'at least '+ p.cfg.min_stations +' receivers are needed: '+ v.length +' usable row(s).' +
			       ' Two constrain the transmitter to a hyperbola, not a point';
		}
		if (v.length > p.cfg.max_stations) {
			return 'the panel samples at most '+ p.cfg.max_stations +' receivers at a time, '+
			       'and each one takes a sound channel from its receiver: '+ v.length +' rows';
		}
		return null;
	};

	p.start = function(opts)
	{
		var why = p.can_start();
		if (why) return Promise.resolve({ ok: false, stage: 'panel', reason: why });

		var g = tdoa_group(dep, p.cfg);
		var v = p.valid();
		for (var i = 0; i < v.length; i++) {
			g.add(v[i].origin, { freq_khz: v[i].freq_khz, name: v[i].name || v[i].origin,
			                     pwd: v[i].pwd || undefined });
		}
		p.group = g;
		p.running = true;
		p.result = null;
		p.fix = null;
		p.aligned = 0;
		// Notes belong to the run: they are the report's record of what happened to
		// this window (an operator stop, and any future one), so carrying an earlier
		// run's interruption into a later report would claim an interruption that did
		// not happen.
		p.notes = [];
		p.started_ms = dep.now();
		p.finished_ms = null;

		return tdoa_collect_run(g, opts).then(function(res) {
			p.running = false;
			p.finished_ms = dep.now();

			// Two sessions on either side of a GPS week boundary are one week apart
			// on the stamps' own scale, and the group check then says they have no
			// time in common. Line them up first and re-run the group check, so the
			// boundary costs nothing.
			var utc_week = tdoa_utc_week_sec(p.finished_ms, p.cfg.leap_s);
			p.aligned = tdoa_week_align(res.axes, utc_week);
			var shifted = false;
			for (var k = 0; k < res.axes.length; k++) if (res.axes[k].week_offset) shifted = true;
			if (shifted) {
				res.span = tdoa_common_span(res.axes, opts);
				res.accept = tdoa_group_accept(res.axes, res.span, opts);
				res.ok = (res.accept === null);
			}

			p.result = res;

			// The streams were collected, but the group check said they are not one
			// measurement: not enough time in common, a rate that cannot be pinned, a
			// station whose axis cannot be lined up. Correlating them anyway and
			// printing a position is exactly the failure this panel exists to avoid --
			// the number would look like a fix and carry no warning of its own.
			if (!res.ok) {
				p.fix = { ok: false, stage: 'group', pairs: [], lat: NaN, lon: NaN,
				          reason: res.accept || 'the collected streams were not accepted as a group' };
				return p.report();
			}

			p.fix = tdoa_fix(res.axes, p.positions(), p.cfg);
			return p.report();
		}, function(err) {
			p.running = false;
			p.finished_ms = dep.now();
			return { ok: false, stage: 'collect', reason: 'collection failed: '+ err };
		});
	};

	p.stop = function()
	{
		var was_running = p.running;
		if (p.group) p.group.stop();
		p.running = false;
		// Two rules keep this note worth reading. It is only added to a run that was
		// actually under way: closing the panel after a collection finished did not
		// interrupt anything. And it is added once, because Stop followed by closing
		// the panel reaches here twice while the sockets are still coming down.
		if (was_running && p.notes.indexOf('stopped by the operator') < 0)
			p.notes.push('stopped by the operator');
		return p;
	};

	// one row per station, whether or not it was sampled: the reason a station is
	// missing is the operator's next action, so it is never omitted
	p.stations_view = function()
	{
		var out = [], i, by_origin = {};
		if (p.result) {
			for (i = 0; i < p.result.stations.length; i++) by_origin[p.result.stations[i].origin] = p.result.stations[i];
		}
		for (i = 0; i < p.rows.length; i++) {
			var r = p.rows[i], s = by_origin[r.origin];
			out.push({
				origin: r.origin, name: r.name || r.origin, freq_khz: r.freq_khz,
				lat: r.lat, lon: r.lon,
				state: r.error? 'invalid': (s? s.state: 'not sampled'),
				reason: r.error? r.error: (s? (s.axis || s.reason): 'not collected'),
				tdoa_ch: s? s.tdoa_ch : null, sw_version: s? s.sw_version : null,
				rate: s? s.nominal_rate : null,
				seconds: s? s.seconds : 0, packets: s? s.packets : 0,
				seq_gaps: s? s.seq_gaps : 0, seq_lost: s? s.seq_lost : 0,
				overload: s? s.overload : 0, retunes: s? s.retunes : 0,
				evicted: s? s.evicted : 0, bad: s? s.bad : 0
			});
		}
		return out;
	};

	// the fix with its error bars; null until there is an answer or a reason
	p.fix_view = function()
	{
		if (!p.fix) return null;
		var f = p.fix, notes = [];
		// a refusal always carries lat/lon as NaN rather than leaving them out: the
		// UI plots a marker iff lat is a number, and undefined vs NaN is the kind of
		// difference that turns into a marker at (0, 0)
		if (!f.ok) return { ok: false, stage: f.stage, reason: f.reason, lat: f.lat, lon: f.lon, pairs: f.pairs };
		if (f.ndf <= 0) notes.push('no redundancy: '+ f.used +' pairs fit 2 unknowns, so this position is not checked by anything');
		if (f.degenerate) notes.push('degenerate geometry: the stations do not separate the possibilities');
		if (f.ambiguous) notes.push('at least one pair has two distinct lag populations; which one is used is a choice, not a measurement');
		if (isFinite(f.chi2_ndf) && f.chi2_ndf > p.cfg.max_chi2_ndf)
			notes.push('the residuals are ' + f.chi2_ndf.toExponential(2) +
			           ' times what the pair spreads claim (chi2/ndf over ' + f.ndf +
			           ' degrees of freedom): at least one lag is wrong');
		if (f.minima && f.minima.length > 1) {
			var alts = [];
			for (var i = 1; i < f.minima.length; i++) alts.push(f.minima[i].distance_km !== undefined? f.minima[i].distance_km : Math.round(f.minima[i].distance_m / 1000) +' km');
			notes.push('these lags also support '+ (f.minima.length - 1) +' other position(s) at '+ alts.join(', '));
		}
		return {
			ok: true, lat: f.lat, lon: f.lon, chi2_ndf: f.chi2_ndf, ndf: f.ndf,
			degenerate: f.degenerate, ambiguous: f.ambiguous, minima: f.minima,
			used: f.used, stations: f.stations, windows: f.windows,
			residual_ns: f.residual_ns, distance_km: f.distance_km, notes: notes,
			pairs: f.pairs, receivers: f.receivers, aligned: p.aligned
		};
	};

	p.report = function()
	{
		var f = p.fix_view();
		return {
			ok: !!(f && f.ok),
			stage: f? f.stage : 'collect',
			reason: f? f.reason : 'nothing has been collected',
			stations: p.stations_view(),
			fix: f,
			span: (p.result && p.result.span)? { overlap_s: p.result.span.overlap_s, t0: p.result.span.t0, t1: p.result.span.t1 } : null,
			group_refuse: (p.result && !p.result.ok)? p.result.accept : null,
			elapsed_ms: (p.started_ms !== null && p.finished_ms !== null)? p.finished_ms - p.started_ms : null,
			// A collection the operator stopped answers with the numbers its shorter
			// window supports, and those numbers look exactly like a finished run:
			// same fix, same error bars, fewer samples. The panel-level notes are the
			// only record that the window was cut short, so they are part of the
			// report -- not just internal state the page cannot see.
			notes: p.notes.slice(0)
		};
	};

	return p;
}
