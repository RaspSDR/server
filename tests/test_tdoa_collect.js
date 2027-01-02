// The panel half of TDoA: one browser page sampling several receivers at once.
//
// Nothing here needs a receiver or a browser. A fake /status and a fake socket say
// what the receiver did (it can stamp, it cannot, it has no channel, it changed its
// mind mid-session, it closed the socket, it sent an audio packet, it skipped
// sequence numbers) and the checks are on what the panel is then allowed to
// conclude and what it is obliged to report. Every rejection path matters more than
// the successful one: the failure of a TDoA attempt is a number that looks right,
// so the only safe design is one that refuses with a stated reason.

const assert = require('assert');
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const ctx = vm.createContext({ Math, Float64Array, Int16Array, Uint8Array, ArrayBuffer, DataView, Promise, JSON, Error, console });
for (const f of ['tdoa_dsp.js', 'tdoa_stamps.js', 'tdoa_collect.js'])
    vm.runInContext(fs.readFileSync(path.join(__dirname, '../web/extensions/TDoA', f), 'utf8'),
        ctx, { filename: f });

const CFG = ctx.tdoa_collect;
const BS = CFG.block_samples;
const TS_BIT = 4611686018427387904;      // 2^62, NEW_TSTAMP_SPACE

// ---- what a receiver says, and what a packet looks like ----

function status_body(fields) {
    const f = Object.assign({
        sw_version: 'Web888_v2026.1227', users: '1', users_max: '25',
        tdoa_ch: '12', sample_clock: 'locked', sample_clock_gps: 'locked'
    }, fields);
    // an undefined value in the overrides means the field is not there at all
    for (const k of Object.keys(f)) if (f[k] === undefined) delete f[k];
    return Object.keys(f).map(k => `${k}=${f[k]}`).join('\n') + '\n';
}

// one snd_pkt_iq_t frame. `sec` is the GPS-week second the server stamped it with,
// split into whole seconds and ns exactly as the wire does.
function iq_packet(o) {
    const ab = new ctx.ArrayBuffer(o.bytes === undefined ? CFG.iq_bytes : o.bytes);
    const dv = new ctx.DataView(ab);
    dv.setUint8(0, 0x53); dv.setUint8(1, 0x4e); dv.setUint8(2, 0x44);       // "SND"
    dv.setUint8(3, o.flags === undefined ? (CFG.flag_iq | CFG.flag_le) : o.flags);
    dv.setUint32(4, o.seq || 0, true);
    dv.setUint8(10, o.last === undefined ? 3 : o.last);
    const sec = o.sec === undefined ? 300000 : o.sec;
    dv.setUint32(12, Math.floor(sec), true);
    dv.setUint32(16, o.ns === undefined ? Math.round((sec - Math.floor(sec)) * 1e9) : o.ns, true);
    if (!o.zero) {
        for (let i = 0; 20 + i * 4 + 3 < ab.byteLength; i++) {
            dv.setInt16(20 + i * 4, Math.round(3000 * Math.sin(0.02 * i)), true);
            dv.setInt16(20 + i * 4 + 2, Math.round(3000 * Math.cos(0.02 * i)), true);
        }
    }
    if (o.id) for (let i = 0; i < 3; i++) dv.setUint8(i, o.id.charCodeAt(i));
    return ab;
}

// What a text line looks like on the wire. support/misc.cpp sends every frame,
// "MSG ..." included, with WEBSOCKET_OPCODE_BINARY, so a browser's onmessage gets
// an ArrayBuffer for the auth answer and the audio_rate line exactly as it does for
// the samples. The fakes deliver text that way; the escape hatch is dep.text_frames
// = false for the one case that keeps the plain-string branch honest.
function text_frame(s) {
    const ab = new ctx.ArrayBuffer(s.length);
    const u8 = new ctx.Uint8Array(ab);
    for (let i = 0; i < s.length; i++) u8[i] = s.charCodeAt(i);
    return ab;
}

function text_out(dep) {
    return (dep.text_frames === false) ? ((s) => s) : ((s) => text_frame(s));
}

// A socket the test drives. The browser never opens synchronously and never hands
// over samples before the page has had a chance to attach its handlers, so neither
// does this: open and the first frames are one microtask later.
//
// What the receiver does is chosen per URL, which is what makes the interesting
// cases (a station in another rate mode, a silent station, a station that started
// late, a receiver that will not say its rate) ordinary setup rather than a fight
// with the microtask queue.
// A receiver answers "SET auth" with "MSG badp=<code>" and ships data only for a
// connection it authenticated (rx/rx_cmd.cpp drops every other command until it
// does), so this fake does the same. dep.auth(url, ws) is the receiver's policy:
// a number is the code it answers with, 'none' is a receiver that never answers.
//
// The policy is re-asked at every command the page sends while the answer is
// outstanding, which is what lets a case say "this receiver takes a round trip to
// answer" instead of only "answers now" or "never".
function fake_ws(dep, url) {
    const TX = text_out(dep);
    const ws = {
        url, sent: [], open: false, closed: false, binaryType: '',
        send(s) {
            ws.sent.push(s);
            if (s.indexOf('SET auth ') === 0) ws.auth_requested = true;
            if (!ws.auth_requested || ws.auth_answered) return;
            const code = (typeof dep.auth == 'function') ? dep.auth(url, ws) : 0;
            if (code === 'none') return;
            ws.auth_answered = true;
            Promise.resolve().then(() => {
                if (ws.closed || !ws.onmessage) return;
                ws.onmessage({ data: `MSG badp=${code}` });
                if (code === 0) ship();
            });
        },
        close() { ws.closed = true; if (ws.onclose) ws.onclose(); }
    };
    dep.sockets.push(ws);

    function ship() {
        if (ws.closed || !ws.onmessage) return;
        const rate = (dep.rate && dep.rate(url)) || 12000;
        const n = (dep.n && dep.n(url)) || 0;
        if (n <= 0) return;
        if (!(dep.no_rate && dep.no_rate(url)))
            ws.onmessage({ data: TX(`MSG audio_init=0 audio_rate=${rate} sample_rate=${rate}.000000`) });
        const t0 = (dep.t0 && dep.t0(url)) || 300000;
        const zero = !!(dep.zero && dep.zero(url));
        for (let i = 0; i < n; i++)
            ws.onmessage({ data: iq_packet({ sec: t0 + i * BS / rate, seq: i, zero, last: i % 24 }) });
    }

    Promise.resolve().then(() => {
        if (ws.closed || !ws.onopen) return;
        ws.onopen();
    });
    return ws;
}

function make_dep(cfg_over) {
    const dep = {
        sockets: [], fetches: {}, status: {}, responses: {}, page_scheme: 'http:',
        t: 1000, rand_i: 0,
        now: () => dep.t,
        random: () => 0.01 + 0.125 * (dep.rand_i++ % 8),
        sleep_ms: (ms) => { dep.t += ms; return Promise.resolve(); },
        fetch: (url) => {
            const origin = url.replace(/\/status$/, '');
            dep.fetches[origin] = (dep.fetches[origin] || 0) + 1;
            const s = dep.status[origin];
            if (s instanceof Error) return Promise.reject(s.message);
            if (s === undefined) return Promise.reject('nothing answering at ' + url);
            return Promise.resolve({ status: 200, body: typeof s === 'function' ? s(dep.fetches[origin]) : s });
        },
        open_ws: (url) => fake_ws(dep, url)
    };
    if (cfg_over) Object.assign(dep, cfg_over);
    return dep;
}

function group_with(dep, stations, cfg) {
    const g = ctx.tdoa_group(dep, cfg);
    for (const s of stations) g.add(s.origin, { freq_khz: s.freq_khz || 7750 });
    return g;
}

function ok_station(origin, freq) {
    return { origin, freq_khz: freq };
}

// feed `n` IQ frames one block apart at `rate`, as a stamped receiver sends them
function feed(ws, n, opts) {
    const o = opts || {};
    const rate = o.rate || 12000, t0 = o.t0 === undefined ? 300000 : o.t0;
    for (let i = 0; i < n; i++) {
        let seq = (o.seq0 || 0) + i;
        if (o.gap_at !== undefined && i >= o.gap_at) seq += o.gap;
        let flags = o.flags;
        if (o.new_freq_at === i) flags = (flags || (CFG.flag_iq | CFG.flag_le)) | CFG.flag_new_freq;
        if (o.restart_at === i) flags = (flags || (CFG.flag_iq | CFG.flag_le)) | CFG.flag_restart;
        ws.onmessage({ data: iq_packet({ sec: t0 + i * BS / rate, seq, flags,
                                         last: o.last === undefined ? i % 24 : o.last,
                                         bytes: o.bytes_at === i ? o.bytes : undefined }) });
    }
}

// open a station's socket and let the setup handshake run
async function open_socket(st, dep, rate_msg) {
    const p = st.connect();
    await Promise.resolve();
    const ws = dep.sockets[dep.sockets.length - 1];
    assert.ok(ws, 'a socket was opened');
    if (rate_msg !== false) {
        ws.onmessage({ data: text_frame('MSG center_freq=6000 bandwidth=12000 adc_clk_nom=122880000') });
        ws.onmessage({ data: text_frame(`MSG audio_init=0 audio_rate=${rate_msg || 12000} sample_rate=12000.000000`) });
    }
    await p;
    return ws;
}

const cases = [];
function test(name, fn) { cases.push([name, fn]); }

// ---------------------------------------------------------------- /status

test('the receiver refusing is reported in its own words', () => {
    const why = ctx.tdoa_status_refuse(ctx.tdoa_status_fields(status_body({
        tdoa_ch: '-1', sample_clock: 'locked', sample_clock_gps: 'no anchor' })));
    assert.ok(why && why.indexOf('no stamped IQ channels') === 0, why);
    assert.ok(/sample_clock=locked/.test(why) && /sample_clock_gps=no anchor/.test(why), why);
    assert.strictEqual(ctx.tdoa_status_refuse(ctx.tdoa_status_fields(status_body({}))), null);
    // tdoa_ch is a channel count: 0 is as unusable as -1
    assert.ok(/no stamped IQ channels/.test(ctx.tdoa_status_refuse(ctx.tdoa_status_fields(status_body({ tdoa_ch: '0' })))));
    assert.ok(/does not report tdoa_ch/.test(
        ctx.tdoa_status_refuse(ctx.tdoa_status_fields(status_body({ tdoa_ch: undefined })))));
    assert.ok(/does not report tdoa_ch/.test(
        ctx.tdoa_status_refuse(ctx.tdoa_status_fields('sw_version=X\n'.replace('tdoa_ch', 'other')))));
    // a number that is not a number is not a channel count either
    assert.ok(/no stamped IQ channels/.test(ctx.tdoa_status_refuse(ctx.tdoa_status_fields(status_body({ tdoa_ch: 'many' })))));
});

test('a page that is not /status is refused instead of parsed', () => {
    const portal = '<html><head><title>Sign in</title></head><body>hello</body></html>';
    assert.ok(/not a \/status body/.test(ctx.tdoa_status_refuse(ctx.tdoa_status_fields(portal))));
    assert.ok(/not a \/status body/.test(ctx.tdoa_status_refuse(ctx.tdoa_status_fields(''))));
    assert.ok(/no \/status response/.test(ctx.tdoa_status_refuse(null)));
});

test('a receiver already at its limit is left alone', () => {
    assert.strictEqual(ctx.tdoa_status_room(ctx.tdoa_status_fields(status_body({ users: '2', users_max: '25' }))).room, true);
    const full = ctx.tdoa_status_room(ctx.tdoa_status_fields(status_body({ users: '25', users_max: '25' })));
    assert.strictEqual(full.room, false);
    assert.ok(/user limit 25\/25/.test(full.why), full.why);
    // not knowing the count is not a reason to refuse: the receiver's own too_busy
    // is the authority, this check only avoids taking the last channel
    assert.strictEqual(ctx.tdoa_status_room({}).room, true);
    assert.ok(/not reported/.test(ctx.tdoa_status_room({}).why));
});

test('the /status body has to be a body', async () => {
    const dep = make_dep();
    dep.status['http://a:8073'] = 'x'.repeat(CFG.max_status_bytes + 1);
    await assert.rejects(() => ctx.tdoa_group(dep, {}).get_status('http://a:8073'), /bytes/);
    dep.status['http://b:8073'] = new Error('connection refused');
    const g = group_with(dep, [{ origin: 'http://b:8073' }]);
    await g.stations[0].read_status();
    assert.strictEqual(g.stations[0].state, 'refused');
    assert.ok(/connection refused/.test(g.stations[0].reason), g.stations[0].reason);
    assert.strictEqual(dep.sockets.length, 0, 'and no channel was spent trying');
});

// ---------------------------------------------------------------- origins and timestamps

test('a station origin is a scheme and a host, nothing else', () => {
    for (const [o, scheme, host] of [['http://web-888.local:8073', 'http', 'web-888.local:8073'],
                                     ['https://relay.example.com', 'https', 'relay.example.com'],
                                     ['http://10.231.1.99', 'http', '10.231.1.99'],
                                     ['https://[2001:db8::1]:8443', 'https', '[2001:db8::1]:8443']]) {
        const r = ctx.tdoa_parse_origin(o);
        assert.strictEqual(r.error, undefined, `${o}: ${r.error}`);
        assert.strictEqual(r.scheme, scheme, o);
        assert.strictEqual(r.host, host, o);
    }
    for (const bad of ['', 'web-888.local:8073', 'ws://a:8073', 'http://a:8073/status', 'http://u:p@a/',
                      'http://a:8073?x=1', 'http://a:8073#f', 'HTTP://a', null, 7])
        assert.ok(ctx.tdoa_parse_origin(bad).error, `refused: ${bad}`);
});

test('the page scheme decides what a station may be', () => {
    const u = ctx.tdoa_ws_url('http://a:8073', '123', 'http:');
    assert.strictEqual(u.url, 'ws://a:8073/kiwi/123/SND', u.url);
    assert.strictEqual(ctx.tdoa_ws_url('https://a:8073', '123', 'https:').url, 'wss://a:8073/kiwi/123/SND');
    // mixed content: the browser would close the socket and say almost nothing
    assert.ok(/cannot open ws:\/\//.test(ctx.tdoa_ws_url('http://a:8073', '1', 'https:').error));
    // and the mirror case is not free either: an http page reaching a wss station
    // has not decided whose certificate to trust
    assert.ok(/certificate/.test(ctx.tdoa_ws_url('https://a:8073', '1', 'http:').error));
    assert.ok(/bad tstamp/.test(ctx.tdoa_ws_url('http://a:8073', '12abc', 'http:').error));
});

test('the session tstamp survives the trip through the URL', () => {
    const ts = ctx.tdoa_new_tstamp(() => 0.5, []);
    assert.ok(/^[0-9]+$/.test(ts), ts);
    const v = parseInt(ts, 10);
    // bit 62 is the space the server hands out, the one that skips ip matching
    assert.ok(v >= TS_BIT && v < 2 * TS_BIT, `bit 62 set: ${ts}`);
    // doubles are 1024 apart at 2^62, so a value with low bits set would come back
    // as a different integer and two stations could share one session
    assert.strictEqual(v % 1024, 0, ts);
    assert.strictEqual(String(v), ts, 'and the text round trips exactly');
    const seen = new Set();
    for (let i = 0, n = 0; i < 8; i++) seen.add(ctx.tdoa_new_tstamp(() => 0.25 + i * 0.09, []));
    assert.strictEqual(seen.size, 8, 'different draws, different sessions');
    const a = ctx.tdoa_new_tstamp(() => 0.25, []);
    assert.notStrictEqual(ctx.tdoa_new_tstamp(() => 0.25, [a]), a, 'the same draw is refused against the avoid list');
});

// ---------------------------------------------------------------- the IQ frame

test('a frame is decoded or refused, never guessed at', () => {
    const o = ctx.tdoa_iq_packet(iq_packet({ sec: 300123.25, seq: 9, last: 4 }), CFG);
    assert.ok(!o.error, o.error);
    assert.strictEqual(o.block.gpssec, 300123);
    assert.strictEqual(o.block.gpsnsec, 250000000);
    assert.strictEqual(o.block.last, 4);
    assert.strictEqual(o.seq, 9);
    assert.strictEqual(o.block.re.length, BS);
    assert.strictEqual(o.block.re[3], new Int16Array([Math.round(3000 * Math.sin(0.06))])[0]);
    assert.strictEqual(o.block.im[0], 3000);
    assert.strictEqual(o.adc_ovfl, false);

    assert.ok(/not a sound packet/.test(ctx.tdoa_iq_packet(iq_packet({ id: 'W/F' }), CFG).error));
    // a frame with the IQ flag clear is an audio packet, whatever its length claims
    assert.ok(/not an IQ packet/.test(ctx.tdoa_iq_packet(iq_packet({ bytes: CFG.iq_bytes, flags: CFG.flag_le }), CFG).error));
    const audio = iq_packet({ bytes: CFG.real_bytes, flags: CFG.flag_le });
    audio[0] = 0x53;
    assert.ok(/audio, not IQ/.test(ctx.tdoa_iq_packet(audio, CFG).error));
    assert.ok(/IQ frame is \d+\/2068 bytes/.test(
        ctx.tdoa_iq_packet(iq_packet({ bytes: CFG.iq_bytes - 4 }), CFG).error));
    // little-endian is something the client asks for; silently reading the other way
    // round would turn the passband into noise and change nothing else
    assert.ok(/big-endian/.test(ctx.tdoa_iq_packet(iq_packet({ flags: CFG.flag_iq }), CFG).error));
    assert.ok(/outside its second/.test(ctx.tdoa_iq_packet(iq_packet({ ns: 1000000000 }), CFG).error));
    assert.ok(/too short/.test(ctx.tdoa_iq_packet(new ctx.Uint8Array(4), CFG).error));
    assert.ok(/not binary data/.test(ctx.tdoa_iq_packet('MSG hello', CFG).error));
});

// ---------------------------------------------------------------- one station

test('a station that cannot stamp never opens a socket', async () => {
    const dep = make_dep();
    dep.status['http://a:8073'] = status_body({ tdoa_ch: '-1', sample_clock: 'no sample anchor in this bitstream or driver' });
    const g = group_with(dep, [{ origin: 'http://a:8073' }]);
    await g.stations[0].read_status();
    assert.strictEqual(g.stations[0].state, 'refused');
    assert.ok(/no sample anchor/.test(g.stations[0].reason), g.stations[0].reason);
    assert.strictEqual(dep.sockets.length, 0);
});

// The receiver decides whether a connection is a TDoA sampler -- and therefore
// whether the tdoa_nchans limit binds it and whether it counts in the owner's
// TDoA user number -- from the name in "SET ident_user=" (iq_stamp_tdoa_ident()
// in rx/iq_stamp.h, applied in support/stats.cpp and rx/rx_util.cpp). If this
// panel's name stopped matching that rule its streams would be ordinary
// listeners to the receiver that was carrying them.
test('the name the panel connects as is one the receiver treats as a TDoA sampler', () => {
    assert.ok(typeof CFG.ident == 'string' && CFG.ident.length > 0);
    assert.strictEqual(CFG.ident.slice(0, 4), 'TDoA', CFG.ident);
});

test('the setup commands the server waits for are all sent', async () => {
    const dep = make_dep();
    dep.status['http://a:8073'] = status_body({});
    const g = group_with(dep, [{ origin: 'http://a:8073', freq_khz: 7750 }]);
    const st = g.stations[0];
    await st.read_status();
    assert.strictEqual(st.state, 'status');
    const ws = await open_socket(st, dep);
    assert.strictEqual(st.state, 'ready');
    const sent = ws.sent.join('\n');
    // CMD_ALL (rx/rx_sound_cmd.h) and the two commands that decide the sample layout
    // and what the receiver's user list shows
    for (const need of ['SERVER DE CLIENT TDoA-panel SND', 'SET ident_user=TDoA-panel',
                       'SET mod=IQ low_cut=0 high_cut=3000 freq=7750 param=0', 'SET agc=',
                       'SET AR OK in=12000 out=12000', 'SET little-endian'])
        assert.ok(sent.indexOf(need) >= 0, `sent ${need}: ${sent}`);
    // the server's own rate replaces the sizing guess used before the socket opened
    assert.strictEqual(st.nominal_rate, 12000);
    assert.strictEqual(ws.sent.filter(s => s.indexOf('SET AR OK') === 0).length, 2, ws.sent.join('\n'));
    assert.strictEqual(ws.binaryType, 'arraybuffer');
});

test('a station with no frequency is refused rather than tuned to nothing', async () => {
    const dep = make_dep();
    dep.status['http://a:8073'] = status_body({});
    const g = ctx.tdoa_group(dep, {});
    const st = g.add('http://a:8073', {});
    await st.read_status();
    await assert.rejects(() => st.connect(), () => true);
    assert.strictEqual(st.state, 'refused');
    assert.ok(/no frequency/.test(st.reason), st.reason);
});

test('the receiver refusing the connection is the receiver\'s reason', async () => {
    for (const [msg, want] of [
        ['MSG too_busy=12', 'no channel free'],
        ['MSG exclusive_use', 'exclusive use'],
        ['MSG reason_disabled=under%20maintenance down=0', 'under%20maintenance'],
        ['MSG password_timeout', 'authenticate'],
        ['MSG kick_client', 'closed the connection'],
        ['MSG redirect=http://other.example.com:8073/', 'elsewhere']]) {
        const dep = make_dep();
        dep.status['http://a:8073'] = status_body({});
        const g = group_with(dep, [{ origin: 'http://a:8073' }]);
        const st = g.stations[0];
        await st.read_status();
        const p = st.connect();
        await Promise.resolve();
        const ws = dep.sockets[0];
        ws.onmessage({ data: msg });
        await p;
        assert.strictEqual(st.state, 'refused', msg);
        assert.ok(st.reason.indexOf(want) >= 0, `${msg} -> ${st.reason}`);

        // a socket that fails instead of answering is a refusal too, with the
        // connect promise settling rather than the panel waiting
        const dep2 = make_dep();
        dep2.status['http://a:8073'] = status_body({});
        const g2 = group_with(dep2, [{ origin: 'http://a:8073' }]);
        const st2 = g2.stations[0];
        await st2.read_status();
        const p2 = st2.connect();
        await Promise.resolve();
        dep2.sockets[0].onerror();
        // the connect promise settles when the socket opens, so an error after that
        // is a state change rather than a rejection: there is no open to wait for
        await p2;
        assert.strictEqual(st2.state, 'refused');
        assert.ok(/socket error/.test(st2.reason), st2.reason);
        assert.strictEqual(st2.info().packets, 0, 'and it is not counted as a sampling station');
    }

    // a socket the browser will not even make is a rejection: there is nothing open
    const dep3 = make_dep();
    dep3.status['http://a:8073'] = status_body({});
    dep3.open_ws = () => { throw new Error('dns failure'); };
    const g3 = group_with(dep3, [{ origin: 'http://a:8073' }]);
    const st3 = g3.stations[0];
    await st3.read_status();
    await assert.rejects(() => st3.connect(), () => true);
    assert.strictEqual(st3.state, 'refused');
    assert.ok(/dns failure/.test(st3.reason), st3.reason);
});

test('a stream that is not IQ stops the station', async () => {
    const dep = make_dep();
    dep.status['http://a:8073'] = status_body({});
    const g = group_with(dep, [{ origin: 'http://a:8073' }]);
    const st = g.stations[0];
    await st.read_status();
    const ws = await open_socket(st, dep);
    const audio = iq_packet({ bytes: CFG.real_bytes, flags: CFG.flag_le });
    ws.onmessage({ data: audio });
    assert.strictEqual(st.state, 'refused');
    assert.ok(/audio, not IQ/.test(st.reason), st.reason);
    // everything after the refusal is not samples any more
    feed(ws, 5);
    assert.strictEqual(st.blocks.length, 0);
    assert.strictEqual(st.info().ignored, 5);
    assert.strictEqual(st.info().bad, 1);
});

test('sequence gaps are counted as samples the receiver sent and we did not get', async () => {
    const dep = make_dep();
    dep.status['http://a:8073'] = status_body({});
    const g = group_with(dep, [{ origin: 'http://a:8073' }]);
    const st = g.stations[0];
    await st.read_status();
    const ws = await open_socket(st, dep);
    feed(ws, 6, { gap_at: 2, gap: 3 });
    const info = st.info();
    assert.strictEqual(info.packets, 6);
    assert.strictEqual(info.seq_gaps, 1, JSON.stringify(info));
    assert.strictEqual(info.seq_lost, 3, JSON.stringify(info));

    // a composer restart resets the counter; a gap on the other side of it is not a loss
    const dep2 = make_dep();
    dep2.status['http://b:8073'] = status_body({});
    const g2 = group_with(dep2, [{ origin: 'http://b:8073' }]);
    const st2 = g2.stations[0];
    await st2.read_status();
    const ws2 = await open_socket(st2, dep2);
    feed(ws2, 6, { restart_at: 3 });
    assert.strictEqual(st2.info().restarts, 1);
    assert.strictEqual(st2.info().seq_gaps, 0, JSON.stringify(st2.info()));
    assert.ok(st2.blocks[3].discont, 'and the block itself is marked');
});

test('a retune in the middle of a session breaks the axis there', async () => {
    const dep = make_dep();
    dep.status['http://a:8073'] = status_body({});
    const g = group_with(dep, [{ origin: 'http://a:8073' }]);
    const st = g.stations[0];
    await st.read_status();
    const ws = await open_socket(st, dep);
    feed(ws, 12, { new_freq_at: 6 });
    assert.strictEqual(st.info().retunes, 1);
    const axis = st.stream();
    assert.strictEqual(axis.dropped.discont, 1, JSON.stringify(axis.dropped));
    let gaps = 0;
    for (let i = 0; i < axis.t.length; i++) if (axis.t[i] !== axis.t[i]) gaps++;
    assert.strictEqual(gaps, BS, 'the samples of that block have no time');
    assert.strictEqual(st.info().nominal_rate, 12000);
    assert.ok(Math.abs(axis.fs - 12000) < 1, `rate still measured from the stamps: ${axis.fs}`);
});

test('the ring is bounded, and says so', async () => {
    const dep = make_dep();
    dep.status['http://a:8073'] = status_body({});
    const g = group_with(dep, [{ origin: 'http://a:8073' }], { ring_s: 1 });
    const st = g.stations[0];
    await st.read_status();
    const ws = await open_socket(st, dep);
    feed(ws, 400);
    const info = st.info();
    const cap = ctx.tdoa_ring_blocks(g.cfg, 12000);
    assert.strictEqual(cap, Math.ceil(1 * 12000 / BS) + 8, `sized from the receiver's own rate: ${cap}`);
    assert.strictEqual(info.blocks, cap, JSON.stringify(info));
    assert.strictEqual(info.evicted, 400 - cap, JSON.stringify(info));
    // the samples that survive are the newest ones
    assert.strictEqual(st.blocks[cap - 1].gpssec, Math.floor(300000 + 399 * BS / 12000));
});

test('a mid-session change of mind stops the station', async () => {
    const dep = make_dep();
    dep.status['http://a:8073'] = () => (dep.fetches['http://a:8073'] > 1 ?
        status_body({ tdoa_ch: '-1', sample_clock: 'no anchor' }) : status_body({}));
    const g = group_with(dep, [{ origin: 'http://a:8073' }]);
    const st = g.stations[0];
    await st.read_status();
    const ws = await open_socket(st, dep);
    feed(ws, 20);
    assert.strictEqual(st.state, 'streaming');
    await st.poll_status();
    assert.strictEqual(st.state, 'stale');
    assert.ok(/no anchor/.test(st.reason), st.reason);
    assert.ok(ws.closed, 'and the channel is given back');
    feed(ws, 5);
    assert.strictEqual(st.blocks.length, 20, 'nothing arrives after the offer went away');
    // a station that stopped being vouched for does not contribute a fix
    const res = g.result();
    assert.strictEqual(res.axes.length, 0, JSON.stringify(res.stations));
    assert.ok(/fewer than three receivers/.test(res.accept), res.accept);
    assert.strictEqual(res.stations[0].blocks, 20, 'but its blocks are still reported');
});

test('a socket the receiver closes, and a stream that goes quiet', async () => {
    const dep = make_dep();
    dep.status['http://a:8073'] = status_body({});
    const g = group_with(dep, [{ origin: 'http://a:8073' }]);
    const st = g.stations[0];
    await st.read_status();
    const ws = await open_socket(st, dep);
    feed(ws, 10);
    ws.onclose();
    assert.strictEqual(st.state, 'stale');
    assert.ok(/receiver closed/.test(st.reason), st.reason);

    // a close we asked for is not the receiver dropping us
    const dep2 = make_dep();
    dep2.status['http://b:8073'] = status_body({});
    const g2 = group_with(dep2, [{ origin: 'http://b:8073' }]);
    const st2 = g2.stations[0];
    await st2.read_status();
    const ws2 = await open_socket(st2, dep2);
    feed(ws2, 10);
    st2.close();
    assert.strictEqual(st2.state, 'streaming', st2.reason || 'still streaming');
    assert.strictEqual(st2.info().reason, null);

    // and a stream that stops arriving while the receiver still says it is fine
    const dep3 = make_dep({ stall_s_test: true });
    dep3.status['http://c:8073'] = status_body({});
    const g3 = group_with(dep3, [{ origin: 'http://c:8073' }], { stall_s: 1 });
    const st3 = g3.stations[0];
    await st3.read_status();
    const ws3 = await open_socket(st3, dep3);
    feed(ws3, 4);
    assert.strictEqual(st3.stalled(), false);
    dep3.t += 2000;
    assert.strictEqual(st3.stalled(), true);
});

test('the rate the receiver states is the rate that gets checked', async () => {
    const dep = make_dep();
    dep.status['http://a:8073'] = status_body({});
    const g = group_with(dep, [{ origin: 'http://a:8073' }]);
    const st = g.stations[0];
    await st.read_status();
    const ws = await open_socket(st, dep);
    feed(ws, 8);
    // a session that changes rate mid-flight is not one session
    ws.onmessage({ data: text_frame('MSG audio_rate=48000') });
    assert.strictEqual(st.state, 'stale', st.reason);
    assert.ok(/changed mid-session: 12000 then 48000/.test(st.reason), st.reason);
});

// ---------------------------------------------------------------- the group

test('two stations at one receiver is refused, and so is a fifth station', async () => {
    const dep = make_dep();
    dep.status['http://a:8073'] = status_body({});
    const g = group_with(dep, [{ origin: 'http://a:8073' }, { origin: 'http://a:8073' }]);
    assert.strictEqual(g.stations[1].state, 'refused');
    assert.ok(/already in the group/.test(g.stations[1].reason), g.stations[1].reason);
    await g.stations[0].read_status();
    assert.strictEqual(dep.sockets.length, 0);

    const dep2 = make_dep();
    const many = [];
    for (let i = 0; i <= CFG.max_stations; i++) {
        dep2.status[`http://h${i}:8073`] = status_body({});
        many.push({ origin: `http://h${i}:8073` });
    }
    const g2 = group_with(dep2, many);
    assert.strictEqual(g2.stations[CFG.max_stations].state, 'refused');
    assert.ok(/at most \d+ receivers/.test(g2.stations[CFG.max_stations].reason), g2.stations[CFG.max_stations].reason);
    assert.strictEqual(g2.stations.length, CFG.max_stations + 1, 'and it is reported, not dropped');
});

test('three stamped receivers give a group that can be located', async () => {
    const dep = make_dep();
    const origins = ['http://a:8073', 'http://b:8073', 'http://c:8073'];
    for (const o of origins) dep.status[o] = status_body({});
    dep.n = () => 300;
    const g = group_with(dep, origins.map(o => ok_station(o, 7750)));
    const res = await ctx.tdoa_collect_run(g, { collect_s: 3, status_poll_s: 1 });
    assert.strictEqual(res.stations.length, 3, JSON.stringify(res.stations));
    for (const st of res.stations) assert.strictEqual(st.state, 'streaming', `${st.origin}: ${st.reason}`);
    assert.ok(res.ok, res.accept);
    assert.strictEqual(res.accept, null);
    assert.strictEqual(res.axes.length, 3);
    for (const a of res.axes) assert.ok(Math.abs(a.fs - 12000) < 1, `${a.name} ${a.fs}`);
    assert.ok(res.span.overlap_s.every(x => x > 10), JSON.stringify(res.span.overlap_s));
    // the sockets were kept alive, the offer was re-read while collecting, and every
    // channel was given back at the end
    for (const ws of dep.sockets)
        assert.ok(ws.sent.filter(s => s === 'SET keepalive').length >= 3, ws.sent.join('\n'));
    for (const o of origins) assert.ok(dep.fetches[o] >= 4, `${o} re-read ${dep.fetches[o]} times`);
    assert.ok(dep.sockets.every(ws => ws.closed), 'every socket closed');
});

test('a socket that opens but never produces a frame is not a station', async () => {
    const dep = make_dep();
    const origins = ['http://a:8073', 'http://b:8073', 'http://c:8073'];
    for (const o of origins) dep.status[o] = status_body({});
    dep.n = (url) => (/c:8073/.test(url) ? 0 : 300);
    const g = group_with(dep, origins.map(o => ok_station(o)));
    const res = await ctx.tdoa_collect_run(g, { collect_s: 1, status_poll_s: 1 });
    const dead = res.stations.find(st => st.origin === origins[2]);
    assert.strictEqual(dead.state, 'refused');
    assert.ok(/no samples arrived/.test(dead.reason), dead.reason);
    assert.ok(dep.sockets.find(ws => /c:8073/.test(ws.url)).closed, 'and the channel is given back');
    assert.ok(/fewer than three receivers/.test(res.accept), res.accept);
});

test('a station that is arriving but silent is out of the group', async () => {
    const dep = make_dep();
    const origins = ['http://a:8073', 'http://b:8073', 'http://c:8073'];
    for (const o of origins) dep.status[o] = status_body({});
    dep.n = () => 300;
    dep.zero = (url) => /c:8073/.test(url);
    const g = group_with(dep, origins.map(o => ok_station(o)));
    const res = await ctx.tdoa_collect_run(g, { collect_s: 1, status_poll_s: 1 });
    const quiet = res.stations.find(st => st.origin === origins[2]);
    assert.strictEqual(quiet.state, 'streaming', 'the socket itself is fine');
    assert.ok(quiet.axis && /silent/.test(quiet.axis), JSON.stringify(quiet));
    assert.strictEqual(res.axes.length, 2);
    assert.ok(/fewer than three receivers/.test(res.accept), res.accept);
});

test('a station that started late has too little in common with the rest', async () => {
    const dep = make_dep();
    const origins = ['http://a:8073', 'http://b:8073', 'http://c:8073'];
    for (const o of origins) dep.status[o] = status_body({});
    // the third receiver opened 2 s into the others' session, so it has ~2 s of the
    // common span rather than the 10 s the fit needs
    dep.n = (url) => (/c:8073/.test(url) ? 250 : 300);
    dep.t0 = (url) => (/c:8073/.test(url) ? 300010.7 : 300000);
    const g = group_with(dep, origins.map(o => ok_station(o)));
    const res = await ctx.tdoa_collect_run(g, { collect_s: 1, status_poll_s: 1 });
    assert.ok(/less than \d+ s in common/.test(res.accept), res.accept);
    assert.ok(res.accept.indexOf(origins[2]) >= 0, `the reason names the late station: ${res.accept}`);
});

test('a station in another rate mode is refused, not resampled', async () => {
    const dep = make_dep();
    const origins = ['http://a:8073', 'http://b:8073', 'http://c:8073'];
    for (const o of origins) dep.status[o] = status_body({});
    dep.n = () => 300;
    dep.rate = (url) => (/c:8073/.test(url) ? 48000 : 12000);
    const g = group_with(dep, origins.map(o => ok_station(o)));
    // the overlap is short here by construction; what is being checked is that the
    // rates, not the overlap, are what puts this station out
    const res = await ctx.tdoa_collect_run(g, { collect_s: 1, status_poll_s: 1, min_overlap_s: 1 });
    const odd = res.stations.find(st => st.origin === origins[2]);
    assert.strictEqual(odd.nominal_rate, 48000, JSON.stringify(odd));
    assert.ok(/sample rates differ/.test(res.accept), res.accept);
    assert.ok(res.accept.indexOf(origins[2]) >= 0, res.accept);
});

test('a station whose rate was never stated cannot be in a group', async () => {
    const dep = make_dep();
    const origins = ['http://a:8073', 'http://b:8073', 'http://c:8073'];
    for (const o of origins) dep.status[o] = status_body({});
    dep.n = () => 300;
    dep.no_rate = (url) => /c:8073/.test(url);
    const g = group_with(dep, origins.map(o => ok_station(o)));
    const res = await ctx.tdoa_collect_run(g, { collect_s: 1, status_poll_s: 1 });
    const odd = res.stations.find(st => st.origin === origins[2]);
    assert.ok(/never stated its sample rate/.test(odd.axis), JSON.stringify(odd));
    assert.strictEqual(res.axes.length, 2);
    assert.ok(/fewer than three receivers/.test(res.accept), res.accept);
});

test('a group of two is refused before anything is computed', async () => {
    const dep = make_dep();
    for (const o of ['http://a:8073', 'http://b:8073']) dep.status[o] = status_body({});
    dep.n = () => 300;
    const g = group_with(dep, [ok_station('http://a:8073'), ok_station('http://b:8073')]);
    const res = await ctx.tdoa_collect_run(g, { collect_s: 1, status_poll_s: 1 });
    assert.strictEqual(res.ok, false);
    assert.ok(/fewer than three receivers/.test(res.accept), res.accept);
});

// ---------------------------------------------------------------- authenticating
//
// The receiver accepts no command other than auth, options and keepalive until the
// connection is authenticated, and then drops the rest (rx/rx_cmd.cpp). A client
// that skips the exchange leaves a socket that looks healthy, never times out from
// the client's side and never delivers one sample: the failure is invisible unless
// the client asks for badp= and reports what came back.

test('the panel authenticates before it asks the receiver for anything else', async () => {
    const dep = make_dep();
    dep.status['http://a:8073'] = status_body({});
    const g = group_with(dep, [{ origin: 'http://a:8073', freq_khz: 7750 }]);
    const st = g.stations[0];
    await st.read_status();
    const ws = await open_socket(st, dep);

    assert.strictEqual(ws.sent[0], 'SET auth t=kiwi p=#', ws.sent.join('\n'));
    const auth_at = ws.sent.indexOf(ws.sent[0]);
    for (const need of ['SET ident_user=', 'SET mod=', 'SET agc=', 'SET AR OK', 'SET little-endian',
                        'SERVER DE CLIENT']) {
        const at = ws.sent.findIndex(s => s.indexOf(need) === 0);
        assert.ok(at > auth_at, `${need} at ${at}, auth at ${auth_at}: ${ws.sent.join('\n')}`);
    }
    assert.strictEqual(st.authed, true);
    assert.strictEqual(st.badp, 0);
});

test('the receiver sends its text as binary frames, and the panel still reads it', async () => {
    // support/misc.cpp: web_websocket_write(..., WEBSOCKET_OPCODE_BINARY, ...) for
    // every frame, "MSG badp=0" included. A page sees an ArrayBuffer for it, so an
    // id check is the only way to tell it from a sample block. Get this wrong and
    // the auth answer is thrown away, the setup is never sent and the receiver looks
    // silent -- which is what the case below with text_frames=false does not catch,
    // because a Node caller hands over a string.
    const dep = make_dep();
    dep.n = () => 24;
    dep.status['http://a:8073'] = status_body({});
    const g = group_with(dep, [{ origin: 'http://a:8073', freq_khz: 7750 }]);
    const res = await ctx.tdoa_collect_run(g, { collect_s: 1, status_poll_s: 1 });
    const info = res.stations[0];
    assert.strictEqual(info.authed, true, JSON.stringify(info));
    assert.strictEqual(info.bad, 0, JSON.stringify(info));
    assert.strictEqual(info.nominal_rate, 12000, 'the audio_rate line was read');
    assert.ok(info.packets > 0, JSON.stringify(info));
});

test('a text line delivered as a string is read the same way', async () => {
    const dep = make_dep({ text_frames: false });
    dep.n = () => 24;
    dep.status['http://a:8073'] = status_body({});
    const g = group_with(dep, [{ origin: 'http://a:8073', freq_khz: 7750 }]);
    const res = await ctx.tdoa_collect_run(g, { collect_s: 1, status_poll_s: 1 });
    const info = res.stations[0];
    assert.strictEqual(info.authed, true, JSON.stringify(info));
    assert.strictEqual(info.bad, 0, JSON.stringify(info));
    assert.ok(info.packets > 0, JSON.stringify(info));
});

test('the server console log for this connection is neither a sample nor a message', async () => {
    // web/kiwi/kiwi_util.js:on_ws_recv returns for "CLI" before it looks at the
    // message table; counting those lines as broken samples would refuse a working
    // connection in the middle of a session
    const dep = make_dep();
    dep.n = () => 24;
    dep.status['http://a:8073'] = status_body({});
    const g = group_with(dep, [{ origin: 'http://a:8073', freq_khz: 7750 }]);
    const st = g.stations[0];
    await st.read_status();
    const ws = await open_socket(st, dep);
    for (const line of ['CLI rx0: received SET mod=IQ', 'CLI'])
        ws.onmessage({ data: text_frame(line) });
    const info = st.info();
    assert.strictEqual(info.bad, 0, JSON.stringify(info));
    assert.strictEqual(info.ignored, 0, JSON.stringify(info));
    assert.strictEqual(info.state, 'streaming', JSON.stringify(info));
});

test('a frame that is neither sound, message nor console log says what it was', async () => {
    const dep = make_dep();
    dep.status['http://a:8073'] = status_body({});
    const g = group_with(dep, [{ origin: 'http://a:8073', freq_khz: 7750 }]);
    const st = g.stations[0];
    await st.read_status();
    const ws = await open_socket(st, dep);
    ws.onmessage({ data: text_frame('XYZ not a frame this server sends') });
    const info = st.info();
    assert.strictEqual(info.state, 'refused', JSON.stringify(info));
    assert.match(info.reason, /not a sound packet <XYZ>/);
});

test("the panel's copy of the badp codes matches the receiver's", () => {
    // reading the header rather than the numbers: a code that drifts turns a
    // refusal into an acceptance, or reports a password problem as a mystery
    const header = fs.readFileSync(path.join(__dirname, '../rx/rx_cmd.h'), 'utf8');
    const found = {};
    for (const m of header.matchAll(/^#define\s+(BADP_[A-Z_]+)\s+(\d+)$/gm))
        found[parseInt(m[2], 10)] = m[1];
    const header_codes = Object.keys(found).map(Number).sort((x, y) => x - y);
    const panel_codes = Object.keys(ctx.tdoa_badp).map(Number).sort((x, y) => x - y);
    assert.ok(header_codes.length >= 8, `BADP_ defines found in rx/rx_cmd.h: ${header_codes}`);
    assert.deepStrictEqual(panel_codes, header_codes,
        `panel ${panel_codes} vs rx/rx_cmd.h ${header_codes}`);
    assert.strictEqual(ctx.tdoa_badp[0], 'ok');
    for (const c of header_codes.slice(1))
        assert.ok(typeof ctx.tdoa_badp[c] == 'string' && ctx.tdoa_badp[c].length > 0, `code ${c}`);
});

test('a password the operator gave is sent percent-encoded and never reported back', async () => {
    const dep = make_dep();
    dep.status['http://a:8073'] = status_body({});
    const g = ctx.tdoa_group(dep, { pwd: 'p&ss w#rd' });
    g.add('http://a:8073', { freq_khz: 7750 });
    const st = g.stations[0];
    await st.read_status();
    const ws = await open_socket(st, dep);

    // 'p=#' means "no password" to the receiver, so an encoded '#' is the only way
    // to offer one that contains it
    assert.strictEqual(ws.sent[0], 'SET auth t=kiwi p=p%26ss%20w%23rd', ws.sent.join('\n'));
    const info = st.info();
    assert.strictEqual(JSON.stringify(info).indexOf('p&ss'), -1, JSON.stringify(info));
    assert.strictEqual(info.authed, true);
});

test('a station the receiver declines says why in the receiver\'s own terms', async () => {
    const codes = [
        [1, /try again/], [2, /deciding whether this connection is local/],
        [3, /does not accept this connection from its address/],
        [4, /no admin password set/], [5, /more than one connection/],
        [6, /updating its database/], [7, /admin connection is already open/]
    ];
    for (const [code, expected] of codes) {
        const dep = make_dep();
        dep.auth = () => code;
        dep.status['http://a:8073'] = status_body({});
        const g = group_with(dep, [{ origin: 'http://a:8073', freq_khz: 7750 }]);
        const res = await ctx.tdoa_collect_run(g, { collect_s: 1, status_poll_s: 1 });
        const info = res.stations[0];
        assert.strictEqual(info.state, 'refused', `badp=${code}: ${JSON.stringify(info)}`);
        assert.strictEqual(info.badp, code, `badp=${code}: ${info.reason}`);
        assert.ok(expected.test(info.reason), `badp=${code}: ${info.reason}`);
        assert.strictEqual(info.packets, 0, `badp=${code} still collected`);
        assert.strictEqual(res.axes.length, 0, `badp=${code} joined the group`);
    }
});

test('a badp code this panel does not know is reported as the number', async () => {
    const dep = make_dep();
    dep.auth = () => 42;
    dep.status['http://a:8073'] = status_body({});
    const g = group_with(dep, [{ origin: 'http://a:8073', freq_khz: 7750 }]);
    const res = await ctx.tdoa_collect_run(g, { collect_s: 1, status_poll_s: 1 });
    assert.strictEqual(res.stations[0].state, 'refused');
    assert.ok(/badp=42/.test(res.stations[0].reason), res.stations[0].reason);
});

test('a receiver that never answers SET auth is reported as that, not as silence', async () => {
    const dep = make_dep();
    dep.auth = () => 'none';
    dep.n = () => 24;
    dep.status['http://a:8073'] = status_body({});
    const g = group_with(dep, [{ origin: 'http://a:8073', freq_khz: 7750 }]);
    const res = await ctx.tdoa_collect_run(g, { collect_s: 1, status_poll_s: 1, stall_s: 1 });
    const info = res.stations[0];
    assert.strictEqual(info.state, 'refused', JSON.stringify(info));
    assert.ok(/never answered "SET auth"/.test(info.reason), info.reason);
    assert.strictEqual(info.packets, 0, JSON.stringify(info));
    // the panel kept the connection alive while it waited, which is the only thing
    // that keeps the receiver from dropping it as a hung connection
    assert.ok(dep.sockets[0].sent.filter(s => s === 'SET keepalive').length >= 1,
        dep.sockets[0].sent.join('\n'));
});

test('a station whose receiver answers late is kept, not judged at the moment the socket opened', async () => {
    // A real receiver takes a round trip to answer the auth and start the data
    // pump. Refusing a station for having no samples right after connect reads a
    // working receiver as a silent one, and is what this pins.
    const dep = make_dep();
    dep.n = () => 24;
    dep.auth = (url, ws) => (ws.sent.filter(s => s === 'SET keepalive').length >= 1) ? 0 : 'none';
    dep.status['http://a:8073'] = status_body({});
    const g = group_with(dep, [{ origin: 'http://a:8073', freq_khz: 7750 }]);
    const res = await ctx.tdoa_collect_run(g, { collect_s: 2, status_poll_s: 1, stall_s: 8 });
    const info = res.stations[0];
    assert.strictEqual(info.state, 'streaming', JSON.stringify(info));
    assert.ok(info.packets > 0, JSON.stringify(info));
});

test('a station that streamed and then went quiet is stale, not refused', async () => {
    const dep = make_dep();
    dep.n = () => 4;
    dep.status['http://a:8073'] = status_body({});
    const g = group_with(dep, [{ origin: 'http://a:8073', freq_khz: 7750 }]);
    const res = await ctx.tdoa_collect_run(g, { collect_s: 3, status_poll_s: 1, stall_s: 1 });
    const info = res.stations[0];
    assert.strictEqual(info.state, 'stale', JSON.stringify(info));
    assert.ok(/no samples for 1 s/.test(info.reason), info.reason);
    assert.ok(info.packets > 0, JSON.stringify(info));
});

// ---------------------------------------------------------------- runner

(async () => {
    const failures = [];
    for (const [name, fn] of cases) {
        try {
            await fn();
            console.log(`ok   ${name}`);
        } catch (ex) {
            failures.push(name);
            console.log(`FAIL ${name}\n     ${ex && ex.message}`);
        }
    }
    if (failures.length) {
        console.log(`\n${failures.length}/${cases.length} TDoA collection cases failed`);
        process.exit(1);
    }
    console.log(`\nall ${cases.length} TDoA collection cases passed`);
})();
