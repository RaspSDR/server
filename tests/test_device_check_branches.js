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
const { sampler_outcome, refusal_wording } = require('./receiver_device_check.js');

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
