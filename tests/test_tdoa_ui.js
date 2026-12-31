// The panel half of TDoA as the browser actually loads it: web/extensions/TDoA/TDoA.js.
//
// The other TDoA tests cover the arithmetic (tdoa_dsp), the stamps (tdoa_stamps),
// the connections (tdoa_collect) and the start gate (tdoa_panel). None of them
// covers the file that glues them into a page: what the server has to say before
// the controls can be built, which modules get fetched to build them, what an
// operator sees for a number that was never measured, what happens to someone
// else's sound channel when the panel is closed, and that every string arriving
// over the wire is escaped before it reaches innerHTML. Those are the parts that
// fail silently -- a mistyped module name or a dropped 'ready' leaves a panel that
// looks fine and never runs.
//
// The four modules are loaded here for real, so the panel object TDoA.js drives is
// the one that ships; only the page (w3_*, ext_*, kiwi_load_js_dir, the DOM) is
// faked. No network is touched.

const assert = require('assert');
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const DIR = path.join(__dirname, '../web/extensions/TDoA');
const MODULES = ['tdoa_dsp.js', 'tdoa_stamps.js', 'tdoa_collect.js', 'tdoa_panel.js'];

const cases = [];
function test(name, fn) { cases.push([name, fn]); }

// ---- the page the panel thinks it is running in ----

function page(cfg_in, creds) {
    const els = new Map();
    const page_state = Object.assign({ cookies: {}, url_params: {} }, creds || {});
    const cfg = Object.assign({}, cfg_in);       // the admin config the page was given
    const log = { js_load: [], panel_shown: [], controls_wh: [], ext_switch: [], console: [], config: [] };

    // w3_el() in web/kiwi/w3_util.js resolves a field by trying the name as given,
    // then with 'id-' added, then with the cfg. prefix added. w3_input() names its
    // element 'id-' + the path, dots and all. Kept faithful here because that is
    // how a panel finds the fields it created: an id built by hand from a dotted
    // path names nothing.
    const add_id = p => (p === '' || p === 'body') ? p : (p.startsWith('id-') ? p : 'id-' + p);
    const add_toplevel = p => (!p.startsWith('cfg.') && !p.startsWith('adm.')) ? 'cfg.' + p : p;

    function lookup(name) {
        if (!name) return null;
        for (const cand of [name, add_id(name), add_toplevel(name), add_id(add_toplevel(name))])
            if (els.has(cand)) return els.get(cand);
        return null;
    }

    function make(id) {
        const e = { id, value: '', innerHTML: '' };
        els.set(id, e);
        return e;
    }

    // a leading 'id-...' token in a psa is an element, the same way w3_div() makes one
    function declare(psa) {
        for (const token of String(psa || '').split(/[\s|]+/))
            if (token.startsWith('id-') && !els.has(token))
                make(token);
    }

    // the w3_* builders only have to produce text the assertions can read
    const flat = a => Array.isArray(a)? a.map(flat).join('') : (typeof a == 'string'? a : '');
    const text = args => args.map(flat).join('');
    const ctx = vm.createContext({
        Math, Date, JSON, Promise, Error, isFinite, isNaN, parseInt, parseFloat, String, Number,
        setTimeout, clearTimeout, setInterval, clearInterval, Buffer,

        window: { location: { protocol: 'http:', host: 'bench.local:8073' } },

        console: { log: s => log.console.push(s) },

        w3_el: id => (typeof id == 'string' ? lookup(id) : id),
        w3_div: (psa, ...a) => { declare(psa); return `<div class="${psa}">${text(a)}</div>`; },
        w3_inline: (psa, ...a) => { declare(psa); return `<span class="${psa}">${text(a)}</span>`; },
        w3_table: (psa, ...a) => { declare(psa); return `<table class="${psa}">${text(a)}</table>`; },
        w3_table_heads: (psa, ...a) => `<thead>${a.map(flat).join('|')}</thead>`,
        w3_table_body: (psa, ...a) => `<tbody>${text(a)}</tbody>`,
        w3_table_row: (psa, ...a) => `<tr>${text(a)}</tr>`,
        w3_table_cells: (psa, ...a) => `<td>${a.map(flat).join('</td><td>')}</td>`,
        w3_col_percent: (psa, ...a) => text(a),
        w3_input: (psa, label, p, val, cb, placeholder) => {
            const id = add_id(p);
            make(id);
            return `<input id="${id}" label="${label}" placeholder="${placeholder}">`;
        },
        w3_button: (psa, label, cb) => `<button cb="${cb}">${label}</button>`,

        ext_switch_to_client: (name, first_time, cb) => { log.ext_switch.push([name, first_time, cb]); return true; },
        ext_panel_show: (controls, data, cb, hide_cb) => log.panel_shown.push({ controls, data, hide_cb }),
        ext_set_controls_width_height: (w, h) => log.controls_wh.push([w, h]),
        ext_get_freq_kHz: () => 7750,

        // web/kiwi/kiwi_util.js: the connection password a page was given is kept in
        // a cookie named after the connection type, percent-encoded, and a URL
        // parameter is what a link to a password-protected receiver carries. Overridable
        // per case because which of the two is present is what decides the answer.
        readCookie: name => (page_state.cookies[name] === undefined ? null : page_state.cookies[name]),
        kiwi_url_param: (names, dflt) => (page_state.url_params[names[0]] === undefined ? dflt : page_state.url_params[names[0]]),
        kiwi_decodeURIComponent: (id, uri) => { try { return decodeURIComponent(uri); } catch (ex) { return null; } },

        // the admin half: web/admin.html loads the same file and asks it for
        // TDoA_config_html() (extint_list_js/extint_load_extension_configs in
        // extensions/ext.cpp). ext_config_html() is what turns the answer into a
        // nav entry plus the "User enabled?" switch, so the stub records the call
        // instead of drawing it.
        rx_chans: 4,
        ext_get_cfg_param: (p, dflt) => (p in cfg ? cfg[p] : dflt),
        ext_config_html: (vars, prefix, nav, title, s) => log.config.push({
            ext_name: vars.ext_name, prefix, nav, title, s
        }),
        w3_select: (psa, label, _p, path, val, opts) =>
            `<select path="${path}" val="${val}">${Object.keys(opts).map(k => '<option value="' + k + '">' + opts[k] + '</option>').join('')}</select>`,
        w3_inline_percent: (psa, ...a) => text(a),
        time_display_html: name => `<time>${name}</time>`,
        time_display_setup: () => {},

        // the real converters from web/kiwi/kiwi_util.js, over bytes
        arrayBufferToString: buf => Buffer.from(buf).toString('latin1'),
        arrayBufferToStringLen: (buf, len) => Buffer.from(buf).toString('latin1').slice(0, len),

        kiwi_load_js_dir: (dir, files, cb) => {
            log.js_load.push({ dir, files: files.slice(), cb });
            if (cb)
                ctx[cb]();
            return true;
        }
    });

    for (const f of MODULES)
        vm.runInContext(fs.readFileSync(path.join(DIR, f), 'utf8'), ctx, { filename: f });
    vm.runInContext(fs.readFileSync(path.join(DIR, 'TDoA.js'), 'utf8'), ctx, { filename: 'TDoA.js' });

    ctx.__els = els;
    ctx.__log = log;
    ctx.__set = function(path, value) { const e = lookup(path) || make(add_id(path)); e.value = value; };
    ctx.__html = id => { const e = lookup(id); return e ? e.innerHTML : null; };
    ctx.__field = path => { const e = lookup(path); return e ? e.value : null; };
    ctx.__msg = s => ctx.TDoA_recv(Buffer.from(s, 'latin1'));
    return ctx;
}

// open the panel the way the server does: description first, then "ready"
function open_panel(p, description) {
    if (description)
        p.__msg('EXT ' + description);
    p.__msg('EXT ready');
}

// ---- the connection password ----

test('the panel offers this receiver the credential the page already used', () => {
    // the panel's connection is its own: it takes a sound channel and authenticates
    // for itself, so "but the page is connected" is not an answer to badp=
    const p = page({}, { cookies: { kiwi: 'p%26ss%20w%23rd' } });
    p.TDoA_main();
    assert.strictEqual(p.tdoa_session_pwd(), 'p&ss w#rd');

    // the row for this receiver carries it
    const p2 = page({}, { cookies: { kiwi: 'sekret' } });
    p2.TDoA_main();
    open_panel(p2, 'TDoA ext_description');
    const rows = p2.tdoa.panel.rows;
    assert.strictEqual(rows.length, 1);
    assert.strictEqual(rows[0].pwd, 'sekret');
});

test('a password carried in the URL is used when there is no cookie', () => {
    const p = page({}, { url_params: { pwd: 'from-the-link' } });
    p.TDoA_main();
    assert.strictEqual(p.tdoa_session_pwd(), 'from-the-link');

    // and neither, for an open receiver: '' is what makes the collector send "p=#",
    // which is what the browser client itself sends
    const open = page();
    open.TDoA_main();
    assert.strictEqual(open.tdoa_session_pwd(), '');
});

test('a typed station password reaches the row, leaves the field and is never drawn', () => {
    const p = page();
    p.TDoA_main();
    open_panel(p, 'TDoA ext_description');

    p.__set('tdoa.input.origin', 'http://other:8073');
    p.__set('tdoa.input.khz', '7750');
    p.__set('tdoa.input.lat', '47.1');
    p.__set('tdoa.input.lon', '8.1');
    p.__set('tdoa.input.pwd', 'sekret');
    p.tdoa_add_station_cb();

    const row = p.tdoa.panel.rows.find(r => r.origin === 'http://other:8073');
    assert.ok(row, JSON.stringify(p.tdoa.panel.rows));
    assert.strictEqual(row.pwd, 'sekret');
    assert.strictEqual(row.error, null);

    // the field is emptied: a station list is shown to other people, and a
    // screenshot of the controls should not carry someone's receiver password
    assert.strictEqual(p.__field('id-tdoa.input.pwd'), '');

    const drawn = p.__html('id-tdoa-rows-body') + p.__html('id-tdoa-note') +
        p.tdoa_rows_html(p.tdoa.panel.rows);
    assert.ok(!drawn.includes('sekret'), 'the password was rendered: ' + drawn);
});

// ---- the server -> client half ----

test('the panel is wired to its receive handler', () => {
    const p = page();
    p.TDoA_main();
    assert.strictEqual(p.__log.ext_switch.length, 1);
    const [name, first_time, cb] = p.__log.ext_switch[0];
    assert.strictEqual(name, 'TDoA');
    assert.strictEqual(first_time, true);
    assert.strictEqual(cb, p.TDoA_recv, 'the handler named at registration is the one that parses the description');
});

test('"ready" loads exactly the modules the panel calls', () => {
    const p = page();
    open_panel(p, 'lat=47.1 lon=8.2 gps=9');
    assert.strictEqual(p.__log.js_load.length, 1);
    const load = p.__log.js_load[0];
    assert.strictEqual(load.dir, 'extensions/TDoA/');
    assert.deepEqual(load.files, MODULES);
    assert.strictEqual(load.cb, 'tdoa_controls_setup');
    // the callback is what builds the controls, so a wrong name means a blank panel
    assert.ok(p.__log.panel_shown.length === 1, 'controls were not built by the load callback');
});

test('every module the panel lists exists in the extension directory', () => {
    const p = page();
    for (const f of p.tdoa.modules)
        assert.ok(fs.existsSync(path.join(DIR, f)), `web/extensions/TDoA/${f} is missing`);
    assert.deepEqual(p.tdoa.modules, MODULES);
});

test('the description may arrive in any order, and is only acted on at ready', () => {
    const p = page();
    p.__msg('EXT gps=12');
    p.__msg('EXT lat=46.5');
    p.__msg('EXT nonsense=1');		// unknown names are logged, not fatal
    assert.strictEqual(p.tdoa.panel, null, 'the controls were built before the description finished');
    assert.deepStrictEqual(p.__log.js_load, []);
    p.__msg('EXT lon=9.5 ready');
    assert.strictEqual(p.tdoa.local.lat, 46.5);
    assert.strictEqual(p.tdoa.local.lon, 9.5);
    assert.strictEqual(p.tdoa.local.gps, 12);
    assert.ok(p.__log.console.some(s => /UNKNOWN CMD nonsense/.test(s)), p.__log.console.join('\n'));
});

test('binary frames on the extension socket are ignored', () => {
    const p = page();
    open_panel(p, 'lat=47 lon=8 gps=9');
    const rows = p.tdoa.panel.rows.length;
    p.__msg('DAT' + '\x00\x01\x02\x03');
    assert.strictEqual(p.tdoa.panel.rows.length, rows);
    assert.strictEqual(p.tdoa.note, '');
});

test('this receiver joins the list at the position its own server reported', () => {
    const p = page();
    open_panel(p, 'lat=47.12345 lon=8.98765 gps=14');
    const rows = p.tdoa.panel.rows;
    assert.strictEqual(rows.length, 1);
    assert.strictEqual(rows[0].origin, 'http://bench.local:8073');
    assert.strictEqual(rows[0].freq_khz, 7750);
    assert.strictEqual(rows[0].lat, 47.12345);
    assert.strictEqual(rows[0].error, null, JSON.stringify(rows[0]));
});

test('a receiver that reported no position says so instead of adding a blank row', () => {
    const p = page();
    open_panel(p, 'gps=0');
    const rows = p.tdoa.panel.rows;
    assert.strictEqual(rows.length, 1);
    assert.ok(rows[0].error, 'the row was accepted without a position');
    assert.match(rows[0].error, /position/);
    assert.ok(/position/.test(p.tdoa.note), p.tdoa.note);
});

test('re-opening the panel keeps the measurement and does not refetch', () => {
    const p = page();
    open_panel(p, 'lat=47 lon=8 gps=9');
    p.tdoa.report = { ok: true, lat: 47.2, lon: 8.3, stations: 3 };
    p.__msg('EXT ready');
    assert.strictEqual(p.__log.js_load.length, 1, 'the modules were fetched twice');
    assert.deepStrictEqual(p.tdoa.report, { ok: true, lat: 47.2, lon: 8.3, stations: 3 });
});

// ---- the operator's rows ----

test('an added row is kept, and a bad row says which part is wrong', () => {
    const p = page();
    open_panel(p, 'lat=47 lon=8 gps=9');
    p.__set('tdoa.input.origin', 'http://other.local:8073');
    p.__set('tdoa.input.khz', '14200');
    p.__set('tdoa.input.lat', '47.9');
    p.__set('tdoa.input.lon', '8.4');
    p.__set('tdoa.input.name', 'Hillcrest');
    p.tdoa_add_station_cb();
    assert.strictEqual(p.tdoa.panel.rows.length, 2);
    assert.strictEqual(p.__field('tdoa.input.origin'), '', 'a good row left the fields to retype');
    assert.strictEqual(p.tdoa.note, '');

    p.__set('tdoa.input.origin', 'ftp://other.local:8073');
    p.__set('tdoa.input.lat', '47.9');
    p.__set('tdoa.input.lon', '8.4');
    p.tdoa_add_station_cb();
    assert.strictEqual(p.tdoa.panel.rows.length, 3, 'a rejected row was dropped instead of shown');
    assert.ok(/ftp:\/\/other.local:8073/.test(p.tdoa.note), p.tdoa.note);
    assert.strictEqual(p.__field('tdoa.input.lat'), '47.9', 'a rejected row cleared what was typed');
});

test('this receiver cannot be listed twice', () => {
    const p = page();
    open_panel(p, 'lat=47 lon=8 gps=9');
    p.tdoa_add_local_cb();
    const rows = p.tdoa.panel.rows;
    assert.strictEqual(rows.length, 2);
    assert.ok(/already in the list/.test(rows[1].error), rows[1].error);
    assert.match(p.tdoa.note, /already in the list/);
});

test('the cost in other people\'s channels is said before any of them is opened', () => {
    const p = page();
    open_panel(p, 'lat=47 lon=8 gps=9');
    assert.match(p.tdoa_cost_html(0, 4), /a station list of at least three/);
    assert.match(p.tdoa_cost_html(1, 4), /opens 1 sound stream/);
    const cost = p.tdoa_cost_html(3, 4);
    assert.match(cost, /opens 3 sound streams/);
    assert.match(cost, /this one included/);
    assert.ok(cost.includes(String(p.tdoa.collect_s)), 'the length of the hold is not in the cost');
});

// ---- starting, stopping, closing ----

// The server half of the description (extensions/TDoA/tdoa.cpp) is a snapshot of
// this receiver's own fix, and the panel has to say which of the positions in a
// measurement came from it. An operator comparing a fix against a mistyped
// coordinate needs to know which coordinate was typed.
test('the panel says where the local position came from', () => {
    const with_fix = page();
    open_panel(with_fix, 'lat=47.123 lon=8.456 gps=9');
    assert.match(with_fix.tdoa_local_gps_html(), /position from its own GPS fix, 9 satellites/);

    const one_sat = page();
    open_panel(one_sat, 'lat=47.123 lon=8.456 gps=1');
    const one = one_sat.tdoa_local_gps_html();
    assert.ok(one.includes('1 satellite') && !one.includes('1 satellites'), one);

    const no_count = page();
    open_panel(no_count, 'lat=47.123 lon=8.456');
    assert.match(no_count.tdoa_local_gps_html(), /satellite count not reported/);

    // no fix: the server sends no lat/lon at all, and the panel must not invent one
    const no_fix = page();
    open_panel(no_fix, 'gps=0');
    assert.match(no_fix.tdoa_local_gps_html(), /has not resolved a position/);
    // and it is in the controls the page was shown, not just in a helper
    const shown = with_fix.__log.panel_shown[0].controls;
    assert.ok(shown.includes('position from its own GPS fix, 9 satellites'), shown.slice(0, 400));
});

test('Start is refused while the list is short, and nothing is opened', () => {
    const p = page();
    open_panel(p, 'lat=47 lon=8 gps=9');
    let started = 0;
    p.tdoa.panel.start = () => { started++; return Promise.resolve({ ok: true }); };
    p.tdoa_start_cb();
    assert.strictEqual(started, 0);
    assert.strictEqual(p.tdoa.running, false);
    assert.match(p.tdoa.note, /at least 3 receivers/);
    assert.strictEqual(p.tdoa.report, null);
});

test('a second click on Start cannot spend the channels twice', () => {
    const p = page();
    open_panel(p, 'lat=47 lon=8 gps=9');
    let started = 0, stops = 0;
    p.tdoa.panel.start = () => { started++; return new Promise(() => {}); };
    p.tdoa.panel.stop = () => { stops++; };
    p.tdoa.panel.can_start = () => null;
    p.tdoa.panel.valid = () => [1, 2, 3];
    p.tdoa_start_cb();
    p.tdoa_start_cb();
    assert.strictEqual(p.tdoa.running, true);
    assert.strictEqual(started, 1, 'a double click opened a second set of channels');
    p.tdoa_stop_cb();
    assert.strictEqual(stops, 1);
    p.tdoa.running = false;
    p.tdoa_stop_cb();
    assert.strictEqual(stops, 1, 'stop while not running reached the sockets again');
    p.tdoa_progress_stop();
});

// A collection the operator stopped produces the same kind of numbers as one that
// finished -- same fix, same error bars, fewer samples -- so the note line is the
// only thing on the page that tells them apart. It has to appear when Stop is
// pressed, not when the last socket closes, and the report that arrives afterwards
// has to keep saying it even when its answer came back ok.
test('a run the operator stopped says so on the page, and keeps saying it', async () => {
    const p = page();
    open_panel(p, 'lat=47 lon=8 gps=9');
    p.tdoa.panel.can_start = () => null;
    p.tdoa.panel.valid = () => [1, 2, 3];
    let finish;
    p.tdoa.panel.start = () => new Promise(res => { finish = res; });
    p.tdoa.panel.stop = () => {};

    p.tdoa_start_cb();
    assert.strictEqual(p.tdoa.running, true);
    assert.ok(p.tdoa.progress_timer, 'the run has a progress timer for the page to stop');

    p.tdoa_stop_cb();
    assert.strictEqual(p.tdoa.progress_timer, null, 'the spinner kept spinning after Stop');
    assert.match(p.tdoa.note, /stopped/, 'the stop was not written down until the sockets closed');
    assert.match(p.__html('id-tdoa-note'), /stopped/, 'the note was set without being rendered');

    // the run resolves with a usable position, which is the case that looks finished
    finish({ ok: true, stage: 'done', reason: '', notes: ['stopped by the operator'], stations: [], fix: null });
    await new Promise(res => setImmediate(res));
    assert.strictEqual(p.tdoa.running, false);
    assert.match(p.tdoa.note, /stopped by the operator/, p.tdoa.note);
    assert.match(p.__html('id-tdoa-note'), /stopped by the operator/);
});

test('closing the panel closes the streams it opened on other receivers', () => {
    const p = page();
    open_panel(p, 'lat=47 lon=8 gps=9');
    let stops = 0;
    p.tdoa.panel.stop = () => { stops++; };
    p.tdoa.running = true;
    p.tdoa_hide_cb();
    assert.strictEqual(stops, 1);
    assert.strictEqual(p.tdoa.running, false);
    assert.match(p.tdoa.note, /closed/);

    // and the hide callback is the one handed to the panel, by the name the page resolves
    assert.strictEqual(p.__log.panel_shown[0].hide_cb, 'tdoa_hide_cb');
    assert.strictEqual(typeof p.tdoa_hide_cb, 'function');
});

test('Clear removes the report but leaves the station list alone', () => {
    const p = page();
    open_panel(p, 'lat=47 lon=8 gps=9');
    p.tdoa.report = { ok: false, stage: 'group', reason: 'sample rates differ' };
    const rows = p.tdoa.panel.rows.length;
    p.tdoa_clear_cb();
    assert.strictEqual(p.tdoa.report, null);
    assert.strictEqual(p.tdoa.panel.rows.length, rows);
});

// ---- what a report looks like ----

test('text from a stranger\'s receiver never reaches the page unescaped', () => {
    const p = page();
    const html = p.tdoa_stations_html([{
        name: '<img src=x onerror=alert(1)>', origin: 'http://a:8073', state: 'refused',
        reason: 'tdoa_ch says <script>alert(1)</script>', seconds: 3.5, packets: 10,
        seq_lost: 0, retunes: 0, evicted: 0, bad: 0, rate: 12000
    }]);
    assert.ok(!/<img|<script/.test(html), html);
    assert.ok(/&lt;img/.test(html) && /&lt;script/.test(html), html);
    // the state and the reason are still readable, escaping is not redaction
    assert.ok(/refused/.test(html) && /tdoa_ch says/.test(html), html);
});

test('a typed-in name in the rows is escaped the same way', () => {
    const p = page();
    const html = p.tdoa_rows_html([{ id: 1, origin: 'http://a:8073', freq_khz: 7750, lat: 47, lon: 8,
                                     error: 'bad "lat" <value>' }]);
    assert.ok(!/<value/.test(html), html);
    assert.ok(/&quot;lat&quot;/.test(html) && /&lt;value&gt;/.test(html), html);
});

// isFinite() coerces: isFinite(null) and isFinite('') are true because both turn
// into 0. Every position in a TDoA measurement is either typed by an operator or
// omitted, so an omitted one read as 0.0 is a station in the Gulf of Guinea that
// drags the fit toward it while looking like data.
test('a missing value is never read as 0.0', () => {
    const p = page();
    for (const missing of [null, undefined, '', NaN, 'nonsense', []])
        assert.ok(!p.tdoa_is_num(missing), String(missing));
    assert.ok(p.tdoa_is_num(0), '0 is a coordinate, not a missing value');
    assert.ok(p.tdoa_is_num(-47.5));

    open_panel(p, 'gps=0');
    const row = p.tdoa.panel.rows[0];
    assert.notStrictEqual(row.lat, 0, JSON.stringify(row));
    assert.match(row.error, /position/);
});

test('a number that was never measured is not shown as zero', () => {
    const p = page();
    for (const missing of [null, undefined, NaN, 'nonsense'])
        assert.match(p.tdoa_num(missing, 2), /not measured/, String(missing));
    assert.strictEqual(p.tdoa_num(1234.5678, 2), '1234.57');
    assert.match(p.tdoa_int(undefined), /^-$/);
});

// ---- the admin configuration ----

// web/admin.html loads this file like any other extension's and calls
// TDoA_config_html(). Two ways that can be wrong without anything visibly
// breaking: the config path can name a key the server never reads, and the
// namespace can stop matching the one the extension menu checks for
// "<name>.enable". Both are checked here.
test('the admin page gets a TDoA section whose keys the server reads', () => {
    const p = page();
    p.TDoA_config_html();
    assert.strictEqual(p.__log.config.length, 1, JSON.stringify(p.__log.config));
    const c = p.__log.config[0];

    // ext_config_html()'s "User enabled?" switch stores <prefix>.enable, and the
    // menu disables an extension for non-local users by looking up
    // <ext_name.toLowerCase()>.enable -- so the prefix has to be 'tdoa'.
    assert.strictEqual(c.prefix, 'tdoa', c.prefix);
    assert.strictEqual(c.nav, 'TDoA', c.nav);
    // ext_config_html() names the section after the extension object, and that name
    // is what the server matches "SET ext_switch_to_client=" against: read it out
    // of the C++ initializer rather than trusting the client's copy of it
    const cpp = fs.readFileSync(path.join(__dirname, '../extensions/TDoA/tdoa.cpp'), 'utf8');
    const registered = (cpp.match(/ext_t\s+\w+\s*=\s*\{\s*"([^"]+)"/) || [])[1];
    assert.ok(registered, 'no ext_t initializer found in extensions/TDoA/tdoa.cpp');
    assert.strictEqual(p.tdoa.ext_name, registered, 'TDoA.js ext_name vs tdoa.cpp');
    assert.strictEqual(c.ext_name, registered, c.ext_name);

    // the cap is read by the server as cfg_int("tdoa_nchans")
    assert.ok(/path="tdoa_nchans"/.test(c.s), c.s);
});

test('the channel cap offers every channel and "none", and clamps a stale value', () => {
    const never = page();
    never.TDoA_config_html();
    const sel = never.__log.config[0].s;
    // -1 means "never set", which is all channels, not zero channels
    assert.ok(/path="tdoa_nchans" val="4"/.test(sel), sel);
    assert.ok(/<option value="0">none<\/option>/.test(sel), sel);
    for (let i = 1; i <= 4; i++)
        assert.ok(sel.includes('<option value="' + i + '">' + i + '</option>'), sel);
    assert.ok(!sel.includes('value="5"'), sel);

    // a card configured under a larger rx_chans keeps its value in the config but
    // must not offer a number this receiver cannot give
    const stale = page({ tdoa_nchans: 9 });
    stale.TDoA_config_html();
    assert.ok(/path="tdoa_nchans" val="4"/.test(stale.__log.config[0].s),
        stale.__log.config[0].s);

    const off = page({ tdoa_nchans: 0 });
    off.TDoA_config_html();
    assert.ok(/path="tdoa_nchans" val="0"/.test(off.__log.config[0].s), off.__log.config[0].s);
});

test('the configuration says what a sampled channel costs and what to look for', () => {
    const p = page();
    p.TDoA_config_html();
    const s = p.__log.config[0].s;

    // an owner has to be able to recognise the connections in their own user list
    assert.ok(s.includes('TDoA-panel') && s.includes('TDoA_service'), s);
    // ...and know that the streams hold channels
    assert.match(s, /sound stream|channel/);
    // and where to find out whether this receiver can be sampled at all
    assert.match(s, /GPS/);

    // there is no service to point at: the old client's server-URL field must not
    // come back as a setting an operator can change for no effect
    assert.ok(!/tdoa\.server/i.test(s), s);
    assert.ok(!/http:\/\//.test(s), s);
});

test('a fit carries its error bars, and a refused fit carries its reason', () => {
    const p = page();
    const refused = p.tdoa_fix_html({ ok: false, stage: 'group', reason: 'sample rates differ', pairs: [] });
    assert.match(refused, /no position: group -- sample rates differ/);

    const fit = p.tdoa_fix_html({
        ok: true, lat: 47.12345, lon: 8.98765, stations: 3, used: 3, windows: 41,
        chi2_ndf: 1.8, ndf: 4, degenerate: true, ambiguous: false, notes: ['station X position typed'],
        receivers: [{ name: 'A' }, { name: 'B' }], distance_km: [12.5],
        residual_ns: [40.2, -17.8, NaN], pairs: []
    });
    assert.match(fit, /47\.12345, 8\.98765/);
    assert.match(fit, /chi2\/ndf 1\.80 over 4 degrees of freedom/);
    assert.match(fit, /degenerate geometry/);
    assert.match(fit, /station X position typed/);
    assert.match(fit, /not measured/, 'a missing residual must not read as zero');
    assert.ok(!/no reason to doubt/.test(fit), 'a flagged fit was reported as clean');
});

test('a pair that was left out of the fit says why', () => {
    const p = page();
    const html = p.tdoa_pairs_html([
        { name: 'A-B', usable: true, why: null, windows: 12, used: 11, mean_s: -6.1e-6, spread_s: 2e-7, ambiguous: true, note: '' },
        { name: 'A-C', usable: false, why: 'station C produced no samples', windows: 0, used: 0,
          mean_s: NaN, spread_s: NaN, ambiguous: false, note: 'silent' }
    ]);
    assert.match(html, /two populations/);
    assert.match(html, /station C produced no samples/);
    assert.match(html, /-0\.0061 ms/);
    assert.match(html, /0\.200 µs/);
    assert.match(html, /not measured/);
});

test('the report and the rows are written into the panel, not returned to a console', () => {
    const p = page();
    open_panel(p, 'lat=47 lon=8 gps=9');
    // the shape p.report() returns (tdoa_panel.js): fix, stations, span
    p.tdoa.report = {
        ok: false, stage: 'fix', reason: 'no lag windows',
        fix: { ok: false, stage: 'pair', reason: 'no lag windows', lat: NaN, lon: NaN, pairs: [] },
        stations: [{ name: 'bench.local', origin: 'http://bench.local:8073', state: 'streaming',
                     reason: null, seconds: 30, packets: 300, seq_lost: 0, retunes: 0,
                     evicted: 0, bad: 0, rate: 12000 }],
        span: { overlap_s: 28.4 }
    };
    p.tdoa_render();
    const body = p.__html('id-tdoa-data-body');
    assert.match(body, /no lag windows/);
    assert.match(body, /28\.40 s/);
    assert.match(body, /bench\.local/);
    assert.match(p.__html('id-tdoa-rows-body'), /bench\.local:8073/);
    assert.match(p.__html('id-tdoa-cost'), /opens 1 sound stream/);
});

(async () => {
    let failed = 0;
    for (const [name, fn] of cases) {
        try {
            await fn();
            console.log(`ok   ${name}`);
        } catch (ex) {
            failed++;
            console.log(`FAIL ${name}\n     ${ex.message}`);
        }
    }
    console.log(`\n${failed ? 'FAILED' : 'all'} ${cases.length} TDoA panel-page cases ${failed ? 'with ' + failed + ' failures' : 'passed'}`);
    process.exit(failed ? 1 : 0);
})();
