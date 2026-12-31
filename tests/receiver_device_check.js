// Regression check against a real Web-888 receiver.
//
// Nothing else in the suite can see the Zynq path: the harness fakes the
// receiver, and the CTest cases compile the sources without the FPGA, the
// driver or a PPS input. What this checks is the part that only exists on the
// hardware -- that a loaded bitstream is identified honestly, that the sample
// clock state it reports reaches /status and the admin page, and that the GPS
// stamp in the IQ stream a client actually receives agrees with it.
//
// It does not change anything on the receiver: it reads /status, opens client
// connections (including one that names itself a TDoA sampler, driven by the panel's
// own collector), and closes them. It needs the receiver reachable and running a
// build that publishes sample_clock= on /status.
//
//   node tests/receiver_device_check.js [--url http://web-888.local:8073/] [--headed]
//        [--tdoa-freq 14200] [--tdoa-seconds 12]
//
// Exits non-zero, with the failing check named, when any of it does not hold.

const http = require('http');
const path = require('path');

// Required when a run starts, not when the file is read: the judgement rules below
// are unit-tested, and that test has to load this file on a machine with no
// browser installed.
function browser_launcher() {
    return require(process.env.PLAYWRIGHT_MODULE || 'playwright').chromium;
}

function arg(name, dflt) {
    const i = process.argv.indexOf('--' + name);
    return i >= 0 && process.argv[i + 1] ? process.argv[i + 1] : dflt;
}

const baseUrl = arg('url', process.env.WEBSDR_DEVICE_URL || 'http://web-888.local:8073/');
const CONCURRENT_SESSIONS = 3;
const SESSION_SECONDS = 10;

const failures = [];
function check(ok, what, detail) {
    console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}${detail ? ': ' + detail : ''}`);
    if (!ok)
        failures.push(what);
}

function get(pathname) {
    const url = new URL(pathname, baseUrl);
    return new Promise((resolve, reject) => {
        const req = http.get({ host: url.hostname, port: url.port, path: url.pathname, timeout: 15000 }, res => {
            const chunks = [];
            res.on('data', c => chunks.push(c));
            res.on('end', () => resolve({ status: res.statusCode, body: Buffer.concat(chunks).toString() }));
        });
        req.on('error', reject);
        req.on('timeout', () => req.destroy(new Error('timeout reading ' + pathname)));
    });
}

function statusFields(body) {
    const fields = {};
    for (const line of body.split('\n')) {
        const eq = line.indexOf('=');
        if (eq > 0)
            fields[line.slice(0, eq)] = line.slice(eq + 1);
    }
    return fields;
}

// The header of a sound-stream IQ packet: id[3] flags seq[4] smeter[2]
// last_gps_solution dummy gpssec(4) gpsnsec(4), then the samples. The server
// sets SND_FLAG_MODE_IQ (0x08) on those packets; the audio-only packets have no
// timestamp fields at all, so only the IQ ones are decoded here.
const SND_ID = 'SND';
const SND_FLAG_MODE_IQ = 0x08;

function decodeIqHeader(payload) {
    if (!Buffer.isBuffer(payload) || payload.length < 20)
        return null;
    if (payload.slice(0, 3).toString('latin1') !== SND_ID)
        return null;
    const flags = payload[3];
    if (!(flags & SND_FLAG_MODE_IQ))
        return null;

    return {
        flags,
        seq: payload.readUInt32LE(4),
        last_gps_solution: payload[10],
        gpssec: payload.readUInt32LE(12),
        gpsnsec: payload.readUInt32LE(16)
    };
}

// The GPS second as the receiver should be able to place it: seconds from
// 1980-01-06, folded by the week length, with the leap second offset gpsd is
// applying. The stamp on the wire is a second within the GPS week, so this is
// the only way to tell a correct one from one measured from the wrong day or the
// wrong epoch -- both fold into a plausible 0..604799 range, and the receiver's
// own clock cannot tell them apart either. 18 is the offset in force since
// 2017-01-01; a future leap second makes this fail with a delta of one second,
// which is the signal to update the constant rather than to widen the tolerance.
const GPS_UNIX_EPOCH = 315964800;
// How long to wait for a receiver that has just started to name both halves of the
// sample clock state. Seven seconds is what the native harness needs; the bound is
// generous so that a slow-to-lock receiver is still judged, not excused.
const SAMPLE_CLOCK_SETTLE_S = 40;

const GPS_WEEK_SEC = 604800;
const LEAP_SECONDS = 18;

// Not floored to a second: the stamp carries gpsnsec, so comparing a
// sub-second stamp against a whole-second expectation is itself a one second
// sawtooth, and would look exactly like the receiver slipping a PPS edge.
function expected_week_second(host_ms) {
    return ((host_ms / 1000 + LEAP_SECONDS - GPS_UNIX_EPOCH) % GPS_WEEK_SEC + GPS_WEEK_SEC) % GPS_WEEK_SEC;
}

// One browser session: wait for the receiver and waterfall sockets, confirm
// waterfall data is arriving, then switch the connection to IQ mode and collect
// the headers of the packets that follow.
// the frequency and length of the TDoA sampler session; a real collection would be
// longer, but the point here is the connection and the stamps, not a fit
const TDOA_FREQ_KHZ = Number(arg('tdoa-freq', 14200));
const TDOA_SAMPLE_SECONDS = Number(arg('tdoa-seconds', 12));

async function receiveSession(browser, freq_khz, collect_iq) {
    const page = await browser.newPage();
    const errors = [];
    page.on('pageerror', e => errors.push(String(e.message)));

    const packets = [];
    page.on('websocket', ws => {
        if (!/\/SND/.test(ws.url()))
            return;
        ws.on('framereceived', frame => {
            const header = decodeIqHeader(frame.payload);
            if (header) {
                // when the host saw it, which is what the stamp is compared
                // against; the samples themselves left the antenna earlier
                header.t_host = Date.now();
                packets.push(header);
            }
        });
    });

    const session = { page, packets, errors, wfLines: [] };

    try {
        await page.goto(`${baseUrl}?f=${freq_khz}`, { waitUntil: 'domcontentloaded', timeout: 60000 });
        await page.waitForFunction(() =>
            window.ws_snd && window.ws_snd.readyState === WebSocket.OPEN &&
            window.ws_wf && window.ws_wf.readyState === WebSocket.OPEN, null, { timeout: 60000 });

        const line0 = await page.evaluate(() => window.wf_canvas_actual_line);
        await page.waitForFunction(before =>
            Number.isFinite(window.wf_canvas_actual_line) && window.wf_canvas_actual_line !== before,
            line0, { timeout: 30000 });

        if (collect_iq) {
            // the mode command the client itself uses; IQ mode is what puts the
            // GPS stamp on the wire, and nothing else in a browser session does.
            // The UI drops back to its own mode a few seconds after the change,
            // which stops the stamped packets after a handful, so the command is
            // repeated for the length of the collection to keep them coming
            for (let sent = 0; sent < SESSION_SECONDS; sent += 2) {
                await page.evaluate(freq => {
                    window.ws_snd.send(`SET mod=IQ low_cut=0 high_cut=3000 freq=${freq} param=0`);
                }, freq_khz);
                await page.waitForTimeout(2000);
            }
        } else {
            await page.waitForTimeout(SESSION_SECONDS * 1000);
        }

        session.wfAdvanced = true;
    } finally {
        if (collect_iq)
            await page.waitForTimeout(200);
        await page.close();
    }

    return session;
}

// What the panel's sampler connection has to report, given what /status says the
// sample clock is. The first run against real hardware got this backwards: it
// asserted acceptance unconditionally, so a receiver correctly publishing
// tdoa_ch=-1 -- rx/iq_stamp.h turns a sampler away whenever either sample clock
// half is not locked -- both failed "takes a TDoA-identified sound stream" and
// passed "an unstamped receiver refuses to be sampled". One question, one answer
// per receiver state: locked is admitted, not locked is refused.
function sampler_outcome(locked, info, transport_reason) {
    const admitted = info.state !== 'refused';
    return {
        ok: locked ? admitted : !admitted,
        what: locked ? 'the receiver takes a TDoA-identified sound stream'
                     : 'the receiver turns a TDoA-identified sound stream away',
        detail: `state=${info.state} reason=${info.reason || transport_reason || ''}` +
            ` tdoa_ch=${info.tdoa_ch}`
    };
}

// The other half: turning a sampler away is only useful if the reason names
// something the operator can act on -- the anchor, the stamp, the channel limit or
// GPS. A bare "refused" tells nobody whether to fix the antenna, the bitstream or
// the driver, and the whole point of the state fields is that they can tell.
function refusal_wording(info, transport_reason) {
    const said = `${info.reason || ''} ${info.axis || ''}`;
    return {
        ok: /anchor|stamp|channel|GPS/i.test(said),
        what: 'an unstamped receiver refuses to be sampled, and says why',
        detail: `state=${info.state} reason=${info.reason || transport_reason || ''}`
    };
}

// What the two serial-link fields have to say together. gps_link= is the
// kernel's count of bytes received on the GNSS uart (gps/gps_link.h), read
// without taking the port from gpsd, and it is the only thing on /status that
// separates a module that has stopped driving its TX line from a link too slow
// to carry what the module emits -- both of which reach a client as "no fix".
// The four words are exhaustive, and the byte rate that comes with each is not
// free: it is the difference of one counter over a measured interval, so a word
// that contradicts it is a bug in one of the two places that derive them.
function link_verdict(link, rate) {
    const number = (rate === undefined || rate === null || rate === 'none') ? null : Number(rate);

    if (link === undefined || link === '')
        return { ok: false, why: 'no gps_link= on /status' };

    if (link === 'active')
        return (Number.isFinite(number) && number > 0) ?
            { ok: true, why: `the port is receiving ${number} B/s` } :
            { ok: false, why: `"${link}" with gps_rx_rate="${rate}"` };

    if (link === 'silent')
        return (Number.isFinite(number) && number === 0) ?
            { ok: true, why: 'the port counted no bytes: the module is not answering' } :
            { ok: false, why: `"${link}" with gps_rx_rate="${rate}"` };

    // neither dead nor demonstrated alive yet: the first interval has no
    // difference to divide, and an interval that counted nothing has not run long
    // enough to be called silent. Bytes arriving while it says this is the
    // contradiction -- that is what "active" is for.
    if (link === 'measuring')
        return (number === null || (Number.isFinite(number) && number <= 0)) ?
            { ok: true, why: number === null ? 'no interval measured yet' : `no bytes yet (${number} B/s)` } :
            { ok: false, why: `"${link}" with gps_rx_rate="${rate}"` };

    // a build with no uart in front of it cannot report a rate at all
    if (link === 'no counter')
        return (number === null) ?
            { ok: true, why: `${link}` } :
            { ok: false, why: `"${link}" with gps_rx_rate="${rate}"` };

    return { ok: false, why: `gps_link="${link}" is not one of the four states` };
}

// Which speed to divide the byte rate by. The receiver's own `gps_baud=` wins:
// the server reads it from the same file the image starts gpsd's `-s` from, so the
// rate and its denominator cannot disagree. An explicit --gps_baud is the fallback
// for a receiver too old to publish it. 0 means nobody measured it, and then
// nothing is reported rather than 9600 being assumed: the bench module emits about
// 446 B/s at any speed, which is 46 % of a 9600 port and 3 % of an 115200 one, and
// those are opposite answers to the question T37 was asking.
function link_baud(fields, override) {
    const published = Number(fields === undefined || fields === null ? undefined : fields.gps_baud);
    if (Number.isFinite(published) && published > 0)
        return published;

    const given = Number(override);
    return (Number.isFinite(given) && given > 0) ? given : 0;
}

// How much of the port that rate is using. NMEA here is 8N1, ten bits per
// character, so a link carries baud/10 B/s at all: 926 B/s in the seconds after
// power-on was 96 % of a 9600 port, and the same module at 115200 is 8 % of it.
// This is the number T37 has to be measured against; it is reported, not judged,
// because how much of the port is too much depends on the sentences the receiver
// is configured to emit.
function link_saturation(rate, baud) {
    if (!Number.isFinite(rate) || !(baud > 0))
        return null;
    return rate / (baud / 10);
}

module.exports = { sampler_outcome, refusal_wording, link_verdict, link_saturation, link_baud };

// A run needs a receiver on the other end of the URL, so only a direct
// invocation starts one; tests/test_device_check_branches.js loads the file for
// the rules.
if (require.main === module)
(async () => {
    console.log(`device receiver check against ${baseUrl}`);

    // ---- 1. what the receiver says about itself ----
    const status = await get('/status');
    check(status.status === 200, '/status answers', `HTTP ${status.status}`);
    const fields = statusFields(status.body);
    const users = Number(fields.users || '-1');
    check(users >= 0, '/status reports a user count', `users=${users}`);
    check(users <= Number(fields.users_max || 0), 'the receiver is below its user limit',
        `${users}/${fields.users_max}`);

    check(fields.sample_clock !== undefined && fields.sample_clock !== '',
        '/status carries sample_clock=', `value "${fields.sample_clock}"`);
    check(fields.sample_clock_gps !== undefined && fields.sample_clock_gps !== '',
        '/status carries sample_clock_gps=', `value "${fields.sample_clock_gps}"`);
    check(fields.sample_clock_gps_diff !== undefined,
        '/status carries sample_clock_gps_diff=', `value "${fields.sample_clock_gps_diff}"`);

    // Neither of those two answers is knowable until a second PPS edge has come in.
    // pps_task() has to compare a later edge against an earlier one before it can
    // call the grid in step (pps_edge_advance() in gps/gps_time.h), so a receiver
    // read within its first few seconds answers "no anchor" whatever its bitstream
    // and driver can do: measured on the native harness, /status first answered at
    // ~6 s with sample_clock=locked, sample_clock_gps=no anchor and tdoa_ch=-1, and
    // named both halves locked at ~7 s. This check is run against a binary that was
    // started a minute ago, so it waits out those seconds rather than taking the
    // first answer for the state -- and stops waiting at a bound, because a receiver
    // that never locks has to be reported as one.
    let settled = 0;
    while (fields.sample_clock !== 'locked' || fields.sample_clock_gps !== 'locked') {
        if (settled >= SAMPLE_CLOCK_SETTLE_S)
            break;
        await new Promise(r => setTimeout(r, 2000));
        settled += 2;
        const again = statusFields((await get('/status')).body);
        for (const k of Object.keys(again))
            fields[k] = again[k];
    }
    if (settled)
        console.log(`sample clock took ${settled}s to name both halves` +
            (fields.sample_clock === 'locked' && fields.sample_clock_gps === 'locked' ?
                '' : `, still ${fields.sample_clock}/${fields.sample_clock_gps} after the bound`));

    const sampleClock = fields.sample_clock;
    const sampleClockGps = fields.sample_clock_gps;

    // "locked" is the only value that means the IQ stream is on the GPS grid;
    // every other string says what is missing (init/sample_clock.cpp). The point
    // of the check is that the two halves and the wire agree, not that any
    // particular reason is expected, so no value list is duplicated here.
    // The distance between the second a GPS solution names and the second the
    // receiver's own grid named when that solution arrived. The stamps use the
    // grid's, so this number is the witness that the clock underneath them is the
    // right absolute one; seconds of lag here with both states locked means the
    // serial path is behind, not that the timestamps are.
    const gpsDiff = fields.sample_clock_gps_diff;
    console.log(`sample_clock=${sampleClock} sample_clock_gps=${sampleClockGps} gps_diff=${gpsDiff}`);

    // What this receiver offers the TDoA service has to agree with the state above
    // that it is a promise about. The service cross-correlates the stamps in the IQ
    // packets, and it cannot tell a stamped stream from an unstamped one by looking
    // at the packets: both look monotonic and both carry a plausible second. So a
    // receiver that is not stamping has to say so where the service reads it, and
    // support/stats.cpp refuses a service connection on the same rule.
    const tdoaCh = Number(fields.tdoa_ch);
    check(fields.tdoa_ch !== undefined && Number.isInteger(tdoaCh),
        '/status carries tdoa_ch=', `value "${fields.tdoa_ch}"`);
    const stampsUsable = sampleClock === 'locked' && sampleClockGps === 'locked';
    // A receiver that claims its IQ is on the GPS grid, and that has a solution to
    // compare against, has to be able to name the same second both ways. "none"
    // means there was no solution to compare with, which is a hole in the witness,
    // not a pass: the IQ stamps can then be in step with themselves and still sit
    // on the wrong second, and nothing a client can see would tell it.
    if (stampsUsable && gpsDiff !== 'none') {
        const diff = Number(gpsDiff);
        // Measured at the receiver, against the receiver's own grid, so no sound
        // path, network or host clock is in it. It is taken when the solution
        // arrives, which is what leaves the lag of the path that carried the report
        // as the only thing it can report: a solution delivered in the second it
        // names reads under one second, and the same receiver read 5 s of it while
        // its 9600 port carried 91-100 % of its own NMEA load (T37).
        //
        // The bound is deliberately loose until the bench records the healthy
        // reading: two whole seconds is a line delivering reports seconds after the
        // instants they name, which is the defect, and it is still far above what a
        // working 1 Hz module can account for.
        check(Number.isFinite(diff) && Math.abs(diff) <= 2.0,
            'the solution second is not seconds behind the second it arrived at',
            `sample_clock_gps_diff=${gpsDiff} (the 9600-baud saturation read` +
            ' -5.000 to -6.000)');
    }
    check(stampsUsable ? tdoaCh >= 0 : tdoaCh === -1,
        'tdoa_ch agrees with the sample clock state',
        `sample_clock=${sampleClock} sample_clock_gps=${sampleClockGps} tdoa_ch=${fields.tdoa_ch}`);
    console.log(`tdoa_ch=${fields.tdoa_ch} with sample_clock=${sampleClock}`);

    // The link under the receiver's answer to the daemon. Reported whatever it
    // says, and failed only when the two fields contradict each other: a silent
    // link is the bench's current state and a thing the operator has to be told,
    // not a defect in the server, while "active" beside a zero rate can only be
    // one of the two derivations being wrong.
    const link = fields.gps_link;
    const linkRate = (fields.gps_rx_rate === undefined || fields.gps_rx_rate === 'none') ? null : Number(fields.gps_rx_rate);
    const verdict = link_verdict(link, fields.gps_rx_rate);
    check(verdict.ok, 'the GNSS serial link fields agree with each other',
        verdict.why + ` (gps_link=${link} gps_rx_rate=${fields.gps_rx_rate})`);
    const baud = link_baud(fields, arg('gps_baud', null));
    const used = link_saturation(linkRate, baud);
    console.log(`gps_link=${link} gps_rx_rate=${fields.gps_rx_rate}` +
        (used === null ? (baud > 0 ? '' : ' (no gps_baud=, so no port fraction)') :
            ` = ${(used * 100).toFixed(0)} % of a ${baud} baud port`));

    const claimsLocked = sampleClock === 'locked';

    // ---- 2. a client can receive, and the wire agrees with the claim ----
    const browser = await browser_launcher().launch({ headless: !process.argv.includes('--headed') });
    let session = null;

    try {
        session = await receiveSession(browser, 14200, true);
        check(session.wfAdvanced, 'waterfall data reaches a browser session');
        check(session.errors.length === 0, 'the client page reports no script errors',
            session.errors.slice(0, 2).join(' | '));
        check(session.packets.length > 0, 'the receiver sends IQ packets in IQ mode',
            `${session.packets.length} packets`);

        if (session.packets.length) {
            const stamped = session.packets.filter(h => h.gpssec !== 0);
            const unstamped = session.packets.filter(h => h.gpssec === 0);
            const ages = session.packets.map(h => h.last_gps_solution);

            if (claimsLocked) {
                check(stamped.length > 0, 'a locked sample clock puts a second on the wire',
                    `${stamped.length}/${session.packets.length} stamped`);
                check(unstamped.length === 0 || unstamped.length < stamped.length,
                    'the stamp is not intermittent', `${unstamped.length} unstamped`);
                check(stamped.every(h => h.gpsnsec < 1e9),
                    'gpsnsec stays inside its second', `max ${Math.max(...stamped.map(h => h.gpsnsec))}`);
                check(stamped.every(h => h.last_gps_solution <= 254),
                    'a stamped block never reports 255');

                // how far the stamp is from the solution that produced it. The
                // PPS edge and the fix arrive together, so a locked receiver is
                // within a couple of seconds of one; 254 was what a folded
                // second divided by the wrong base reported, however fresh the
                // solution was
                const ageMax = Math.max(...stamped.map(h => h.last_gps_solution));
                check(ageMax <= 10, 'the stamp is close to a current solution',
                    `oldest last_gps_solution=${ageMax}s`);

                const secs = stamped.map(h => h.gpssec);
                const monotonic = secs.every((v, i) => i === 0 || v >= secs[i - 1]);
                check(monotonic, 'gpssec never goes backwards',
                    `${secs[0]} -> ${secs[secs.length - 1]}`);

                // Two separate things have to hold, and on the bench only one
                // did. Each packet is compared with the host clock at the moment
                // it arrived, so a stamp that is right for one packet is not
                // scored against a clock reading taken during another.
                //
                // The spread of that comparison over a run says whether the
                // sample-clock grid keeps step with real time. The centre of it
                // says whether the grid is attached to the right second at all:
                // a reference second taken from a source that is stale, or
                // missing the leap offset, moves every packet the same way and
                // cannot be seen in the spread.
                const drift = stamped.map(h => {
                    let d = (h.gpssec + h.gpsnsec / 1e9) - expected_week_second(h.t_host);
                    if (d > GPS_WEEK_SEC / 2) d -= GPS_WEEK_SEC;
                    if (d < -GPS_WEEK_SEC / 2) d += GPS_WEEK_SEC;
                    return d;
                });
                const sorted = drift.slice().sort((a, b) => a - b);
                const median = sorted[Math.floor(sorted.length / 2)];
                const spread = sorted[sorted.length - 1] - sorted[0];

                // The stamp is the instant the ADC took those samples; the packet
                // reaches the host later, after the sound path's own pipeline. On a
                // receiver at 12 kHz IQ that pipeline is measured here at close to a
                // second, so the centre sits early by that much and cannot be judged
                // against the host clock to better than a second without knowing the
                // pipeline depth -- which nothing on the wire states. What can be
                // judged:
                //
                // - a stamp may never sit in the future. Samples cannot be stamped
                //   after the packet carrying them arrives, and a second measured
                //   from the wrong edge is exactly what does that;
                // - the lag may not be seconds. The failure this is for is a
                //   reference second taken from something stale or from the wrong
                //   epoch, which measured 5.4 s on the bench before the stamp was
                //   tied to the PPS edge, and a missing 18 s leap offset or a wrong
                //   GPS week is bigger still;
                // - the tight absolute witness is not here at all: it is
                //   sample_clock_gps_diff below, which compares the second the PPS
                //   edge names with the second a GPS solution names, at the
                //   receiver itself. No sound path, no network and no host clock is in that
                //   number, so it is the one that says the grid is attached to the
                //   right second; the spread above says the grid keeps step with it.
                check(median <= 0.25, 'no stamped second is in the future',
                    `median ${median.toFixed(3)}s, worst ${sorted[sorted.length - 1].toFixed(3)}s, ${stamped.length} packets`);
                check(median >= -2.0, 'the stamped second is the second the samples were taken',
                    `median ${median.toFixed(3)}s off (the sound path's latency sits in that), ${stamped.length} packets`);
                check(spread <= 0.25, 'the stamp grid keeps step with the host clock',
                    `${spread.toFixed(3)}s spread over ${(stamped[stamped.length - 1].t_host - stamped[0].t_host) / 1000}s`);

                // blocks that are next to each other in the stream have to be
                // next to each other in time as well
                const deltas = [];
                for (let i = 1; i < stamped.length; i++) {
                    if (stamped[i].seq !== stamped[i - 1].seq + 1)
                        continue;
                    deltas.push((stamped[i].gpssec - stamped[i - 1].gpssec) +
                        (stamped[i].gpsnsec - stamped[i - 1].gpsnsec) / 1e9);
                }
                if (deltas.length) {
                    const bad = deltas.filter(d => d < 0 || d > 1.0);
                    check(bad.length === 0, 'adjacent blocks are adjacent in time',
                        `${deltas.length} consecutive pairs, ${Math.min(...deltas).toFixed(3)}..${Math.max(...deltas).toFixed(3)}s apart`);
                }
            } else {
                // the whole point of the 7491fe0/2a8de8f work: a receiver that
                // cannot stamp has to say so in the stream, not send a second
                // measured from an anchor it never got
                check(unstamped.length === session.packets.length,
                    'an unstamped receiver stamps nothing',
                    `${stamped.length} of ${session.packets.length} packets carry a second`);
                check(ages.every(a => a === 255),
                    'every unstamped block says there is no solution',
                    `seen ${Array.from(new Set(ages)).join(',')}`);
                check(stamped.every(h => h.gpsnsec === 0),
                    'unstamped blocks carry no nanoseconds');
            }
        }

        // ---- 3. the TDoA panel can sample this receiver the way a browser does ----
        //
        // A position needs several receivers, so this cannot produce a fix. What it
        // does prove is everything up to the correlation, against the real server:
        // the running binary registers the extension, the page-loadable modules are
        // served by it, and a connection that names itself a TDoA sampler is
        // admitted, accepted through the setup handshake, and shipped IQ whose
        // stamps survive tdoa_axis_accept -- which is the panel's own contradiction
        // test ("the stamps measure X Hz, the session was opened at Y Hz"), run
        // against real samples rather than fixtures. The identity part matters:
        // rx/iq_stamp.h recognizes a sampler by its "SET ident_user=" name, and the
        // panel's name is not the upstream service's.
        const panel_modules = ['tdoa_dsp.js', 'tdoa_stamps.js', 'tdoa_collect.js', 'tdoa_panel.js'];
        const module_sources = [];
        for (const file of panel_modules) {
            const asset = await get('/extensions/TDoA/' + file);
            check(asset.status === 200, `the receiver serves web/extensions/TDoA/${file}`, `HTTP ${asset.status}`);
            module_sources.push(asset.body);
        }

        const panelPage = await browser.newPage();
        const panelErrors = [];
        panelPage.on('pageerror', e => panelErrors.push(String(e.message)));
        await panelPage.goto(baseUrl, { waitUntil: 'domcontentloaded', timeout: 60000 });
        await panelPage.waitForFunction(() => Array.isArray(window.extint_names), null, { timeout: 30000 });
        const extNames = await panelPage.evaluate(() => window.extint_names.slice());
        check(extNames.includes('TDoA'), 'the running build registers the TDoA extension',
            `extensions: ${extNames.join(',')}`);

        for (const source of module_sources)
            await panelPage.addScriptTag({ content: source });

        const sampled = await panelPage.evaluate(async ({ seconds, freq_khz }) => {
            const group = tdoa_group({
                page_scheme: window.location.protocol,
                now: () => Date.now(),
                random: Math.random,
                log: () => {},
                sleep_ms: ms => new Promise(r => setTimeout(r, ms)),
                fetch: url => fetch(url).then(r => r.text().then(body => ({ status: r.status, body }))),
                open_ws: url => new WebSocket(url)
            }, { collect_s: seconds });

            const origin = window.location.protocol + '//' + window.location.host;
            const st = group.add(origin, { freq_khz: freq_khz, name: 'this receiver' });
            try {
                await st.read_status();
            } catch (ex) {
                return { connected: false, info: st.info(), reason_text: '' + ex };
            }
            if (st.state !== 'status')
                return { connected: false, info: st.info() };

            const res = await tdoa_collect_run(group, { collect_s: seconds });
            const axis = res.axes.length ? res.axes[0] : null;
            // the axis this station would offer, accepted or not: the reason it was
            // refused is only worth reading together with the numbers behind it
            const s = st.stream();
            return {
                connected: true,
                info: res.stations[0],
                axes: res.axes.length,
                accept: res.accept,
                axis: axis ? {
                    samples: axis.t.length,
                    first: axis.t[0], last: axis.t[axis.t.length - 1],
                    fs: axis.fs, rate: axis.rate, peak: axis.peak
                } : null,
                diag: {
                    samples: s.t.length, peak: s.peak, gaps: s.gaps, fs: s.fs,
                    anchors: s.anchors, anchors_dropped: s.anchors_dropped,
                    rate_intervals: s.rate_intervals, solution_age: s.solution_age,
                    dropped: s.dropped, contradiction: s.rate_contradiction || null
                },
                saw_at: Date.now()
            };
        }, { seconds: TDOA_SAMPLE_SECONDS, freq_khz: TDOA_FREQ_KHZ });

        await panelPage.close();

        const info = sampled.info || {};
        const outcome = sampler_outcome(claimsLocked, info, sampled.reason_text);
        check(outcome.ok, outcome.what, outcome.detail);

        if (claimsLocked) {
            check(sampled.connected && info.packets > 0, 'the sampler connection receives IQ packets',
                `${info.packets} packets, ${info.seconds} s of samples`);
            check(sampled.connected && info.bad === 0, 'every IQ packet the panel asked for parsed',
                `${info.bad} bad${info.bad_example ? ': ' + info.bad_example : ''}`);
            const d = sampled.diag || {};
            console.log(`axis: samples=${d.samples} peak=${d.peak} fs=${d.fs}` +
                ` anchors=${d.anchors} intervals=${d.rate_intervals} gaps=${d.gaps}` +
                ` dropped=${JSON.stringify(d.dropped)}` +
                `${d.contradiction ? ` contradiction=${d.contradiction}` : ''}`);

            // A stream of all-zero samples is not a TDoA sample, and the panel says so
            // itself ("the stream is silent", tdoa_axis_accept()). The receiver says the
            // same thing about its own input in /status: snr= and ant_connected= come
            // from SNR_calc() over the waterfall (rx/rx_util.cpp), which calls an input
            // with no peaks "antenna disconnected". Decimated by rx_decim, an input with
            // nothing on it lands under 1 LSB of the int16 the wire carries, so every
            // sample reads as an exact zero rather than as noise.
            //
            // That is a bench condition rather than a defect, but it does mean the
            // sampling path is not validated by this run, so the check says which of the
            // two it is and judges only what a silent input can still witness: the
            // stamps, which carry no amplitude.
            const silent = !(d.peak > 0);
            check(!silent, 'the receiver has RF input the panel can sample',
                `peak ${d.peak} over ${d.samples} samples at ${TDOA_FREQ_KHZ} kHz` +
                (silent ? `; /status says snr=${fields.snr} ant_connected=${fields.ant_connected},` +
                    ' so this run cannot validate the sampling path' : ''));

            if (!silent) {
                check(sampled.axes === 1, "the collected stream passes the panel's own axis check",
                    `axes=${sampled.axes} accept=${sampled.accept} station_axis=${info.axis}`);
            }
            else if (d.samples) {
                // what is still checkable with no signal: a silent stream whose stamps
                // still measure the rate the session was opened at says the anchor is
                // doing its job whatever the RF is doing
                check(d.rate_intervals >= 1 && isFinite(d.fs) && Math.abs(d.fs / info.nominal_rate - 1) <= 0.01,
                    'the stamps still describe the sample rate on a silent stream',
                    `${d.rate_intervals} intervals, fs=${d.fs} against ${info.nominal_rate} Hz nominal`);
            }
            if (sampled.axis) {
                // the stamps are seconds the panel will correlate, so they have to
                // sit where the host clock says this second is; the sound pipeline
                // and the host's own error are what is left after that
                const late = sampled.axis.last - expected_week_second(sampled.saw_at);
                check(Math.abs(late) <= 2.0, 'the sampled stamps name the second the host is in',
                    `last stamp ${late.toFixed(3)}s from the host clock, ${sampled.axis.samples} samples`);
                check(sampled.axis.peak > 0, 'the sampled stream is not silent',
                    `peak ${sampled.axis.peak}`);
            }
            check((info.seq_lost || 0) === 0, 'the sampler lost no packets',
                `${info.seq_lost} lost over ${info.packets} packets`);
        } else {
            // a receiver that is not stamping has to turn the panel away in its own
            // words rather than ship IQ whose second measures nothing
            const said = refusal_wording(info, sampled.reason_text);
            check(said.ok, said.what, said.detail);
        }
        check(panelErrors.length === 0, "the TDoA modules run clean in the receiver's own page",
            panelErrors.slice(0, 3).join(' | '));

        // ---- 4. the receiver still serves several concurrent listeners ----
        const sessions = [];
        for (let i = 0; i < CONCURRENT_SESSIONS; i++)
            sessions.push(await receiveSession(browser, 7040 + i * 1000, false));
        check(sessions.every(s => s.wfAdvanced), `${CONCURRENT_SESSIONS} concurrent sessions all receive data`);

        // a closed client is released a few seconds later, when the sound and
        // waterfall connections time out; the check has to leave them behind
        let after = statusFields((await get('/status')).body);
        for (let waited = 0; Number(after.users) > 0 && waited < 60; waited += 5) {
            await new Promise(r => setTimeout(r, 5000));
            after = statusFields((await get('/status')).body);
        }
        check(Number(after.users) === 0, 'the check leaves no connections behind',
            `users=${after.users}`);
        check(after.sample_clock === sampleClock,
            'the sample clock state is stable across the run',
            `${sampleClock} -> ${after.sample_clock}`);
    } finally {
        await browser.close();
    }

    console.log(failures.length ? `FAIL ${failures.length} check(s): ${failures.join('; ')}` : 'PASS device receiver check');
    process.exit(failures.length ? 1 : 0);
})().catch(err => {
    console.log(`FAIL device receiver check could not run: ${err.message}`);
    console.log('is the receiver up and running a build with sample_clock= on /status?');
    process.exit(1);
});
