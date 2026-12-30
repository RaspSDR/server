// Measure TDoA in this browser, from the IQ of several receivers.
//
// There is no TDoA service behind this panel. An earlier version of this file
// asked a remote server to do the work and drew the answer it was handed; the
// decision on record (TODO T28) is that the browser computes it, so everything
// here is local arithmetic over streams this page opens itself:
//
//   tdoa_collect.js  reads /status, refuses a receiver that cannot stamp its IQ,
//                    opens one sound stream per station and keeps the samples
//   tdoa_stamps.js   puts a GPS-week second on every sample and works out how
//                    much time the stations actually have in common
//   tdoa_dsp.js      correlates the pairs, summarises their lags, solves for a
//                    position and scores the fit
//   tdoa_panel.js    the station list, the start gate and the report
//
// What it costs is said out loud in the controls, because it is spent on other
// people's receivers: every station, this one included, holds one sound channel
// on its receiver for the length of the collection. The connections identify
// themselves as a TDoA sampler (tdoa_collect.ident), so a receiver's tdoa_nchans
// limit and its TDoA user count apply to them (support/stats.cpp) and the owner
// can see and cap what this panel is doing.
//
// What it can measure is HF only (tdoa_panel.freq_max_khz): the sample-clock
// anchor that puts IQ samples on the GPS grid has no room in the VHF bitstream,
// so a receiver without one publishes tdoa_ch=-1 and the station is refused in
// the receiver's own words instead of being correlated into a plausible number.
//
// Positions are typed by the operator. Nothing in the protocol says where someone
// else's receiver is -- /status publishes the free-text loc= line only -- so the
// coordinates of a remote station are part of the measurement's error, and the
// panel says so next to the answer. This receiver's own position is the
// exception: the server side of this extension sends it from its GPS fix
// (extensions/TDoA/tdoa.cpp), which is one less number to mistype about the one
// station the fix is usually closest to.

var tdoa = {
	ext_name: 'TDoA',           // NB: must match tdoa.cpp:tdoa_ext.name
	first_time: true,

	// the modules the panel is built from, loaded once before the controls are
	// created because the callbacks call straight into them
	modules: [ 'tdoa_dsp.js', 'tdoa_stamps.js', 'tdoa_collect.js', 'tdoa_panel.js' ],

	// what this receiver said about itself when the extension started
	local: { lat: null, lon: null, gps: 0 },

	panel: null,
	report: null,
	note: '',
	running: false,
	progress_timer: null,

	ctrlW: 720,
	dataW: 900,
	dataH: 420,

	// collection length, and how often the offer is re-read while collecting
	collect_s: 30,
};

function TDoA_main()
{
	ext_switch_to_client(tdoa.ext_name, tdoa.first_time, TDoA_recv);	if (!tdoa.first_time)
		tdoa_controls_setup();
	tdoa.first_time = false;
}

// The server sends its own description before "ready" so that the controls can be
// built with the local station already filled in. The parameters arrive in one
// message in any order, so they are collected first and acted on afterwards.
function TDoA_recv(data)
{
	if (arrayBufferToStringLen(data, 3) == 'DAT')
		return;

	var params = arrayBufferToString(data).substring(4).split(" ");
	var ready = false;

	for (var i = 0; i < params.length; i++) {
		var param = params[i].split("=");
		switch (param[0]) {
			case 'lat':     tdoa.local.lat = parseFloat(param[1]); break;
			case 'lon':     tdoa.local.lon = parseFloat(param[1]); break;
			case 'gps':     tdoa.local.gps = parseInt(param[1], 10); break;
			case 'ready':   ready = true; break;
			default:
				console.log('tdoa_recv: UNKNOWN CMD '+ param[0]);
				break;
		}
	}

	if (ready) {
		if (tdoa.panel)
			tdoa_controls_setup();		// re-entering the extension: keep the measurement
		else
			kiwi_load_js_dir('extensions/TDoA/', tdoa.modules, 'tdoa_controls_setup');
	}
}

// ---------------------------------------------------------------- the page half

// The dependencies tdoa_group needs. fetch/open_ws/now are what the modules are
// tested against under Node, so the page supplies the same three shapes.
function tdoa_page_dep()
{
	return {
		page_scheme: window.location.protocol,

		now: function() { return Date.now(); },

		random: Math.random,

		log: function(text) { console.log('tdoa: '+ text); },

		sleep_ms: function(ms) {
			return new Promise(function(resolve) { setTimeout(resolve, ms); });
		},

		// /status is text, and the modules put their own cap on the body size
		fetch: function(url) {
			return new Promise(function(resolve, reject) {
				var xr = new XMLHttpRequest();
				xr.open('GET', url, true);
				xr.onload = function() { resolve({ status: xr.status, body: xr.responseText }); };
				xr.onerror = function() { reject('cannot reach '+ url); };
				xr.ontimeout = function() { reject('timed out reaching '+ url); };
				xr.timeout = 10000;
				try { xr.send(); } catch (ex) { reject(''+ ex); }
			});
		},

		open_ws: function(url) { return new WebSocket(url); }
	};
}

// this page's own receiver, as an origin the modules accept
function tdoa_local_origin()
{
	return window.location.protocol +'//'+ window.location.host;
}

function tdoa_field(path)
{
	var el = w3_el(path);
	return el? el.value : '';
}

// Emptying a field has to name it the same way w3_input() named it when it was
// built: the element for the path 'tdoa.input.origin' is 'id-tdoa.input.origin',
// not 'id-tdoa-input-origin'. A hand-built id resolves to nothing, and the
// assignment then throws in the middle of the callback that added a station,
// so the row that was just typed never gets drawn.
function tdoa_clear_field(path)
{
	var el = w3_el(path);
	if (!el) {
		console.log('tdoa_clear_field: no field '+ path);
		return;
	}
	el.value = '';
}

// ---------------------------------------------------------------- rendering

// Anything in a report started life as typed text or as a string a stranger's
// receiver sent, so nothing reaches innerHTML unescaped.
function tdoa_esc(value)
{
	if (value === null || value === undefined)
		return '';
	return String(value).replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;')			.replace(/"/g, '&quot;').replace(/'/g, '&#39;');
}

// A number that is not there stays visibly missing: a TDoA report full of zeros
// reads as a measurement of zero.
function tdoa_num(value, digits, unit)
{
	if (typeof value != 'number' || !isFinite(value))
		return '<span class="w3-text-grey">not measured</span>';
	return value.toFixed(digits) + (unit? unit : '');
}

function tdoa_int(value)
{
	return (typeof value == 'number' && isFinite(value))? String(value) : '-';
}

// The rows the operator typed, with the panel's reason for each one.
function tdoa_rows_html(rows)
{
	if (!rows || !rows.length)
		return w3_div('w3-margin-T-8 w3-text-grey', 'no stations yet: this receiver is not in the list until you add it');

	var tr = [];
	for (var i = 0; i < rows.length; i++) {
		var r = rows[i];
		tr.push(w3_table_row('',
			w3_table_cells('',
				tdoa_esc(r.origin),
				tdoa_num(r.freq_khz, 1, ' kHz'),
				tdoa_num(r.lat, 5),
				tdoa_num(r.lon, 5),
				r.error? ('<span class="w3-text-red">'+ tdoa_esc(r.error) +'</span>')
				       : '<span class="w3-text-green">ok</span>',
				'<button class="w3-padding-smaller w3-css-yellow" onclick="tdoa_remove_station_cb(\'\', '+ r.id +')">remove</button>'
			)
		));
	}

	return w3_table('id-tdoa-rows w3-margin-T-8',
		w3_table_heads('', 'receiver', 'frequency', 'latitude', 'longitude', '', ''),
		w3_table_body('', tr)
	);
}

// One row per station, whether or not it could be sampled: the reason a station is
// missing is the operator's next action.
function tdoa_stations_html(stations)
{
	if (!stations || !stations.length)
		return w3_div('w3-margin-T-8 w3-text-grey', 'nothing sampled yet');

	var tr = [];
	for (var i = 0; i < stations.length; i++) {
		var s = stations[i];
		var bad = (s.state != 'streaming' && s.state != 'closed');
		tr.push(w3_table_row('',
			w3_table_cells('',
				tdoa_esc(s.name || s.origin),
				'<span class="'+ (bad? 'w3-text-red': 'w3-text-green') +'">'+ tdoa_esc(s.state) +'</span>',
				s.reason? tdoa_esc(s.reason) : '',
				tdoa_num(s.seconds, 2, ' s'),
				tdoa_int(s.packets),
				tdoa_int(s.seq_lost),
				tdoa_int(s.retunes),
				tdoa_int(s.evicted),
				tdoa_int(s.bad),
				s.rate? tdoa_num(s.rate || s.nominal_rate, 1, ' Hz') : tdoa_num(s.nominal_rate, 1, ' Hz')
			)
		));
	}

	return w3_table('id-tdoa-stations w3-margin-T-8',
		w3_table_heads('', 'station', 'state', 'reason', 'samples', 'packets',
			'lost', 'retunes', 'evicted', 'bad', 'rate'),
		w3_table_body('', tr)
	);
}

// Each pair on its own line: a pair whose windows disagree, or that has two
// populations, is where a wrong answer comes from.
function tdoa_pairs_html(pairs)
{
	if (!pairs || !pairs.length)
		return '';

	var tr = [];
	for (var i = 0; i < pairs.length; i++) {
		var p = pairs[i];
		tr.push(w3_table_row('',
			w3_table_cells('',
				tdoa_esc(p.name),
				p.usable? 'used' : ('<span class="w3-text-red">'+ tdoa_esc(p.why || 'not used') +'</span>'),
				tdoa_int(p.windows), tdoa_int(p.used),
				tdoa_num(p.mean_s * 1e3, 4, ' ms'),
				tdoa_num(p.spread_s * 1e6, 3, ' \u00b5s'),
				p.ambiguous? '<span class="w3-text-red">two populations</span>' : '',
				tdoa_esc(p.note)
			)
		));
	}

	return w3_table('id-tdoa-pairs w3-margin-T-8',
		w3_table_heads('', 'pair', 'in the fit', 'windows', 'kept', 'mean lag',
			'scatter', 'ambiguity', 'skipped'),
		w3_table_body('', tr)
	);
}

// The answer and its error bars. A position with no numbers beside it is not a
// measurement, so every number the fit is made of is here, including the notes
// that say why it should not be believed.
function tdoa_fix_html(fix)
{
	if (!fix)
		return w3_div('w3-margin-T-8 w3-text-grey', 'no measurement taken yet');

	if (!fix.ok)
		return w3_div('id-tdoa-fix w3-margin-T-8',
			w3_div('w3-bold w3-text-red', 'no position: '+ tdoa_esc(fix.stage) +' -- '+ tdoa_esc(fix.reason)),
			tdoa_pairs_html(fix.pairs)
		);

	var out = w3_div('id-tdoa-fix w3-margin-T-8',
		w3_inline('w3-halign-space-between|width:100%/',
			w3_div('', 'position <b class="w3-text-aqua">'+ tdoa_num(fix.lat, 5) +', '+ tdoa_num(fix.lon, 5) +'</b>'),
			w3_div('', 'from '+ tdoa_int(fix.stations) +' stations, '+ tdoa_int(fix.used) +' pairs,'+
				' '+ tdoa_int(fix.windows) +' lag windows'),
			w3_div('', 'chi2/ndf '+ tdoa_num(fix.chi2_ndf, 2) +' over '+ tdoa_int(fix.ndf) +' degrees of freedom')
		)
	);

	var notes = [];
	if (fix.degenerate)
		notes.push('degenerate geometry');
	if (fix.ambiguous)
		notes.push('at least one pair was ambiguous');
	for (var i = 0; i < (fix.notes || []).length; i++)
		notes.push(fix.notes[i]);
	if (notes.length)
		out += w3_div('w3-margin-T-4 w3-text-red', notes.map(function(s) { return '\u26a0 '+ tdoa_esc(s); }).join('<br>'));
	else
		out += w3_div('w3-margin-T-4 w3-text-green', 'no reason to doubt this fit was raised by the checks above');

	var dist = [];
	for (i = 0; i < (fix.receivers || []).length; i++)
		dist.push(tdoa_esc(fix.receivers[i].name) +' '+ tdoa_num((fix.distance_km || [])[i], 1, ' km'));
	out += w3_div('w3-margin-T-4', 'distance to each station: '+ dist.join(' &middot; '));

	var res = [];
	for (i = 0; i < (fix.residual_ns || []).length; i++)
		res.push(tdoa_num(fix.residual_ns[i], 1, ' ns'));
	out += w3_div('', 'residual per pair: '+ res.join(' &middot; '));

	return out + tdoa_pairs_html(fix.pairs);
}

// What starting will cost, before it is started.
function tdoa_cost_html(n, max)
{
	if (n <= 0)
		return w3_div('id-tdoa-cost w3-text-grey', 'a station list of at least three receivers');
	return w3_div('id-tdoa-cost',
		'Starting opens '+ n +' sound stream'+ (n == 1? '': 's') +', one on each receiver listed' +
		' -- this one included -- and holds each for '+ tdoa_int(tdoa.collect_s) +' s.' +
		' Up to '+ tdoa_int(max) +' receivers at a time.');
}

function tdoa_note_html()
{
	if (tdoa.running)
		return w3_div('id-tdoa-note w3-margin-T-4 w3-text-aqua', tdoa_esc(tdoa.note));
	if (tdoa.note)
		return w3_div('id-tdoa-note w3-margin-T-4 w3-text-red', tdoa_esc(tdoa.note));
	return w3_div('id-tdoa-note w3-margin-T-4', '&nbsp;');
}

// one report, as a page
function tdoa_data_html()
{
	var rep = tdoa.report;
	var h = '';
	if (!rep)
		h += w3_div('w3-text-grey', 'nothing sampled yet');
	else {
		if (rep.span)
			h += w3_div('', 'the receivers have '+ tdoa_num(rep.span.overlap_s, 2, ' s') +' of samples in common' +
				(tdoa.panel && tdoa.panel.aligned? ('; '+ tdoa_int(tdoa.panel.aligned) +' streams were moved by a GPS week') : ''));
		h += tdoa_fix_html(rep.fix);
		h += tdoa_stations_html(rep.stations);
	}
	return h;
}

function tdoa_render()
{
	var el = w3_el('id-tdoa-data-body');
	if (el)
		el.innerHTML = tdoa_data_html();
	el = w3_el('id-tdoa-rows-body');
	if (el)
		el.innerHTML = tdoa_rows_html(tdoa.panel? tdoa.panel.rows : []);
	el = w3_el('id-tdoa-cost');
	if (el)
		el.innerHTML = tdoa_cost_html(tdoa.panel? tdoa.panel.valid().length : 0,
			tdoa.panel? tdoa.panel.cfg.max_stations : tdoa_collect.max_stations).replace(/^<div[^>]*>|<\/div>$/g, '');
	el = w3_el('id-tdoa-note');
	if (el)
		el.innerHTML = tdoa_note_html().replace(/^<div[^>]*>|<\/div>$/g, '');
}

// While collecting, the per-station counters are live; the report only exists when
// the run is over.
function tdoa_progress_start()
{
	if (tdoa.progress_timer)
		return;
	tdoa.progress_timer = setInterval(function() {
		var g = tdoa.panel? tdoa.panel.group : null;
		var el = w3_el('id-tdoa-data-body');
		if (!g || !el)
			return;
		var live = [];
		for (var i = 0; i < g.stations.length; i++)
			live.push(g.stations[i].info());
		el.innerHTML = tdoa_stations_html(live);
	}, 1000);
}

function tdoa_progress_stop()
{
	if (tdoa.progress_timer) {
		clearInterval(tdoa.progress_timer);
		tdoa.progress_timer = null;
	}
}

// ---------------------------------------------------------------- callbacks

function tdoa_add_station_cb(path, cb_param, first)
{
	var row = tdoa.panel.add({
		origin: tdoa_field('tdoa.input.origin'),
		freq_khz: tdoa_field('tdoa.input.khz'),
		lat: tdoa_field('tdoa.input.lat'),
		lon: tdoa_field('tdoa.input.lon'),
		name: tdoa_field('tdoa.input.name')
	});

	tdoa.note = row.error? (tdoa_esc(row.origin) +': '+ row.error) : '';
	if (!row.error) {
		tdoa_clear_field('tdoa.input.origin');
		tdoa_clear_field('tdoa.input.lat');
		tdoa_clear_field('tdoa.input.lon');
		tdoa_clear_field('tdoa.input.name');
	}
	tdoa_render();
}

function tdoa_remove_station_cb(path, id, first)
{
	if (tdoa.running) {
		tdoa.note = 'a collection is running: stop it before changing the list';
		tdoa_render();
		return;
	}
	tdoa.panel.remove(id);
	tdoa_render();
}

function tdoa_add_local_cb(path, cb_param, first)
{
	var lat = tdoa.local.lat, lon = tdoa.local.lon;
	var row = tdoa.panel.add({
		origin: tdoa_local_origin(),
		freq_khz: ext_get_freq_kHz(),
		lat: (isFinite(lat)? lat : ''),
		lon: (isFinite(lon)? lon : ''),
		name: 'this receiver'
	});
	tdoa.note = row.error? (tdoa_esc(row.origin) +': '+ row.error) : '';
	tdoa_render();
}

function tdoa_start_cb(path, cb_param, first)
{
	if (tdoa.running)
		return;		// can_start() says so, but a double click must not double the channels

	var why = tdoa.panel.can_start();
	if (why) {
		tdoa.note = why;
		tdoa_render();
		return;
	}

	tdoa.running = true;
	tdoa.report = null;
	tdoa.note = 'sampling '+ tdoa.panel.valid().length +' receivers for '+ tdoa.collect_s +' s...';
	tdoa_render();
	tdoa_progress_start();

	tdoa.panel.start({ collect_s: tdoa.collect_s }).then(function(rep) {
		tdoa.running = false;
		tdoa_progress_stop();
		tdoa.report = rep;
		tdoa.note = rep.ok? '' : (rep.stage +': '+ rep.reason);
		tdoa_render();
		if (!rep.ok)
			console.log('tdoa: refused at '+ rep.stage +': '+ rep.reason);
	}, function(err) {
		tdoa.running = false;
		tdoa_progress_stop();
		tdoa.note = 'collection failed: '+ err;
		tdoa_render();
	});
}

function tdoa_stop_cb(path, cb_param, first)
{
	if (!tdoa.running)
		return;
	tdoa.panel.stop();		// closes the sockets; the run's promise resolves with what is there
	tdoa.note = 'stopped';
}

function tdoa_clear_cb(path, cb_param, first)
{
	tdoa.report = null;
	tdoa.note = '';
	tdoa_render();
}

// Closing the panel must not leave sound channels open on other people's receivers.
function tdoa_hide_cb()
{
	tdoa_progress_stop();
	if (tdoa.running && tdoa.panel) {
		tdoa.panel.stop();
		tdoa.running = false;
		tdoa.note = 'stopped when the extension was closed';
	}
}

// ---------------------------------------------------------------- the controls

function tdoa_controls_setup()
{
	if (!tdoa.panel) {
		tdoa.panel = tdoa_panel_new(tdoa_page_dep(), { collect_s: tdoa.collect_s });

		// this receiver, with the position its own server reported
		tdoa.panel.add({
			origin: tdoa_local_origin(),
			freq_khz: ext_get_freq_kHz(),
			lat: (isFinite(tdoa.local.lat)? tdoa.local.lat : ''),
			lon: (isFinite(tdoa.local.lon)? tdoa.local.lon : ''),
			name: 'this receiver'
		});
		if (tdoa.panel.rows[0].error)
			tdoa.note = tdoa.panel.rows[0].error;
	}

	var controls_html =
		w3_div('id-tdoa-controls w3-text-white',
			w3_div('w3-medium w3-text-aqua', '<b>TDoA in this browser</b>'),
			w3_div('w3-tiny w3-margin-T-2',
				'Cross-correlates the GPS-stamped IQ of several receivers and solves for the' +
				' transmitter. HF only, and every station takes a sound channel:'),
			w3_div('id-tdoa-cost w3-tiny', tdoa_cost_html(tdoa.panel.valid().length, tdoa.panel.cfg.max_stations)),

			w3_col_percent('w3-margin-T-4',
				w3_input('', 'receiver http(s)://host:port', 'tdoa.input.origin', '', null, 'http://other:8073'), 46,
				w3_input('', 'kHz', 'tdoa.input.khz', '', null, '7750'), 12,
				w3_input('', 'name', 'tdoa.input.name', '', null, 'optional'), 18,
				'', 0
			),
			w3_col_percent('w3-margin-T-4',
				w3_input('', 'latitude', 'tdoa.input.lat', '', null, '47.123'), 16,
				w3_input('', 'longitude', 'tdoa.input.lon', '', null, '8.123'), 16,
				w3_div('',
					w3_inline('',
						w3_button('w3-padding-smaller w3-green', 'Add station', 'tdoa_add_station_cb'),
						w3_button('w3-padding-smaller', 'Add this receiver', 'tdoa_add_local_cb')
					)
				), 40,
				'', 0
			),

			w3_div('id-tdoa-rows-body', tdoa_rows_html(tdoa.panel.rows)),

			w3_inline('w3-margin-T-8 w3-halign-left/',
				w3_button('id-tdoa-start w3-padding-smaller w3-css-cyan', 'Start', 'tdoa_start_cb'),
				w3_button('w3-padding-smaller w3-css-yellow', 'Stop', 'tdoa_stop_cb'),
				w3_button('w3-padding-smaller w3-css-yellow', 'Clear result', 'tdoa_clear_cb')
			),
			w3_div('id-tdoa-note', tdoa_note_html())
		);

	var data_html =
		time_display_html('TDoA') +
		w3_div('id-tdoa-data-body|width:'+ tdoa.dataW +'px; height:'+ tdoa.dataH +'px; overflow:auto;',
			tdoa_data_html()
		);

	ext_panel_show(controls_html, data_html, null, 'tdoa_hide_cb');
	ext_set_controls_width_height(tdoa.ctrlW, 320);
	time_display_setup('TDoA');
}

function TDoA_environment_changed(changed)
{
	if (changed.resize)
		return;
}
