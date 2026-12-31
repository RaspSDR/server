// The panel half of TDoA: the station list an operator types, and what the panel is
// allowed to conclude from it.
//
// The end-to-end cases here build three receivers in memory: each gets /status, a
// sound socket and IQ frames whose samples are a bandlimited wavefront delayed by
// the geometric path from a known transmitter. The check is on the position that
// comes back, and -- more to the point -- on every case where the panel must refuse
// and say why. A TDoA failure is a number that looks like a measurement, so the
// rejections are the part worth pinning.

const assert = require('assert');
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const DIR = path.join(__dirname, '../web/extensions/TDoA');
const ctx = vm.createContext({ Math, Float64Array, Int16Array, Uint8Array, ArrayBuffer, DataView,
                               Promise, JSON, Error, console, isFinite, parseInt, parseFloat, String, Number });
for (const f of ['tdoa_dsp.js', 'tdoa_stamps.js', 'tdoa_collect.js', 'tdoa_panel.js'])
    vm.runInContext(fs.readFileSync(path.join(DIR, f), 'utf8'), ctx, { filename: f });

const CFG = ctx.tdoa_collect;
const PCFG = ctx.tdoa_panel;
const BS = CFG.block_samples;
const WEEK = ctx.tdoa_stamps.week_sec;
const C_LIGHT = ctx.tdoa_dsp.C_M_PER_S;

const cases = [];
function test(name, fn) { cases.push([name, fn]); }

// ---- what a receiver says, and what its samples look like ----

function status_body(fields) {
    const f = Object.assign({
        sw_version: 'Web888_v2026.1227', users: '1', users_max: '25',
        tdoa_ch: '12', sample_clock: 'locked', sample_clock_gps: 'locked'
    }, fields);
    for (const k of Object.keys(f)) if (f[k] === undefined) delete f[k];
    return Object.keys(f).map(k => `${k}=${f[k]}`).join('\n') + '\n';
}

// A bandlimited emission: a fixed set of tones with fixed phases, so every station
// hears the same waveform and only the path delay differs. Complex baseband, well
// inside the sample rate.
//
// The tone spacings are deliberately not commensurate. Eight tones 380 Hz apart make
// a waveform that repeats every 1/380 s = 2.63 ms, so its correlation peak is not
// unique: measured with that comb, two of the three pairs locked onto a peak one
// period away and the panel reported the transmitter 789 km off. Non-commensurate
// spacings are what a real emission has, and they make a wrong peak a wrong answer
// rather than a repeatable alias.
const TONES = [-5366, -4936, -4367, -3863, -3726, -3469, -3199, -1961, -1652, -1221, -1037, -200,
               819, 986, 1690, 1897, 1964, 2337, 2593, 2717, 3925, 4285, 4552, 5275];
function emission(u) {
    let re = 0, im = 0;
    for (let k = 0; k < TONES.length; k++) {
        const f = TONES[k];
        const w = 2 * Math.PI * f * u + 0.61 * k;
        re += Math.cos(w); im += Math.sin(w);
    }
    return [re / TONES.length, im / TONES.length];
}

// One snd_pkt_iq_t frame whose samples are the emission at (t - delay), stamped with
// `sec` split the way the wire splits it (whole GPS-week seconds in gpssec).
// support/misc.cpp sends every frame, the "MSG ..." lines included, with
// WEBSOCKET_OPCODE_BINARY: a browser sees an ArrayBuffer for the auth answer and
// the audio_rate line just as it does for the samples.
function text_frame(s) {
    const ab = new ctx.ArrayBuffer(s.length);
    const u8 = new ctx.Uint8Array(ab);
    for (let i = 0; i < s.length; i++) u8[i] = s.charCodeAt(i);
    return ab;
}

function iq_wave(o) {
    const ab = new ctx.ArrayBuffer(CFG.iq_bytes);
    const dv = new ctx.DataView(ab);
    dv.setUint8(0, 0x53); dv.setUint8(1, 0x4e); dv.setUint8(2, 0x44);
    dv.setUint8(3, CFG.flag_iq | CFG.flag_le);
    dv.setUint32(4, o.seq, true);
    dv.setUint8(10, o.last === undefined ? 3 : o.last);
    // the header second names the end of the block (tdoa_time_axis subtracts the
    // block length to get its first sample), so the stamp is one block period past
    // the first sample the frame carries
    const sec = o.t0 + (o.first + BS) / o.rate;
    const wire = ((sec % WEEK) + WEEK) % WEEK;
    dv.setUint32(12, Math.floor(wire), true);
    dv.setUint32(16, Math.round((wire - Math.floor(wire)) * 1e9), true);
    for (let i = 0; i < BS; i++) {
        const [re, im] = emission(o.t0 + (o.first + i) / o.rate - o.delay);
        dv.setInt16(20 + i * 4, Math.round(4000 * re), true);
        dv.setInt16(20 + i * 4 + 2, Math.round(4000 * im), true);
    }
    return ab;
}

function haversine_m(a, b) {
    const rad = Math.PI / 180;
    const dlat = (b.lat - a.lat) * rad, dlon = (b.lon - a.lon) * rad;
    const s = Math.sin(dlat / 2), sc = Math.sin(dlon / 2);
    const h = s * s + Math.cos(a.lat * rad) * Math.cos(b.lat * rad) * sc * sc;
    return 2 * 6371e3 * Math.atan2(Math.sqrt(h), Math.sqrt(Math.max(0, 1 - h)));
}

// A receiver station: its origin, where the operator says it is, and the path delay
// from the transmitter to it.
function station(origin, lat, lon, tx, freq) {
    const d = haversine_m({ lat, lon }, tx);
    return { origin, lat, lon, freq_khz: freq || 7750, distance_m: d, delay: d / C_LIGHT };
}

// The page clock, at the instant the session is happening. The stamps are seconds in
// the current GPS week and the panel converts Date.now() to that scale, so the tests
// build a clock the same way round.
function gps_ms(week_sec) {
    return (PCFG.gps_epoch_unix_s + week_sec - PCFG.leap_s) * 1000;
}

// ---- the fake receivers ----

// A socket that delivers `n` blocks of the station's wavefront once the page has
// authenticated. `t0` is the axis time of the session's first sample, in the
// panel's aligned scale.
//
// The order is the receiver's: "SET auth" first, answered "MSG badp=0", and only
// then the setup commands and the data pump (rx/rx_cmd.cpp drops everything
// before badp=0). spec.badp overrides the answer for the cases that need a
// refusal.
function fake_wave(dep, url, spec) {
    const ws = {
        url, sent: [], open: false, closed: false, binaryType: '',
        send(s) {
            ws.sent.push(s);
            if (s.indexOf('SET auth ') !== 0 || ws.auth_answered) return;
            ws.auth_answered = true;
            const code = (spec.badp === undefined) ? 0 : spec.badp;
            Promise.resolve().then(() => {
                if (ws.closed || !ws.onmessage) return;
                ws.onmessage({ data: text_frame(`MSG badp=${code}`) });
                if (code === 0) ship();
            });
        },
        close() { ws.closed = true; if (ws.onclose) ws.onclose(); }
    };
    dep.sockets.push(ws);

    function ship() {
        if (spec.rate !== false)
            ws.onmessage({ data: text_frame(`MSG audio_init=0 audio_rate=${spec.rate || 12000} sample_rate=${spec.rate || 12000}.000000`) });
        const rate = spec.rate || 12000;
        for (let b = 0; b < spec.blocks; b++) {
            if (b >= (spec.silent_from === undefined ? spec.blocks : spec.silent_from)) break;
            ws.onmessage({ data: iq_wave({ seq: b, t0: spec.t0, first: b * BS, rate,
                                           delay: spec.delay,
                                           last: spec.last_fixed === undefined ? b % 24 : spec.last_fixed }) });
        }
    }

    Promise.resolve().then(() => {
        if (ws.closed || !ws.onopen) return;
        ws.onopen();
    });
    return ws;
}

function make_dep(status, waves) {
    const dep = {
        sockets: [], fetches: {}, page_scheme: 'http:',
        t: gps_ms(300000), rand_i: 0,
        now: () => dep.t,
        random: () => 0.01 + 0.125 * (dep.rand_i++ % 8),
        sleep_ms: (ms) => { dep.t += ms; return Promise.resolve(); },
        fetch: (url) => {
            const origin = url.replace(/\/status$/, '');
            dep.fetches[origin] = (dep.fetches[origin] || 0) + 1;
            const s = status[origin];
            if (s === undefined) return Promise.reject('nothing answering at ' + url);
            return Promise.resolve({ status: 200, body: typeof s === 'function' ? s(dep.fetches[origin]) : s });
        },
        open_ws: (url) => {
            const origin = url.replace(/^ws:\/\//, 'http://').replace(/\/kiwi\/.*/, '');
            const spec = waves[origin];
            if (!spec) throw new Error('no sound stream for ' + url);
            return fake_wave(dep, url, spec);
        }
    };
    return dep;
}

// Blocks in the shape tdoa_stamp_axis takes, for the cases that need axes rather than
// a session. Same waveform and the same rule as iq_wave: the header second names the
// end of the block, so the stamp is one block period past its first sample.
function wave_blocks(t0, n, delay, rate) {
    rate = rate || 12000;
    const out = [];
    for (let b = 0; b < n; b++) {
        const re = new ctx.Float64Array(BS), im = new ctx.Float64Array(BS);
        for (let i = 0; i < BS; i++) {
            const v = emission(t0 + (b * BS + i) / rate - delay);
            re[i] = v[0]; im[i] = v[1];
        }
        const sec = t0 + (b * BS + BS) / rate;
        out.push({ re, im, first: b * BS, last: b % 24,
                   gpssec: Math.floor(sec), gpsnsec: Math.round((sec - Math.floor(sec)) * 1e9) });
    }
    return out;
}

// The group every successful case is built from: three stations around a transmitter
// whose position the check knows.
const TX = { lat: 49.0, lon: 4.0 };
function trio() {
    return [
        station('http://a:8073', 47.0, 8.0, TX),
        station('http://b:8073', 48.5, 2.5, TX),
        station('http://c:8073', 51.5, 5.0, TX)
    ];
}

// rows for the panel + /status and wavefront specs for the fakes
function scenario(stations, opts) {
    const o = opts || {};
    const status = {}, waves = {};
    for (const s of stations) {
        status[s.origin] = status_body(o.status && o.status[s.origin] !== undefined ? o.status[s.origin] : {});
        const t0 = (o.t0 === undefined) ? 300000 : (typeof o.t0 === 'function' ? o.t0(s) : o.t0);
        // 240 blocks of 512 samples at 12 kHz is 10.2 s of stream, which is what the
        // group check needs: tdoa_group_accept refuses a group whose receivers have
        // less than 10 s in common, so a shorter fake session is a refusal rather
        // than a measurement
        if (o.pwd && o.pwd[s.origin]) s.pwd = o.pwd[s.origin];
        waves[s.origin] = { t0, delay: s.delay, blocks: o.blocks || 240, badp: o.badp && o.badp[s.origin],
                            rate: (o.rate && o.rate[s.origin]) || 12000,
                            silent_from: o.silent_from && o.silent_from[s.origin],
                            last_fixed: o.last_fixed && o.last_fixed[s.origin] };
    }
    const dep = make_dep(status, waves);
    if (o.now_ms !== undefined) dep.t = o.now_ms;
    const p = ctx.tdoa_panel_new(dep, o.cfg);
    for (const s of stations) p.add({ origin: s.origin, freq_khz: s.freq_khz, lat: s.lat, lon: s.lon, pwd: s.pwd });
    return { dep, p, stations };
}

async function run(sc, opts) {
    return sc.p.start(Object.assign({ collect_s: 2, status_poll_s: 1 }, opts || {}));
}

function position_error(fix) {
    return haversine_m({ lat: fix.lat, lon: fix.lon }, TX);
}

// ---------------------------------------------------------------- row validation

test('the panel needs the three dependencies it cannot work without', () => {
    for (const dep of [undefined, {}, { fetch() {} }, { fetch() {}, open_ws() {} }])
        assert.throws(() => ctx.tdoa_panel_new(dep), /needs dep.fetch, dep.open_ws and dep.now/);
    ctx.tdoa_panel_new({ fetch() {}, open_ws() {}, now() { return 0; } });
});

test('an origin is a scheme, a host and a port, and the reason says which part is wrong', () => {
    const ok = ['http://a:8073', 'https://a.example.com', 'http://10.0.0.7:8073', 'http://[::1]:8073'];
    for (const o of ok)
        assert.strictEqual(ctx.tdoa_row_check({ origin: o, freq_khz: 7750, lat: 47, lon: 8 }), null, o);
    const bad = {
        'http://a:8073/path': 'must not carry a path', 'http://a:8073/?x=1': 'query',
        'http://a:8073/#x': 'fragment', 'http://u:a@a:8073': 'credentials',
        'ftp://a:8073': 'start with http:// or https://', 'a:8073': 'start with http:// or https://',
        'http://a:8073:9': 'http(s)', '': 'http(s)'
    };
    for (const [o, why] of Object.entries(bad)) {
        const r = ctx.tdoa_row_check({ origin: o, freq_khz: 7750, lat: 47, lon: 8 });
        assert.ok(r, `${o} must be refused`);
        assert.ok(r.toLowerCase().includes(why.toLowerCase()), `${o}: <${r}> must mention ${why}`);
    }
    // surrounding blanks are what a paste leaves behind, not a mistake
    assert.strictEqual(ctx.tdoa_row_check({ origin: '  http://a:8073 ', freq_khz: 7750, lat: 47, lon: 8 }), null);
});

test('a frequency outside HF is refused, because only the HF bitstream stamps its IQ', () => {
    const bad = [undefined, '', 'abc', 0, -1, 30501, 1e9, NaN, Infinity];
    for (const f of bad) {
        const r = ctx.tdoa_row_check({ origin: 'http://a:8073', freq_khz: f, lat: 47, lon: 8 });
        assert.ok(r && /kHz/.test(r), `${f} must be refused as a frequency`);
    }
    for (const f of [135, 7750, 7750.5, '14200', 30500])
        assert.strictEqual(ctx.tdoa_row_check({ origin: 'http://a:8073', freq_khz: f, lat: 47, lon: 8 }), null, `${f}`);
});

test('a station without a position cannot be in a fix, so the row needs one', () => {
    const noPos = ctx.tdoa_row_check({ origin: 'http://a:8073', freq_khz: 7750 });
    assert.ok(/latitude/.test(noPos), noPos);
    assert.ok(/latitude/.test(ctx.tdoa_row_check({ origin: 'http://a:8073', freq_khz: 7750, lat: 47 })), 'lon missing');
    assert.ok(/latitude/.test(ctx.tdoa_row_check({ origin: 'http://a:8073', freq_khz: 7750, lon: 8 })), 'lat missing');
    assert.ok(/between -90 and 90/.test(ctx.tdoa_row_check({ origin: 'http://a:8073', freq_khz: 7750, lat: 91, lon: 8 })));
    assert.ok(/between -180 and 180/.test(ctx.tdoa_row_check({ origin: 'http://a:8073', freq_khz: 7750, lat: 47, lon: -181 })));
    // a hemisphere letter or a thousands separator would make the panel guess
    assert.ok(/decimal degrees/.test(ctx.tdoa_row_check({ origin: 'http://a:8073', freq_khz: 7750, lat: '47N', lon: 8 })));
    assert.ok(/decimal degrees/.test(ctx.tdoa_row_check({ origin: 'http://a:8073', freq_khz: 7750, lat: '47,5', lon: 8 })));
    for (const [lat, lon] of [['47.5', '8.25'], [-90, -180], [0, 0], ['-0.000001', '179.999999']])
        assert.strictEqual(ctx.tdoa_row_check({ origin: 'http://a:8073', freq_khz: 7750, lat, lon }), null, `${lat},${lon}`);
});

test('two rows for one receiver are refused: TDoA measures between places', () => {
    const p = ctx.tdoa_panel_new({ fetch() {}, open_ws() {}, now() { return 0; } });
    const one = p.add({ origin: 'http://a:8073', freq_khz: 7750, lat: 47, lon: 8 });
    assert.strictEqual(one.error, null);
    const dup = p.add({ origin: 'http://a:8073', freq_khz: 14200, lat: 47, lon: 8 });
    assert.ok(/already in the list/.test(dup.error), dup.error);
    // a second row that repeats an already-invalid origin is refused for its own reason
    const bad1 = p.add({ origin: 'http://b:8073/x', freq_khz: 7750, lat: 47, lon: 8 });
    assert.ok(/path/.test(bad1.error), bad1.error);
    // the row is refused for the first thing wrong with it, not for the second
    const bad2 = p.add({ origin: 'http://b:8073/x', freq_khz: 0, lat: 47, lon: 8 });
    assert.ok(/path/.test(bad2.error), bad2.error);
    assert.ok(p.remove(dup.id) && !p.remove(dup.id));
    assert.strictEqual(p.valid().length, 1);
});

// ---------------------------------------------------------------- starting

test('Start is refused before any channel is spent, with the reason', async () => {
    const sc = scenario(trio().slice(0, 2));
    const rep = await run(sc);
    assert.strictEqual(rep.ok, false);
    assert.strictEqual(rep.stage, 'panel');
    assert.match(rep.reason, /at least 3 receivers/);
    assert.match(rep.reason, /hyperbola/);
    assert.strictEqual(sc.dep.sockets.length, 0, 'no socket may be opened for a refused start');
});

test('an invalid row stops the collection rather than being quietly left out', async () => {
    const stations = trio();
    const sc = scenario(stations);
    sc.p.add({ origin: 'http://d:8073', freq_khz: 7750 });           // no position
    const rep = await run(sc);
    assert.strictEqual(rep.ok, false);
    assert.match(rep.reason, /fix the rows first/);
    assert.match(rep.reason, /http:\/\/d:8073/);
    assert.strictEqual(sc.dep.sockets.length, 0);
    const view = sc.p.stations_view();
    assert.strictEqual(view[3].state, 'invalid');
});

test('more rows than the panel will sample is refused, not truncated', async () => {
    const four = trio().concat([station('http://d:8073', 50.0, 10.0, TX)]);
    const sc = scenario(four, { cfg: { max_stations: 3 } });
    const rep = await run(sc);
    assert.strictEqual(rep.ok, false);
    assert.match(rep.reason, /at most 3 receivers/);
    assert.strictEqual(sc.dep.sockets.length, 0);
});

test('a second start while one is running is refused', async () => {
    const sc = scenario(trio());
    const started = sc.p.start({ collect_s: 2, status_poll_s: 1 });
    assert.strictEqual(sc.p.can_start(), 'a collection is already running');
    const rep = await started;
    assert.ok(rep.ok, rep.reason);
    assert.notStrictEqual(sc.p.can_start(), 'a collection is already running');
});

// ---------------------------------------------------------------- the password

test('a station whose receiver wants a password is offered one', async () => {
    const trio_ = trio();
    const sc = scenario(trio_, { pwd: { [trio_[0].origin]: 'p&ss w#rd' } });
    const rep = await run(sc);
    assert.ok(rep.ok, rep.reason);

    const ws = sc.dep.sockets.find(w => /a:8073/.test(w.url));
    // first out, and encoded: the server sscanf()s the field and URL-decodes it, so
    // an unencoded space or '&' would end the command before the password did
    assert.strictEqual(ws.sent[0], 'SET auth t=kiwi p=p%26ss%20w%23rd', ws.sent.join('\n'));
    const other = sc.dep.sockets.find(w => /b:8073/.test(w.url));
    assert.strictEqual(other.sent[0], 'SET auth t=kiwi p=#', 'a row without one sends the open-receiver form');
});

test('a password the receiver refuses is reported without repeating it', async () => {
    const trio_ = trio();
    const asked = trio_[1].origin;
    const sc = scenario(trio_, { pwd: { [asked]: 'sekret' }, badp: { [asked]: 4 } });
    const rep = await run(sc);
    assert.strictEqual(rep.ok, false);
    const by = {};
    for (const st of rep.stations) by[st.origin] = st;
    assert.strictEqual(by[asked].state, 'refused');
    assert.match(by[asked].reason, /no admin password set/);
    assert.ok(!JSON.stringify(rep).includes('sekret'), 'the report carries the password');

    // and it is not in the row list the operator shares either: the row holds it to
    // connect with, and the panel's own rendering (tests/test_tdoa_ui.js) draws none
    // of the pwd field
    assert.strictEqual(sc.p.rows.find(r => r.origin === asked).pwd, 'sekret');
});

// ---------------------------------------------------------------- the week scale

test('the page clock is converted to a GPS week second, not handed over raw', () => {
    for (const ws of [0, 1, 300000, 604799.5]) {
        const got = ctx.tdoa_utc_week_sec(gps_ms(ws), PCFG.leap_s);
        assert.ok(got >= 0 && got < WEEK, `${ws} -> ${got}`);
        assert.ok(Math.abs(got - ws) < 1, `${ws} -> ${got}`);
    }
    // a leap offset of 0 names a week second 18 s away from the stamps' own
    assert.strictEqual(ctx.tdoa_utc_week_sec(gps_ms(300000), 0), 299982);
    // the trap this conversion exists for: the unix clock is 522 weeks away from the
    // stamps' scale, so using it directly picks a week far from any session
    const unix_sec = PCFG.gps_epoch_unix_s + 300000;
    assert.strictEqual(Math.round((unix_sec - 300000) / WEEK), 522);
    assert.strictEqual(Math.round((ctx.tdoa_utc_week_sec(gps_ms(300000)) - 300000) / WEEK), 0);
});

test('sessions on either side of a GPS week boundary are lined up before they are judged', async () => {
    const stations = trio();
    // the session straddles the rollover: A starts four seconds before it, the other
    // two after it. Their stamps are a week apart until the panel aligns them.
    // in seconds, on the scale the panel ends up using: the week boundary is at zero,
    // so A's stamps are week-N numbers that run past the end of the week while B and C
    // report week N+1 numbers from half a second after the boundary
    // 330 blocks so that the part all three have in common (the span less the 2.5 s
    // the sessions are staggered by) is still over the group check's 10 s
    const sc = scenario(stations, { t0: (s) => (s.origin === 'http://a:8073' ? -2 : 0.5), now_ms: gps_ms(1), blocks: 330 });

    const rep = await run(sc);
    assert.ok(rep.ok, rep.reason);
    assert.strictEqual(sc.p.aligned, 3, 'every axis was given the same week');
    assert.ok(position_error(rep.fix) < 1000, `fix error ${position_error(rep.fix)} m`);

    // witness that the alignment was needed: the same axes unaligned have no time in
    // common at all, which is what the group check would have said
    const raw = sc.p.group.result().axes;
    const a0 = raw[0].t[0], b0 = raw[1].t[0];
    assert.ok(Math.abs(a0 - b0) > WEEK / 2, `the unaligned axes are a week apart (${a0} vs ${b0})`);
    assert.ok(sc.p.result.span.overlap_s[0] > 4, `the aligned session has ${sc.p.result.span.overlap_s[0]} s in common`);
    assert.strictEqual(ctx.tdoa_common_span(raw), null);
});

// ---------------------------------------------------------------- the end-to-end fix

test('three receivers with a known transmitter come back at that transmitter', async () => {
    const stations = trio();
    const sc = scenario(stations);
    const rep = await run(sc);
    assert.strictEqual(rep.ok, true, rep.reason);
    const fix = rep.fix;
    const err = position_error(fix);
    assert.ok(err < 1000, `fix ${fix.lat.toFixed(6)},${fix.lon.toFixed(6)} is ${err} m from the transmitter`);
    assert.strictEqual(fix.pairs.length, 3);
    assert.strictEqual(fix.used, 3);
    assert.strictEqual(fix.ndf, 1);
    assert.ok(!fix.notes.length, `no honesty notes expected, got ${JSON.stringify(fix.notes)}`);
    assert.ok(fix.windows >= 6, `only ${fix.windows} lag windows were usable`);
    for (const [i, s] of stations.entries()) {
        const got = fix.distance_km[i] * 1000;
        assert.ok(Math.abs(got - s.distance_m) < 2000,
            `${s.origin}: ${got} km from the fix, ${s.distance_m / 1000} km in the geometry`);
        assert.ok(Math.abs(fix.residual_ns[i]) < 200, `${s.origin} residual ${fix.residual_ns[i]} ns`);
    }
    for (const pair of fix.pairs) {
        assert.ok(pair.usable && !pair.ambiguous, pair.name);
        assert.ok(pair.windows >= 6, `${pair.name}: ${pair.windows} windows`);
        assert.ok(pair.spread_s < 1e-7, `${pair.name} spread ${pair.spread_s}`);
    }
    assert.strictEqual(rep.group_refuse, null);
    assert.ok(rep.elapsed_ms > 0);
});

test('a station that arrives silent stays in the report with its reason', async () => {
    const stations = trio().concat([station('http://d:8073', 50.0, 10.0, TX)]);
    const silent = 'http://d:8073';
    const sc = scenario(stations, {
        cfg: { max_stations: 4 },
        silent_from: { [silent]: 0 },
        status: { [silent]: {} }
    });
    const rep = await run(sc);
    assert.ok(rep.ok, rep.reason);
    const by = {};
    for (const s of rep.stations) by[s.origin] = s;
    assert.strictEqual(by[silent].state, 'refused');
    assert.match(by[silent].reason, /no samples arrived/);
    assert.strictEqual(by[silent].seconds, 0);
    // the fix is the three stations that produced samples, and it says so
    assert.strictEqual(rep.fix.stations, 3);
    assert.strictEqual(rep.fix.pairs.length, 3, 'a station with no samples is not correlated against');
    assert.ok(position_error(rep.fix) < 1000, `${position_error(rep.fix)} m`);
});

test('a receiver that cannot stamp is turned away in its own words, and the group says so', async () => {
    const stations = trio();
    const bad = 'http://b:8073';
    const sc = scenario(stations, {
        status: { [bad]: { tdoa_ch: '-1', sample_clock: 'locked', sample_clock_gps: 'no anchor' } }
    });
    const rep = await run(sc);
    assert.strictEqual(rep.ok, false);
    const by = {};
    for (const s of rep.stations) by[s.origin] = s;
    assert.strictEqual(by[bad].state, 'refused');
    assert.match(by[bad].reason, /no anchor/);
    assert.match(rep.reason, /fewer than three receivers/);
    assert.strictEqual(rep.fix.stage, 'group');
    assert.ok(Number.isNaN(rep.fix.lat), 'no position is reported for a group that was refused');
    // it was asked, so the panel knows; it just did not open a stream on it
    // asked once, then left alone: the group poll only bothers a station that is
    // still streaming, so a receiver that said no is not asked again
    assert.strictEqual(sc.dep.fetches[bad], 1);
});

test('a receiver at its user limit is not connected to', async () => {
    const stations = trio();
    const full = 'http://c:8073';
    const sc = scenario(stations, { status: { [full]: { users: '25' } } });
    const rep = await run(sc);
    assert.strictEqual(rep.ok, false);
    const by = {};
    for (const s of rep.stations) by[s.origin] = s;
    assert.strictEqual(by[full].state, 'refused');
    assert.match(by[full].reason, /user limit 25\/25/);
    assert.strictEqual(sc.dep.sockets.filter(ws => ws.url.includes('c:8073')).length, 0);
});

test('one pair with nothing in it is reported, not dropped in silence', async () => {
    const axes = [], positions = {};
    for (const [i, s] of trio().entries()) {
        const blocks = [];
        for (let b = 0; b < 40; b++)
            blocks.push({ re: new ctx.Float64Array(BS), im: new ctx.Float64Array(BS),
                          first: 0, last: b % 24, gpssec: 300000 + b * BS / 12000, gpsnsec: 0 });
        const st = ctx.tdoa_stamp_axis(blocks, { rate: 12000 });
        st.origin = s.origin; st.name = s.origin;
        axes.push(st);
        positions[s.origin] = { lat: s.lat, lon: s.lon };
    }
    const fix = ctx.tdoa_fix(axes, positions, {});
    assert.strictEqual(fix.ok, false);
    assert.strictEqual(fix.stage, 'pairs');
    assert.match(fix.reason, /fewer than 3 usable pairs \(0 of 3\)/);
    for (const pair of fix.pairs) {
        assert.ok(!pair.usable && /no usable lag/.test(pair.why), pair.why);
        assert.match(pair.note, /no correlation peak/, pair.note);
    }
});

test('an axis the operator has no position for stops the fix rather than being left out', () => {
    const stations = trio(), axes = [], positions = {};
    for (const [i, s] of stations.entries()) {
        axes.push({ origin: s.origin, name: s.origin, t: new ctx.Float64Array([1, 2, 3]),
                    re: new ctx.Float64Array(3), im: new ctx.Float64Array(3), fs: 12000 });
        if (s.origin !== 'http://c:8073') positions[s.origin] = { lat: s.lat, lon: s.lon };
    }
    const fix = ctx.tdoa_fix(axes, positions, {});
    assert.strictEqual(fix.ok, false);
    assert.strictEqual(fix.stage, 'position');
    assert.match(fix.reason, /no position given for http:\/\/c:8073/);
});

test('a two-station group is refused, not fitted and annotated', async () => {
    // relaxing the panel's own row rule does not relax the physics: two receivers
    // leave the transmitter somewhere on a hyperbola, and the fit scores that as a
    // perfect chi2 of zero. tdoa_group_accept is the one that says no, and the panel
    // has to pass that on rather than print the point with a note beside it
    const stations = trio().slice(0, 2);
    const sc = scenario(stations, { cfg: { min_stations: 2, min_pairs: 1 } });
    const rep = await run(sc);
    assert.strictEqual(rep.ok, false);
    assert.strictEqual(rep.group_refuse, 'fewer than three receivers');
    assert.strictEqual(rep.fix.stage, 'group');
    assert.match(rep.reason, /fewer than three receivers/);
    assert.ok(Number.isNaN(rep.fix.lat), 'and no position is reported');
    assert.strictEqual(rep.fix.pairs.length, 0, 'nothing was correlated against anything');
    // the streams were still collected, so the report says what each one delivered
    assert.strictEqual(rep.stations.length, 2);
    for (const st of rep.stations) assert.ok(st.seconds > 0, `${st.origin} was sampled`);
});

test('a group with too little time in common is refused before a position is printed', async () => {
    // 100 blocks is 4.3 s: every receiver is healthy, stamped and on grid, but they
    // have too little time together for the lags to mean anything. Correlating them
    // anyway would produce a number with nothing behind it
    const sc = scenario(trio(), { blocks: 100 });
    const rep = await run(sc);
    assert.strictEqual(rep.ok, false);
    assert.match(rep.group_refuse, /less than 10 s in common/);
    assert.match(rep.reason, /less than 10 s in common/);
    assert.ok(['http://a:8073', 'http://b:8073', 'http://c:8073'].every(o => rep.group_refuse.includes(o)),
        'the reason names every station that is short: '+ rep.group_refuse);
    assert.strictEqual(rep.fix.stage, 'group');
    assert.ok(Number.isNaN(rep.fix.lat));
    // and it is the group that is short, not one station: all three were sampled
    for (const st of rep.stations) assert.ok(st.seconds > 4, `${st.origin} ${st.seconds} s`);
});

test('a fit with no redundancy says it has no redundancy', () => {
    // the case the note exists for: three streams, but A and B have no time in common
    // with each other, so their pair contributes no window and two pairs are left for
    // two unknowns. Built from axes rather than a session, because a group this
    // broken is refused at the group check before it reaches a fit
    const stations = trio();
    // A 300000.1-300004.3, B 300004.6-300008.8 (a gap between them, so their own
    // pair has nothing to correlate), C covering both from 299999.6 to 300008.8
    const spans = [[300000, 100], [300004.5, 100], [299999.5, 220]];
    const axes = [], positions = {};
    for (const [i, s] of stations.entries()) {
        const [t0, n] = spans[i];
        const ax = ctx.tdoa_stamp_axis(wave_blocks(t0, n, s.delay), { rate: 12000 });
        ax.origin = s.origin; ax.name = s.origin;
        axes.push(ax);
        positions[s.origin] = { lat: s.lat, lon: s.lon };
    }

    const fix = ctx.tdoa_fix(axes, positions, { min_pairs: 2 });
    assert.ok(fix.ok, fix.reason);
    assert.strictEqual(fix.used, 2, 'only the pairs that share time');
    assert.strictEqual(fix.ndf, 0);
    assert.strictEqual(fix.degenerate, true);
    assert.strictEqual(fix.pairs.filter(q => !q.usable).length, 1);
    assert.ok(fix.pairs.every(q => q.usable || /no usable lag/.test(q.why)),
        JSON.stringify(fix.pairs.map(q => q.why)));

    // the same numbers as words: a perfect-looking chi2 is not the whole story, and
    // fix_view is where the panel is obliged to say so
    const p = ctx.tdoa_panel_new({ fetch() {}, open_ws() {}, now() { return 0; } });
    p.fix = fix;
    const view = p.fix_view();
    assert.ok(view.ok, JSON.stringify(view));
    assert.match(view.notes.join('; '), /no redundancy/);
});

test('two transmitters in one session come back as an ambiguous answer, not a chosen one', async () => {
    // the same three receivers, but the emission changes halfway through and the
    // second wavefront arrives from a different place: each pair's windows then fall
    // into two populations, and picking one of them is a guess
    const stations = trio();
    const other = { lat: 49.6, lon: 4.6 };
    const status = {}, waves = {};
    const SPLIT = 100, NBLOCKS = 240;               // blocks: 4.3 s then 6.0 s
    for (const s of stations) {
        status[s.origin] = status_body({});
        waves[s.origin] = { t0: 300000, blocks: 0, spec: s };
    }
    const dep = make_dep(status, waves);
    const p = ctx.tdoa_panel_new(dep);
    for (const s of stations) p.add({ origin: s.origin, freq_khz: s.freq_khz, lat: s.lat, lon: s.lon });

    // a socket that hears one transmitter for the first part of the session and the
    // other for the rest
    dep.open_ws = (url) => {
        const origin = url.replace(/^ws:\/\//, 'http://').replace(/\/kiwi\/.*/, '');
        const s = stations.find(x => x.origin === origin);
        const ws = { url, sent: [], closed: false, binaryType: '',
                     send(x) { ws.sent.push(x); }, close() { ws.closed = true; if (ws.onclose) ws.onclose(); } };
        dep.sockets.push(ws);
        const d2 = haversine_m({ lat: s.lat, lon: s.lon }, other) / C_LIGHT;
        Promise.resolve().then(() => {
            ws.onopen();
            ws.onmessage({ data: 'MSG audio_init=0 audio_rate=12000 sample_rate=12000.000000' });
            for (let b = 0; b < NBLOCKS; b++)
                ws.onmessage({ data: iq_wave({ seq: b, t0: 300000, first: b * BS, rate: 12000,
                                              delay: (b < SPLIT ? s.delay : d2), last: b % 24 }) });
        });
        return ws;
    };

    const rep = await p.start({ collect_s: 2, status_poll_s: 1 });
    assert.ok(rep.ok, rep.reason);
    assert.strictEqual(rep.fix.ambiguous, true);
    assert.ok(/two distinct lag populations/.test(rep.fix.notes.join('; ')), JSON.stringify(rep.fix.notes));
    const amb = rep.fix.pairs.filter(q => q.ambiguous);
    assert.strictEqual(amb.length, 3, 'every pair sees both wavefronts');
    for (const q of amb) {
        assert.strictEqual(q.groups.length, 2, q.name);
        const [g0, g1] = q.groups;
        assert.ok(Math.abs(g0.mean_s - g1.mean_s) > 1e-4, `${q.name} populations ${g0.mean_s} / ${g1.mean_s}`);
        assert.ok(g0.count >= 2 && g1.count >= 2, `${q.name} ${g0.count}/${g1.count}`);
        assert.ok(!Number.isNaN(q.mean_s) && !Number.isNaN(q.spread_s), q.name);
    }
});

test('stopping a collection leaves the panel startable again', async () => {
    const sc = scenario(trio());
    const first = await run(sc);
    // the arrays the panel builds live in the vm's realm, so these assertions ask
    // the length and the text rather than comparing array identity
    assert.strictEqual(first.notes.length, 0, `a run nobody interrupted reported ${JSON.stringify(first.notes)}`);

    // Closing the panel, or pressing Stop a moment too late, reaches stop() after the
    // collection has already finished. That interrupts nothing, so it must not be
    // written down as if it had: the note is a claim about the run, and a report that
    // makes it falsely is worse than one that omits it.
    sc.p.stop();
    assert.strictEqual(sc.p.running, false);
    assert.strictEqual(sc.p.can_start(), null);
    assert.strictEqual(sc.p.notes.length, 0, JSON.stringify(sc.p.notes));

    const rep = await run(sc);
    assert.ok(rep.ok, rep.reason);
    assert.strictEqual(rep.notes.length, 0, "a fresh run inherited an earlier run's note");
});

// A collection the operator stops resolves with the numbers its shorter window
// supports, and those numbers are indistinguishable from a complete run: same fix,
// same error bars, fewer samples. The interruption has to arrive in the report, not
// only in panel state the page cannot read.
test('a collection stopped mid-run carries the reason it is shorter', async () => {
    const sc = scenario(trio());
    const running = sc.p.start({ collect_s: 2, status_poll_s: 1 });
    sc.p.stop();        // the Stop button, sockets still open
    sc.p.stop();        // and closing the panel while they are coming down
    const rep = await running;
    const stops = (rep.notes || []).filter(n => /stopped by the operator/.test(n));
    assert.strictEqual(stops.length, 1, `notes for a twice-stopped run: ${JSON.stringify(rep.notes)}`);
    assert.ok(rep.stations.length, 'the shortened run still reports its stations');
    assert.strictEqual(JSON.stringify(sc.p.report().notes), JSON.stringify(rep.notes),
        'the report a later read gives matches the run');
});

test('a stream whose sample rate cannot be measured leaves the group and says so', async () => {
    const stations = trio();
    const bad = 'http://c:8073';
    // one position solution for the whole session: there is no anchor pair to measure
    // a rate from, which is a receiver problem, not a correlation problem
    const sc = scenario(stations, { last_fixed: { [bad]: 3 } });
    const rep = await run(sc);
    assert.strictEqual(rep.ok, false);
    const c = rep.stations.find(x => x.origin === bad);
    assert.match(c.reason, /too few usable stamp intervals/);
    assert.match(rep.group_refuse, /fewer than three receivers/);
    assert.strictEqual(rep.fix.stage, 'group');
});

test('a fit the pair spreads cannot support is flagged, not just printed', async () => {
    const sc = scenario(trio());
    sc.p.cfg.max_chi2_ndf = 0;
    const rep = await run(sc);
    assert.ok(rep.ok, rep.reason);
    assert.match(rep.fix.notes.join('; '), /residuals are .* times what the pair spreads claim/);
    assert.ok(/chi2\/ndf/.test(rep.fix.notes.join('; ')), rep.fix.notes.join('; '));
});

test('the station rows survive a run, so the same list can be sampled again', async () => {
    const sc = scenario(trio());
    const first = await run(sc);
    assert.ok(first.ok, first.reason);
    const second = await run(sc);
    assert.ok(second.ok, second.reason);
    assert.strictEqual(sc.p.rows.length, 3);
    assert.ok(sc.dep.sockets.length >= 6, 'each run opened its own stream per station');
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
        console.log(`\n${failures.length}/${cases.length} TDoA panel cases failed`);
        process.exit(1);
    }
    console.log(`\nall ${cases.length} TDoA panel cases passed`);
})();
