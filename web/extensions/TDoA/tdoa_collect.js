// One browser page holding the IQ of several receivers at the same time, which is
// what a TDoA measurement is made of: tdoa_stamps.js turns each station's blocks
// into a time axis and tdoa_dsp.js correlates the pairs and solves the position.
// Nothing is computed here. This is the part that opens the streams, keeps them
// honest, and says plainly when a station cannot be used.
//
// The wire facts it depends on, each read out of this tree rather than assumed:
//
// - /status is readable cross origin: every AJAX response carries
//   "Access-Control-Allow-Origin: *" (web/web.cpp), so the panel can ask a remote
//   receiver what it is able to do before spending one of its channels.
// - the connection has to authenticate before the receiver accepts anything else.
//   rx/rx_cmd.cpp: "SECURITY: we accept no incoming commands besides auth, options
//   and keepalive until auth is successful", so mode/agc/AR-OK sent before it are
//   dropped and CMD_ALL is never satisfied -- the socket stays open, no sample ever
//   arrives and nothing on the wire says why. The client sends "SET auth t=kiwi
//   p=<pwd>" and the receiver answers "MSG badp=<code>"; BADP_OK (rx/rx_cmd.h) is
//   the only code that opens it. This is not the one-time authkey, which is for the
//   admin AJAX uploads and "SET get_authkey" (an admin connection only).
// - the streams of one session are linked by the tstamp in the URL, and bit 62
//   (NEW_TSTAMP_SPACE, rx/rx_util.h) tells the server to skip its ip matching. A
//   second SND with the same tstamp at the same receiver is refused as a duplicate,
//   so each station gets its own. That tstamp is a 62-bit integer, past the precision
//   of a JS number, so a generated one is kept to a multiple of 1024: that is what
//   makes the decimal text in the URL come back as the same integer.
// - the receiver withholds sound data until it has seen mode, freq, passband, agc
//   and AR-OK (CMD_ALL, rx/rx_sound_cmd.h) and closes a connection that keeps
//   sending keepalives without ever completing that set (rx/rx_sound.cpp), so all
//   five are sent here and the keepalive comes from here.
// - the samples are little-endian only if the client asked ("SET little-endian",
//   rx/rx_sound_cmd.cpp) and every packet's flags byte says which it is. Reading
//   them the other way round turns the passband into noise and changes nothing else
//   about the session, so it is refused rather than decoded.
// - the nominal sample rate is not a constant: the server states it per connection
//   ("MSG audio_rate=", rx/rx_sound.cpp). It is what tdoa_stamps compares the rate
//   measured from the stamps against, so a station in a different rate mode is
//   caught by that comparison instead of being correlated anyway.
// - an https page cannot open ws:// (mixed content), so the page and every station
//   have to agree on the scheme. Refusing with a reason beats letting the browser
//   close the socket with nothing to show.
//
// Deliberate limits, because every station is a channel taken from a real receiver
// that other people may be listening to:
//
// - the station count is capped, and a receiver already at its user limit is refused
//   before connecting so the panel cannot be the reason a listener is turned away.
//   The receiver's own "MSG too_busy=" stays the authority; the /status check is only
//   an early, polite no.
// - the offer is re-read while collecting. tdoa_ch describes the present
//   (rx/iq_stamp.h): a sample clock can leave the GPS grid mid-session, and a stream
//   whose stamps stopped being trustworthy is worse than no stream at all.
// - each station's blocks are kept in a bounded ring. The oldest are dropped and the
//   count is reported, so a session that is short because it was capped reads as
//   short rather than as a full one.
// - a packet that is not IQ, not the right size, or big-endian is counted and
//   reported, never guessed at.

var tdoa_collect = {
	// one sound packet carries this many complex samples (FASTFIR_OUTBUF_SIZE),
	// the same number tdoa_stamps.block_samples uses
	block_samples: 512,

	// snd_pkt_iq_t (rx/rx_sound.h): id[3] flags seq[4] smeter[2]
	// last_gps_solution dummy gpssec(4) gpsnsec(4), then 512 I/Q pairs
	iq_header: 20,
	iq_bytes: 2068,
	real_bytes: 1034,

	// SND_FLAG_ (rx/rx_sound.cpp)
	flag_adc_ovfl: 0x02,
	flag_new_freq: 0x04,
	flag_iq: 0x08,
	flag_restart: 0x20,
	flag_le: 0x80,

	max_stations: 4,
	collect_s: 30,
	ring_s: 40,

	// only for sizing the ring before the station has said its own rate
	rate_sizing_hz: 12000,

	keepalive_s: 10,
	status_poll_s: 10,
	stall_s: 8,

	iq_low_cut: 0,
	iq_high_cut: 3000,

	// what the receiver shows in its user list for this connection. One token:
	// it goes into "SET ident_user=", which the server reads to the end of the line
	ident: 'TDoA-panel',

	// the connection type the panel authenticates as. Never 'admin': the panel takes
	// a listening channel and needs nothing else (rx/rx_cmd.cpp refuses a sound
	// stream that authenticates as anything but kiwi/prot/admin anyway)
	auth_type: 'kiwi',

	// the password to offer a receiver that asks for one, for stations the page has
	// no session with. '' means "send no password", which is what the browser client
	// sends for an open receiver (web/extensions/ext.js: p=#)
	pwd: '',

	// a /status body is a few hundred bytes; anything much bigger is an error page
	max_status_bytes: 16384
};

function tdoa_cfg(cfg)
{
	var o = {}, k;
	for (k in tdoa_collect) o[k] = tdoa_collect[k];
	for (k in (cfg || {})) o[k] = cfg[k];
	return o;
}

// the override rule the collect run uses for collect_s and status_poll_s: a
// run-level number wins, otherwise the configured one
function tdoa_stall_s(cfg, stall_s)
{
	return (stall_s > 0)? stall_s : cfg.stall_s;
}

// one station's ring capacity, in blocks
function tdoa_ring_blocks(cfg, nominal_rate)
{
	var hz = (nominal_rate > 0)? nominal_rate : cfg.rate_sizing_hz;
	return Math.ceil(cfg.ring_s * hz / cfg.block_samples) + 8;
}

// The /status text is "key=value" lines (rx/rx_server_ajax.cpp). The last one wins,
// as tests/receiver_device_check.js also assumes.
function tdoa_status_fields(text)
{
	var f = {};
	if (typeof text != 'string') return f;
	var lines = text.split('\n');
	for (var i = 0; i < lines.length; i++) {
		var eq = lines[i].indexOf('=');
		if (eq > 0) f[lines[i].slice(0, eq)] = lines[i].slice(eq + 1);
	}
	return f;
}

// Why this receiver will not put a GPS stamp on its IQ stream right now, or null if
// it will. tdoa_ch is -1 unless the sample clock is locked on both halves
// (iq_stamp_tdoa_channels() in rx/iq_stamp.h), and the two sample_clock= strings say
// which half is missing, so the reason here is the receiver's own words rather than
// a guess made from the failure.
function tdoa_status_refuse(fields)
{
	if (!fields) return 'no /status response';
	// an error page, a proxy's own page or a truncated body parses into fields that
	// mean nothing; sw_version= is on every real /status
	if (fields.sw_version === undefined) return 'the response is not a /status body';
	if (fields.tdoa_ch === undefined) return 'this receiver does not report tdoa_ch';

	var ch = parseInt(fields.tdoa_ch, 10);
	if (!(ch > 0)) {
		var why = [];
		if (fields.sample_clock !== undefined) why.push('sample_clock=' + fields.sample_clock);
		if (fields.sample_clock_gps !== undefined) why.push('sample_clock_gps=' + fields.sample_clock_gps);
		return 'no stamped IQ channels' + (why.length? ' (' + why.join(', ') + ')': '');
	}
	return null;
}

// Would there be a channel free for us? users/users_max are what /status reports, and
// the receiver's own answer stays authoritative; this only avoids taking the last one
// from a listener.
function tdoa_status_room(fields)
{
	var users = parseInt(fields.users, 10), max = parseInt(fields.users_max, 10);
	if (!(users >= 0) || !(max > 0)) return { room: true, why: 'user count not reported' };
	if (users >= max) return { room: false, why: 'receiver is at its user limit ' + users + '/' + max };
	return { room: true, why: users + '/' + max };
}

// The receiver's answer to "SET auth", as rx/rx_cmd.cpp sends it. The numbers are
// the BADP_ constants in rx/rx_cmd.h; tests/test_tdoa_collect.js reads that header
// and fails if this copy drifts, because a wrong number here turns a refusal into a
// success or the other way round.
var tdoa_badp = {
	0: 'ok',
	1: 'the receiver asked this connection to try again',
	2: 'the receiver is still deciding whether this connection is local',
	3: 'the receiver does not accept this connection from its address',
	4: 'the receiver has no admin password set',
	5: 'the receiver does not allow more than one connection',
	6: 'the receiver is updating its database',
	7: 'an admin connection is already open there'
};

// A station origin is a scheme, a host and an optional port: nothing else. A path, a
// query or a userinfo section here would either be a typo or someone else's URL.
function tdoa_parse_origin(origin)
{
	if (typeof origin != 'string') return { error: 'origin is not a string' };
	if (origin.indexOf('@') >= 0 || origin.indexOf('?') >= 0 || origin.indexOf('#') >= 0) {
		return { error: 'origin must not carry credentials, a query or a fragment: <' + origin + '>' };
	}
	var m = /^(http|https):\/\/(\[[0-9A-Fa-f:.]+\](?::[0-9]{1,5})?|[A-Za-z0-9._~%!$&'()*+,;=-]+(?::[0-9]{1,5})?)$/.exec(origin);
	if (!m) return { error: 'origin must be http(s)://host[:port], got <' + origin + '>' };
	return { scheme: m[1], host: m[2] };
}

// The tstamp a station's streams are linked by. Bit 62 is NEW_TSTAMP_SPACE, the space
// the server hands out in /VER and the one that skips ip matching. It is only exact
// as decimal text if the low bits are zero, so the value is built as a multiple of
// 1024 (the spacing of doubles at 2^62) and kept as a string from here on.
function tdoa_new_tstamp(rand, avoid)
{
	var base = 4611686018427387904;           // 2^62
	var used = {}, i;
	for (i = 0; i < (avoid || []).length; i++) used[avoid[i]] = true;
	for (i = 0; i < 100; i++) {
		var v = base + Math.floor((rand || Math.random)() * 0x1000000) * 1024;
		// a collision is not fatal, and giving up would cost a station its place in
		// the group: step forward instead, staying on the 1024 grid
		while (used[String(v)]) v += 1024;
		// the URL carries it to a %lld: if the text does not read back as the same
		// integer, two stations could end up sharing one session
		if (parseInt(String(v), 10) !== v) continue;
		return String(v);
	}
	return null;
}

// The sound-stream URL for a station, or the reason it cannot be opened. page_scheme
// is the scheme of the page the panel is running in.
function tdoa_ws_url(origin, tstamp, page_scheme)
{
	var o = tdoa_parse_origin(origin);
	if (o.error) return { error: o.error };
	if (typeof tstamp != 'string' || !/^[0-9]+$/.test(tstamp)) return { error: 'bad tstamp <' + tstamp + '>' };
	if (page_scheme === 'https:' && o.scheme === 'http') {
		return { error: 'this page is https, which cannot open ws:// to ' + origin };
	}
	if (page_scheme === 'http:' && o.scheme === 'https') {
		return { error: 'this page is http, so a wss:// station would need its own certificate check for ' + origin };
	}
	return { url: (o.scheme === 'https'? 'wss://': 'ws://') + o.host + '/kiwi/' + tstamp + '/SND' };
}

// ArrayBuffer or a Node Buffer -> a DataView, without instanceof (a module loaded in
// a vm context sees a different realm's ArrayBuffer than the caller made).
function as_data_view(buf)
{
	if (!buf) return null;
	try {
		if (buf.buffer && typeof buf.byteOffset == 'number') {
			return new DataView(buf.buffer, buf.byteOffset, buf.byteLength);
		}
		if (typeof buf.byteLength == 'number') return new DataView(buf, 0, buf.byteLength);
	} catch (ex) { }
	return null;
}

// The three id characters every frame on this socket starts with.
function tdoa_frame_id(buf)
{
	var dv = as_data_view(buf);
	if (dv == null || dv.byteLength < 3) return null;
	return String.fromCharCode(dv.getUint8(0), dv.getUint8(1), dv.getUint8(2));
}

// The text of a "MSG"/"CLI" frame.
function tdoa_frame_text(buf)
{
	var dv = as_data_view(buf);
	var u8 = new Uint8Array(dv.buffer, dv.byteOffset, dv.byteLength);
	var out = '';
	for (var i = 0; i < u8.length; i++) out += String.fromCharCode(u8[i]);
	return out.replace(/\s+$/, '');
}

// One websocket binary frame -> the block tdoa_stamp_axis wants, or the reason the
// frame is not one. The sample order is the server's: I then Q, both s2_t.
function tdoa_iq_packet(buf, cfg)
{
	var dv = as_data_view(buf);
	if (dv == null) return { error: 'frame is not binary data' };
	var n = dv.byteLength;
	if (n < 10) return { error: 'frame is too short (' + n + ' bytes)' };

	var id = String.fromCharCode(dv.getUint8(0), dv.getUint8(1), dv.getUint8(2));
	if (id != 'SND') return { error: 'not a sound packet <' + id + '>' };

	var flags = dv.getUint8(3);
	if (!(flags & cfg.flag_iq)) {
		return { error: (n === cfg.real_bytes)? 'the stream is audio, not IQ': 'not an IQ packet (' + n + ' bytes)' };
	}
	if (n !== cfg.iq_bytes) return { error: 'IQ frame is ' + n + '/' + cfg.iq_bytes + ' bytes' };
	if (!(flags & cfg.flag_le)) {
		return { error: 'samples are big-endian: "SET little-endian" was not accepted' };
	}

	var gpsnsec = dv.getUint32(16, true);
	if (gpsnsec >= 1000000000) return { error: 'gpsnsec ' + gpsnsec + ' is outside its second' };

	var re = new Int16Array(cfg.block_samples), im = new Int16Array(cfg.block_samples);
	for (var i = 0; i < cfg.block_samples; i++) {
		var at = cfg.iq_header + i * 4;
		re[i] = dv.getInt16(at, true);
		im[i] = dv.getInt16(at + 2, true);
	}

	return {
		block: {
			re: re, im: im,
			last: dv.getUint8(10),
			gpssec: dv.getUint32(12, true),
			gpsnsec: gpsnsec
		},
		seq: dv.getUint32(4, true),
		adc_ovfl: (flags & cfg.flag_adc_ovfl) != 0,
		new_freq: (flags & cfg.flag_new_freq) != 0,
		restart: (flags & cfg.flag_restart) != 0
	};
}

// One receiver the group is sampling. `dep` is the outside world, injected so the
// state machine is testable without a browser and without a receiver:
//   dep.fetch(url)        -> Promise of { status, body }
//   dep.open_ws(url)      -> a WebSocket-like object (send/close, binaryType,
//                            onopen/onmessage/onerror/onclose)
//   dep.now()             -> ms
//   dep.random()          -> [0,1)
//   dep.page_scheme       -> 'http:' or 'https:', the scheme of the page
//   dep.log(text)         -> optional
function tdoa_station(g, origin, opts)
{
	var cfg = g.cfg, dep = g.dep;
	var o = opts || {};

	var st = {
		origin: origin,
		name: o.name || origin,
		freq_khz: (typeof o.freq_khz == 'number' && isFinite(o.freq_khz))? o.freq_khz : NaN,
		tstamp: o.tstamp || null,

		// what to answer a receiver that wants a password. Reported nowhere: it is a
		// secret, and the station's reason says only that the receiver refused
		pwd: (typeof o.pwd == 'string')? o.pwd : (cfg.pwd || ''),
		authed: false,
		badp: null,

		// init -> status (can stamp, has a channel) -> ready (socket open) ->
		// streaming; refused/stale/closed say why in reason
		state: 'init',
		reason: null,

		status: null, sw_version: null, tdoa_ch: null, nominal_rate: null,
		blocks: [], packets: 0, ignored: 0, bad: 0, bad_example: null,
		seq_gaps: 0, seq_lost: 0, overload: 0, retunes: 0, restarts: 0, evicted: 0,
		last_seq: null, last_packet_ms: null, opened_ms: null, closed_ms: null,
		ws: null, sent: [], closing: false
	};

	function refuse(why)
	{
		if (!st.reason) st.reason = why;
		st.state = (st.packets > 0 && (st.state == 'streaming' || st.state == 'ready'))? 'stale': 'refused';
		return st;
	}

	st.sent_command = function(s)
	{
		st.sent.push(s);
		if (st.ws) st.ws.send(s);
	};

	// First, and alone: until the receiver answers badp=0 it drops every other
	// command this connection sends. The password is percent-encoded because the
	// server sscanf()s the field and then URL-decodes it, so an unencoded space or
	// '&' would end the command early; '' is sent as the '#' the browser client uses
	// for an open receiver.
	st.send_auth = function()
	{
		var enc = encodeURIComponent(st.pwd || '');
		st.sent_command('SET auth t=' + cfg.auth_type + ' p=' + (enc != ''? enc : '#'));
		return st;
	};

	// The five commands CMD_ALL is made of, plus the two that decide how the samples
	// are laid out and what the receiver's user list calls this connection.
	st.send_setup = function()
	{
		st.sent_command('SERVER DE CLIENT ' + cfg.ident + ' SND');
		st.sent_command('SET ident_user=' + cfg.ident);
		st.sent_command('SET mod=IQ low_cut=' + cfg.iq_low_cut + ' high_cut=' + cfg.iq_high_cut +
		                ' freq=' + st.freq_khz + ' param=0');
		// the AGC settings are not used by the IQ demodulator, but CMD_AGC is what
		// lets the server start the data pump at all
		st.sent_command('SET agc=0 hang=0 thresh=0 slope=0 decay=0 manGain=0');
		// out != in would ask the server to resample, and resampling is exactly what
		// puts samples off the grid the stamps describe
		st.sent_command('SET AR OK in=' + (st.nominal_rate || cfg.rate_sizing_hz) +
		                ' out=' + (st.nominal_rate || cfg.rate_sizing_hz));
		st.sent_command('SET little-endian');
		return st;
	};

	st.keepalive = function()
	{
		if (st.ws && (st.state == 'ready' || st.state == 'streaming')) st.sent_command('SET keepalive');
		return st;
	};

	// "MSG name=value ..." on the same socket, before and between the data
	st.note_text = function(s)
	{
		if (typeof s != 'string' || s.indexOf('MSG ') !== 0) return st;
		var parts = s.split(' ');
		for (var i = 1; i < parts.length; i++) {
			var eq = parts[i].indexOf('=');
			// some of these carry no value at all ("MSG exclusive_use",
			// "MSG password_timeout"), so a bare word is a name as much as name= is
			var name = (eq < 0)? parts[i]: parts[i].slice(0, eq);
			var val = (eq < 0)? '': parts[i].slice(eq + 1);
			if (name == 'audio_rate') {
				var hz = parseInt(val, 10);
				if (!(hz > 0)) { refuse('audio_rate=' + val); continue; }
				// the rate the server states is the one the samples will be at, so the
				// AR OK passband is re-sent against it rather than against the sizing
				// guess used before the socket opened
				if (st.nominal_rate !== null && st.nominal_rate !== hz) {
					refuse('audio_rate changed mid-session: ' + st.nominal_rate + ' then ' + hz);
					continue;
				}
				st.nominal_rate = hz;
				if (st.ws && (st.state == 'ready' || st.state == 'streaming')) {
					st.sent_command('SET AR OK in=' + hz + ' out=' + hz);
				}
			}
			else if (name == 'badp') {
				// the whole of the auth answer: nothing else this connection sends
				// will be believed until this says 0
				var code = parseInt(val, 10);
				st.badp = (isNaN(code))? null : code;
				if (st.authed) continue;
				if (code !== 0) {
					refuse('the receiver refused this connection: ' +
					       (tdoa_badp[code] || ('badp=' + val)));
					continue;
				}
				st.authed = true;
				// only now does the receiver accept the rest, and the data pump only
				// starts for this channel once CMD_ALL is complete
				if (st.ws && st.state == 'ready') st.send_setup();
			}
			else if (name == 'too_busy') refuse('the receiver has no channel free (too_busy=' + val + ')');
			else if (name == 'exclusive_use') refuse('the receiver is locked for exclusive use');
			else if (name == 'reason_disabled') refuse('the receiver says it is disabled: ' + val);
			else if (name == 'password_timeout') refuse('the receiver gave up waiting to authenticate the connection');
			else if (name == 'kick_client') refuse('the receiver closed the connection');
			else if (name == 'redirect') refuse('the receiver sent this connection elsewhere: ' + val);
		}
		return st;
	};

	st.note_message = function(ev)
	{
		var d = (ev && ev.data !== undefined)? ev.data : ev;
		if (typeof d == 'string') return st.note_text(d);

		// The text arrives as binary too: support/misc.cpp sends every frame, the
		// "MSG ..." lines included, with WEBSOCKET_OPCODE_BINARY, so a browser hands
		// over an ArrayBuffer for the auth answer and the audio_rate line as much as
		// for the samples. Reading the id is what the client itself does
		// (web/kiwi/kiwi_util.js:on_ws_recv), and skipping it loses badp=0: the setup
		// is then never sent, no sample ever arrives and the receiver looks silent.
		var id = tdoa_frame_id(d);
		if (id == 'MSG') return st.note_text(tdoa_frame_text(d));
		// the server's console log for this connection: not a sample, not a message
		if (id == 'CLI') return st;
		return st.note_packet(d);
	};

	st.note_packet = function(buf)
	{
		// after a refusal the receiver may still have frames in flight; they are not
		// samples any more, they are the reason the station is not in the group
		if (st.state == 'refused' || st.state == 'stale' || st.state == 'closed') {
			st.ignored++;
			return st;
		}

		var r = tdoa_iq_packet(buf, cfg);
		if (r.error) {
			st.bad++;
			if (!st.bad_example) st.bad_example = r.error;
			// a first frame that is not IQ means the mode never took; there is no
			// point collecting anything else
			if (st.packets === 0) refuse(r.error);
			return st;
		}

		st.packets++;
		st.last_packet_ms = dep.now();
		if (st.state == 'ready') st.state = 'streaming';

		if (r.restart) { st.last_seq = null; st.restarts++; }
		if (st.last_seq !== null && r.seq !== st.last_seq + 1) {
			st.seq_gaps++;
			// the server counts every packet it makes, so a jump is packets it sent
			// and the socket did not deliver (rx/rx_sound.cpp:s->seq)
			var miss = r.seq - st.last_seq - 1;
			if (miss > 0) st.seq_lost += miss;
		}
		st.last_seq = r.seq;

		var b = r.block;
		// a retune or a composer restart moves the phase of what is being correlated
		// without moving the stamps, so the block is marked and the axis makes it a
		// gap: a window that straddles it is not one measurement
		if (r.new_freq || r.restart) {
			b.discont = true;
			if (r.new_freq) st.retunes++;
		}
		if (r.adc_ovfl) st.overload++;

		st.blocks.push(b);
		var cap = tdoa_ring_blocks(cfg, st.nominal_rate);
		if (st.blocks.length > cap) {
			var drop = st.blocks.length - cap;
			st.blocks.splice(0, drop);
			st.evicted += drop;
		}
		return st;
	};

	st.close = function()
	{
		// the socket's onclose fires for our own close() too; only one of those means
		// the receiver stopped sending
		st.closing = true;
		if (st.closed_ms === null) st.closed_ms = dep.now();
		if (st.ws) {
			try { st.ws.close(); } catch (ex) { }
			st.ws = null;
		}
		return st;
	};

	// ask the receiver what it can still do: the offer is a statement about now
	st.read_status = function()
	{
		return g.get_status(st.origin).then(function(fields) {
			st.status = fields;
			st.sw_version = fields.sw_version;
			var ch = parseInt(fields.tdoa_ch, 10);
			st.tdoa_ch = isFinite(ch)? ch : null;
			var why = tdoa_status_refuse(fields);
			if (why) return refuse(why);
			var room = tdoa_status_room(fields);
			if (!room.room) return refuse(room.why);
			if (st.state == 'init') st.state = 'status';
			return st;
		}, function(err) {
			return refuse('status: ' + err);
		});
	};

	st.poll_status = function()
	{
		return st.read_status().then(function() {
			if ((st.state == 'refused' || st.state == 'stale') && st.ws) st.close();
			return st;
		});
	};

	st.connect = function()
	{
		var u = tdoa_ws_url(st.origin, st.tstamp, dep.page_scheme);
		if (u.error) { refuse(u.error); return Promise.reject(st); }
		if (!(st.freq_khz > 0)) { refuse('no frequency given for ' + st.origin); return Promise.reject(st); }

		return new Promise(function(resolve, reject) {
			var ws;
			try { ws = dep.open_ws(u.url); } catch (ex) { refuse('socket: ' + ex); return reject(st); }
			if (!ws || typeof ws.send != 'function') { refuse('the browser would not open ' + u.url); return reject(st); }

			st.ws = ws;
			ws.binaryType = 'arraybuffer';
			var settled = false;

			ws.onopen = function() {
				st.opened_ms = dep.now();
				st.state = 'ready';
				// not the setup: the receiver would drop it. Everything else goes out
				// when badp=0 comes back (st.note_text)
				st.send_auth();
				if (!settled) { settled = true; resolve(st); }
			};
			ws.onmessage = function(ev) {
				st.note_message(ev);
			};
			ws.onerror = function() {
				// an error after the socket opened is a refusal too; only the
				// connect promise cares about whether it has already settled
				refuse('socket error');
				if (!settled) { settled = true; reject(st); }
			};
			ws.onclose = function() {
				if (!st.closing && (st.state == 'ready' || st.state == 'streaming')) {
					refuse(st.reason || 'the receiver closed the stream');
					st.closing = false;
					st.close();
				}
				if (!settled) { settled = true; reject(st); }
			};
		});
	};

	// stall_s is a parameter rather than cfg.stall_s because a collect run can be
	// told to give up sooner than the panel default, and it has to judge the
	// stations and report the reason with the same number.
	st.stalled = function(stall_s)
	{
		// a station that authenticated but never started streaming is as unusable as
		// one that stopped: measure from the first packet if there was one, and from
		// the socket opening if there never was
		if (st.state != 'streaming' && st.state != 'ready') return false;
		var since = (st.last_packet_ms !== null)? st.last_packet_ms : st.opened_ms;
		if (since === null) return false;
		return (dep.now() - since) > tdoa_stall_s(cfg, stall_s) * 1000;
	};

	// Give up on a station that stopped producing, in its own words: a connection the
	// receiver never answered is not the same failure as one that answered and then
	// went quiet, and an operator reading the report has to be able to tell them apart.
	// timed is true when the station is dropped for going quiet for stall_s and
	// false when the collection simply ended with the station silent.
	st.stalled_out = function(stall_s, timed)
	{
		if (st.state == 'refused' || st.state == 'stale' || st.state == 'closed') return st;
		// a station that streamed and then went quiet is stale (its blocks are
		// already in the ring); one that never streamed was never in the group
		st.state = (st.packets > 0)? 'stale': 'refused';
		if (!st.reason) {
			if (!st.authed)
				st.reason = 'the receiver never answered "SET auth" with badp=';
			else if (timed)
				st.reason = 'no samples for ' + tdoa_stall_s(cfg, stall_s) + ' s';
			else
				st.reason = 'no samples arrived';
		}
		st.close();
		return st;
	};

	// the axis for this station: blocks -> a time for every sample
	st.stream = function(opts)
	{
		var o = { rate: st.nominal_rate || 0 }, k;
		for (k in (opts || {})) o[k] = opts[k];
		var s = tdoa_stamp_axis(st.blocks, o);
		s.name = st.name;
		s.origin = st.origin;
		return s;
	};

	st.info = function()
	{
		var cap = tdoa_ring_blocks(cfg, st.nominal_rate);
		return {
			name: st.name, origin: st.origin, state: st.state, reason: st.reason,
			authed: st.authed, badp: st.badp,
			freq_khz: st.freq_khz, tdoa_ch: st.tdoa_ch, sw_version: st.sw_version,
			nominal_rate: st.nominal_rate, blocks: st.blocks.length, ring_blocks: cap,
			packets: st.packets, ignored: st.ignored, bad: st.bad, bad_example: st.bad_example,
			seq_gaps: st.seq_gaps, seq_lost: st.seq_lost, overload: st.overload,
			retunes: st.retunes, restarts: st.restarts, evicted: st.evicted,
			seconds: st.nominal_rate > 0? st.blocks.length * cfg.block_samples / st.nominal_rate : 0
		};
	};

	// a missing tstamp is caught by tdoa_ws_url() when the station connects, which is
	// the only place it matters; refusing it here would give a station that was
	// declined for another reason a second, wrong reason
	return st;
}

// A group of stations to sample at once.
function tdoa_group(dep, cfg)
{
	if (!dep || typeof dep.fetch != 'function' || typeof dep.open_ws != 'function' || typeof dep.now != 'function') {
		throw new Error('tdoa_group needs dep.fetch, dep.open_ws and dep.now');
	}
	var g = { cfg: tdoa_cfg(cfg), dep: dep, stations: [] };

	g.get_status = function(origin)
	{
		var o = tdoa_parse_origin(origin);
		if (o.error) return Promise.reject(o.error);
		return Promise.resolve(dep.fetch(origin + '/status')).then(function(res) {
			if (!res) throw 'no response';
			if (res.status !== 200) throw 'HTTP ' + res.status;
			if (typeof res.body != 'string') throw 'the body is not text';
			if (res.body.length > g.cfg.max_status_bytes) throw 'the body is ' + res.body.length + ' bytes';
			return tdoa_status_fields(res.body);
		});
	};

	g.add = function(origin, opts)
	{
		var o = opts || {};
		var stamps = [];
		for (var i = 0; i < g.stations.length; i++) {
			stamps.push(g.stations[i].tstamp);
			if (g.stations[i].origin === origin) {
				var dup = tdoa_station(g, origin, o);
				dup.reason = st_reason_dup(origin);
				dup.state = 'refused';
				g.stations.push(dup);
				return dup;
			}
		}
		if (g.stations.length >= g.cfg.max_stations) {
			var over = tdoa_station(g, origin, o);
			over.state = 'refused';
			over.reason = 'the panel takes at most ' + g.cfg.max_stations + ' receivers at a time';
			g.stations.push(over);
			return over;
		}

		o = JSON.parse(JSON.stringify(o));
		o.tstamp = tdoa_new_tstamp(dep.random, stamps);
		var st = tdoa_station(g, origin, o);
		if (!o.tstamp) { st.state = 'refused'; st.reason = 'cannot make a session tstamp'; }
		g.stations.push(st);
		return st;
	};

	function st_reason_dup(origin)
	{
		return origin + ' is already in the group; TDoA measures between places, not between channels';
	}

	g.streaming = function()
	{
		var n = 0;
		for (var i = 0; i < g.stations.length; i++) {
			var s = g.stations[i].state;
			if (s == 'streaming' || s == 'ready') n++;
		}
		return n;
	};

	g.stop = function()
	{
		for (var i = 0; i < g.stations.length; i++) g.stations[i].close();
		return g;
	};

	// the axes, each one's own verdict, the common span and the group verdict
	g.result = function(opts)
	{
		var out = { stations: [], axes: [], span: null, accept: 'no streams', ok: false };
		var axes = [];
		for (var i = 0; i < g.stations.length; i++) {
			var st = g.stations[i], info = st.info();
			// stale/refused stations keep their blocks in the report, but a station
			// the receiver stopped vouching for mid-session is not a station to put
			// in a fix; its stamps are the thing that became untrusted
			if (st.blocks.length > 0 && st.state != 'refused' && st.state != 'stale') {
				var s = st.stream(opts);
				// without the rate the receiver opened the session at there is nothing
				// to compare the stamps against, and a clock that was corrected without
				// an anchor is exactly what that comparison catches
				info.axis = (st.nominal_rate > 0)? tdoa_axis_accept(s, { rate: st.nominal_rate })
				                                : 'the receiver never stated its sample rate';
				if (info.axis === null) axes.push(s);
			}
			else if (info.state == 'streaming' || info.state == 'closed') {
				info.axis = info.reason || 'no samples';
			}
			else {
				info.axis = info.reason || 'not sampling';
			}
			out.stations.push(info);
		}
		out.axes = axes;

		// the axes here have already passed their own check, so a station that
		// arrived silent or off its own grid is out of the group and shows up in
		// stations[] with its reason; what is left is judged together
		out.span = tdoa_common_span(axes, opts);
		out.accept = tdoa_group_accept(axes, out.span, opts);
		out.ok = (out.accept === null);
		return out;
	};

	return g;
}

/**
 * Ask each receiver in turn, connect the ones that can stamp and have a channel,
 * collect for `collect_s` while re-reading the offer and keeping the sockets alive,
 * then close everything and hand back the axes with the group verdict.
 *
 * Sequential on purpose: the receivers may be three strangers' boxes, and a
 * simultaneous burst of connection attempts is how a scanner looks.
 */
// one poll of one station: re-read the offer, then keep the socket alive. Its own
// function because a closure over the loop variable would poll one station N times.
function tdoa_tick_station(st)
{
	return function() {
		return st.poll_status().then(function() { return st.keepalive(); });
	};
}

function tdoa_collect_run(g, opts)
{
	var o = opts || {}, cfg = g.cfg, dep = g.dep;
	var collect_s = (o.collect_s > 0)? o.collect_s : cfg.collect_s;
	var poll_ms = (o.status_poll_s > 0? o.status_poll_s : cfg.status_poll_s) * 1000;
	var stall_s = tdoa_stall_s(cfg, o.stall_s);

	var chain = Promise.resolve();
	g.stations.forEach(function(st) {
		chain = chain.then(function() {
			return st.read_status().then(function() {
				if (st.state != 'status') return st;
				return st.connect().then(null, function() { return st; });
			});
		});
	});

	return chain.then(function() {
		// A station whose /status declined it, or whose socket was never opened, is
		// out before anything is spent polling it. A station whose socket opened is
		// not judged here: the receiver has until stall_s to answer the auth and
		// start the pump, and refusing it in the moment after the socket opened is
		// how a working receiver reads as a silent one.
		for (var i = 0; i < g.stations.length; i++) {
			var st = g.stations[i];
			if (st.state == 'status' && st.packets === 0) st.close();
		}

		function check_stalls() {
			for (var j = 0; j < g.stations.length; j++) {
				var s2 = g.stations[j];
				if (s2.stalled(stall_s)) s2.stalled_out(stall_s, true);
			}
		}

		var collect_ms = collect_s * 1000, elapsed = 0;
		function tick() {
			check_stalls();
			if (elapsed >= collect_ms) return Promise.resolve();

			var batch = Promise.resolve();
			for (var i = 0; i < g.stations.length; i++) {
				var st2 = g.stations[i];
				if (st2.state != 'streaming' && st2.state != 'ready') continue;
				batch = batch.then(tdoa_tick_station(st2));
			}

			// a step never overshoots the collection window, or a short collect_s
			// would spend a whole poll interval past it and judge the stations at the
			// wrong time
			var step = Math.min(poll_ms, collect_ms - elapsed);
			return batch.then(function() {
				return (typeof dep.sleep_ms == 'function')? dep.sleep_ms(step): Promise.resolve();
			}).then(function() {
				elapsed += step;
				return tick();
			});
		}
		return tick();
	}).then(function() {
		// an accepted socket that never produced a frame took a channel and gave
		// nothing back; it is out of the group, and its reason says which half of
		// the handshake failed
		for (var i = 0; i < g.stations.length; i++) {
			var st = g.stations[i];
			if (st.state == 'ready' && st.packets === 0) st.stalled_out(stall_s, false);
		}
		g.stop();
		return g.result(o);
	});
}
