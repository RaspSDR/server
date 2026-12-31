// The device check's own judgement, tested without a receiver.
//
// tests/receiver_device_check.js decides what a TDoA sampler connection proves from
// what /status says about the sample clock. The first time it ran against real
// hardware (web-888 with no PPS edge) it found that decision itself broken:
// acceptance was asserted unconditionally, so a receiver correctly publishing
// tdoa_ch=-1 failed "the receiver takes a TDoA-identified sound stream" and passed
// "an unstamped receiver refuses to be sampled" in the same run, and the run was
// reported as a failure of a receiver that had done everything right.
//
// So the two rules are here: one answer per receiver state, and a refusal that has
// to name a cause. Pinning them without hardware is what lets a bench that cannot
// be sampled this week still be a regression gate next week.

const assert = require('assert');

// Loading the check must start nothing: it needs a receiver at the other end of the
// URL, so it only runs when invoked directly.
const { sampler_outcome, refusal_wording, link_verdict, link_saturation, link_baud } = require('./receiver_device_check.js');

// What web-888 actually answered on the bench, kept verbatim: the rules are only
// worth pinning against the strings the server really sends.
const NO_ANCHOR = 'no stamped IQ channels (sample_clock=no anchor, sample_clock_gps=no anchor)';

const cases = {
    'the check loads without running': () => {
        assert.strictEqual(typeof sampler_outcome, 'function');
        assert.strictEqual(typeof refusal_wording, 'function');
    },

    'a locked receiver that admits the sampler passes': () => {
        const o = sampler_outcome(true, { state: 'streaming', tdoa_ch: 12 });
        assert.strictEqual(o.ok, true);
        assert.match(o.what, /takes a TDoA-identified sound stream/);
    },

    'a locked receiver that turns the sampler away is the defect': () => {
        // /status says it is stamping, so refusing a named sampler is the
        // disagreement: that is the case the offer and the admission could not
        // otherwise be trusted to agree on
        const o = sampler_outcome(true, { state: 'refused', reason: NO_ANCHOR, tdoa_ch: 12 });
        assert.strictEqual(o.ok, false);
    },

    'an unstamped receiver that refuses is the pass': () => {
        const o = sampler_outcome(false, { state: 'refused', reason: NO_ANCHOR, tdoa_ch: -1 });
        assert.strictEqual(o.ok, true);
        assert.match(o.what, /turns a TDoA-identified sound stream away/);
    },

    'an unstamped receiver that admits the sampler fails': () => {
        // the state says this receiver cannot stamp, so IQ it ships measures
        // nothing: being sampled here is the bug, not a bonus
        const o = sampler_outcome(false, { state: 'streaming', tdoa_ch: 12 });
        assert.strictEqual(o.ok, false);
    },

    'a sampler connection that never got a refusal is not a clean refusal': () => {
        // the page could not complete the handshake, so nothing was decided; that
        // has to read as unknown rather than as the expected rejection
        const o = sampler_outcome(false, { state: 'setup' }, 'fetch failed');
        assert.strictEqual(o.ok, false);
        assert.match(o.detail, /reason=fetch failed/);
    },

    'the two answers are told apart, and both name the state': () => {
        const locked = sampler_outcome(true, { state: 'streaming', tdoa_ch: 12 });
        const free = sampler_outcome(false, { state: 'refused', reason: NO_ANCHOR, tdoa_ch: -1 });
        assert.notStrictEqual(locked.what, free.what);
        for (const o of [ locked, free ]) {
            assert.match(o.detail, /state=\S+/);
            assert.match(o.detail, /tdoa_ch=/);
        }
    },

    "the bench's refusal explains itself": () => {
        const o = refusal_wording({ state: 'refused', reason: NO_ANCHOR });
        assert.strictEqual(o.ok, true);
        assert.match(o.detail, /no stamped IQ channels/);
    },

    'a refusal with no reason is not enough': () => {
        // the operator still has to know whether to fix the antenna, the bitstream,
        // the driver or the antenna switch
        assert.strictEqual(refusal_wording({ state: 'refused' }).ok, false);
        assert.strictEqual(refusal_wording({ state: 'closed' }).ok, false);
    },

    'each actionable cause names itself': () => {
        for (const reason of [ 'no anchor', 'not stamped', 'no stamped channels', 'no GPS fix' ])
            assert.strictEqual(refusal_wording({ state: 'refused', reason }).ok, true, reason);
    },

    'an unrelated reason is not an explanation': () => {
        // "the server said no" is not a diagnosis, and refusing for a transport
        // reason while claiming a locked sample clock is a different bug entirely
        assert.strictEqual(refusal_wording({ state: 'refused', reason: 'the sound socket closed' }).ok, false);
    },
    // ---- the GNSS serial link witness (gps/gps_link.h, published on /status)
    //
    // The bench has shown both halves of what this distinguishes, in successive
    // boots: a port that counted rx:0 while the module sat dead, and a port at
    // 926 of the 960 B/s a 9600 8N1 link can carry at all. Both arrive at a client
    // as "no fix", and only the byte counter tells them apart.

    'an active link has to name the bytes it counted': () => {
        const v = link_verdict('active', '926');
        assert.strictEqual(v.ok, true);
        assert.match(v.why, /926 B\/s/);
    },

    'active beside a zero rate is a contradiction': () => {
        // the word comes from the stall count and the number from the same
        // counter; if they disagree, one of the two derivations is wrong
        for (const rate of ['0', 'none', undefined, 'abc'])
            assert.strictEqual(link_verdict('active', rate).ok, false, `active with rate ${rate}`);
    },

    'the dead bench module reads as silent with zero bytes': () => {
        const v = link_verdict('silent', '0');
        assert.strictEqual(v.ok, true);
        assert.match(v.why, /not answering/);
    },

    'silent beside a non-zero rate is a contradiction': () => {
        assert.strictEqual(link_verdict('silent', '417').ok, false);
    },

    'a quiet interval is not yet silence': () => {
        // the word during the run of zero-byte intervals before the threshold is
        // reached, and the rate that goes with it is 0 -- bytes arriving under
        // "measuring" would mean the word and the counter disagree
        assert.strictEqual(link_verdict('measuring', 'none').ok, true);
        assert.strictEqual(link_verdict('measuring', '0').ok, true);
        assert.strictEqual(link_verdict('measuring', '12').ok, false);
    },

    'a build with no uart carries no rate': () => {
        // "no counter" must stay distinguishable from "silent": the native harness
        // has no GNSS port in front of it, and reporting it as a dead module would
        // send someone to check an antenna that is not connected to anything here
        assert.strictEqual(link_verdict('no counter', 'none').ok, true);
        assert.strictEqual(link_verdict('no counter', '0').ok, false);
    },

    'a missing field is not one of the four states': () => {
        assert.strictEqual(link_verdict(undefined, 'none').ok, false);
        assert.strictEqual(link_verdict('', 'none').ok, false);
        assert.strictEqual(link_verdict('locked', '100').ok, false);
    },

    'the saturation the bench measured is 96 % of the port': () => {
        // 10190 bytes in the ~11 s after power-on at 9600 (T37): 8N1 is ten bits a
        // character, so the whole link is 960 B/s
        assert.strictEqual(link_saturation(960, 9600), 1);
        assert.ok(Math.abs(link_saturation(926, 9600) - 0.9646) < 0.001);
        assert.strictEqual(link_saturation(0, 9600), 0);
        assert.strictEqual(link_saturation(null, 9600), null);
        assert.strictEqual(link_saturation(926, 0), null);
    },

    'the port fraction divides by the speed the receiver named': () => {
        // The image puts the link at whatever speed it just heard the module
        // answer at, so the denominator has to come from the receiver rather than
        // from the check. The bench module emits about 446 B/s whichever speed it
        // is set to: 46 % of a 9600 port, 3 % of an 115200 one.
        assert.strictEqual(link_baud({ gps_baud: '115200' }, null), 115200);
        assert.ok(Math.abs(link_saturation(446, link_baud({ gps_baud: '115200' }, null)) - 0.0387) < 0.001);
        assert.ok(Math.abs(link_saturation(446, link_baud({ gps_baud: '9600' }, null)) - 0.4646) < 0.001);
    },

    'an unknown speed is never answered with 9600': () => {
        // A receiver old enough to publish no gps_baud= leaves --gps_baud as the
        // operator's way of saying it. With neither, no fraction is reported: 9600
        // is a guess about hardware the check cannot see, and it was a wrong one
        // the first week the boot-time probe shipped.
        assert.strictEqual(link_baud({}, null), 0);
        assert.strictEqual(link_baud({ gps_baud: 'none' }, null), 0);
        assert.strictEqual(link_baud({ gps_baud: '' }, 'abc'), 0);
        assert.strictEqual(link_baud(undefined, '115200'), 115200);
        // the receiver's own answer wins over the operator's fallback, because it
        // is read from the file the daemon was started from
        assert.strictEqual(link_baud({ gps_baud: '115200' }, '9600'), 115200);
        assert.strictEqual(link_saturation(446, link_baud({}, null)), null);
    },

};

let failed = 0;
for (const name of Object.keys(cases)) {
    try {
        cases[name]();
        console.log(`ok   ${name}`);
    } catch (ex) {
        failed++;
        console.log(`FAIL ${name}\n     ${ex && ex.message}`);
    }
}
if (failed) {
    console.log(`\n${failed}/${Object.keys(cases).length} device-check judgement cases failed`);
    process.exit(1);
}
console.log(`\nall ${Object.keys(cases).length} device-check judgement cases passed`);
