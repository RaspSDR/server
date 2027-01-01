// The admin update panel saves the release channel and then asks the server for
// a check that must use the new value. Both travel on one websocket, so the save
// has to be handed to the socket first. A save can be delayed while the socket
// buffer drains, and a large one is sent as several fragments, so the check has
// to wait for the whole transaction. tests/native_update_test.js covers the
// server; this pins the browser ordering without a browser.
const assert = require('assert');
const fs = require('fs');
const vm = require('vm');

function load_client() {
    const context = { console, setTimeout, clearTimeout, setInterval, clearInterval };
    context.document = {
        readyState: 'complete',
        addEventListener: () => {},
        getElementById: () => null,
        querySelector: () => null,
        getElementsByTagName: () => [],
        write: () => {},
        body: null,
        documentElement: null
    };
    context.navigator = { userAgent: 'node', language: 'en-US', platform: 'linux' };
    context.location = { href: 'http://127.0.0.1/', protocol: 'http:', hostname: '127.0.0.1', port: '', search: '' };
    context.window = context;
    vm.createContext(context);
    for (const file of ['web/kiwi/w3_util.js', 'web/kiwi/kiwi_util.js', 'web/kiwi/kiwi.js', 'web/extensions/ext.js'])
        vm.runInContext(fs.readFileSync(file, 'utf8'), context, { filename: file });
    return context;
}

const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));

// drain_ms: how long the socket keeps reporting unwritten data, i.e. how long
// ext_send_cfg() defers the save. changes: extra admin settings that can make
// the saved configuration large enough to fragment.
async function channel_change_frames(drain_ms, changes = {}) {
    const client = load_client();
    const frames = [];
    const drained_at = Date.now() + drain_ms;
    client.extint.ws = {
        get bufferedAmount() { return Date.now() < drained_at ? 4096 : 0; },
        send(message) { frames.push(message); }
    };
    client.adm = { update_channel: false, update_check: false, update_install: false, ...changes };

    client.ext_set_cfg_param('adm.update_channel', true, client.EXT_SAVE);
    client.ext_send_after_cfg_save('SET force_check=1 force_build=0');

    // wait for both the check and the end of the save transaction so the
    // reported order is the one the server would see
    const deadline = Date.now() + 2000;
    while (!(frames.includes('SET force_check=1 force_build=0') && client.kiwi.adm.lock === 0) &&
            Date.now() < deadline)
        await sleep(10);
    return frames;
}

const frame_name = frame => frame.startsWith('SET save_adm_frag=') ? 'save-fragment' :
    frame.startsWith('SET save_adm=') ? 'save' : 'check';

function assert_check_follows_save(frames, label) {
    const order = frames.map(frame_name).join(' ');
    const check = frames.indexOf('SET force_check=1 force_build=0');
    assert(check > 0, `${label}: the check was not sent after a save: ${order}`);
    const saved = frames.slice(0, check);
    assert(saved.every(frame => frame_name(frame) !== 'check'),
        `${label}: the check overtook the channel save: ${order}`);
    assert(saved.some(frame => frame_name(frame) === 'save'),
        `${label}: the check was sent before the last save frame: ${order}`);

    // the server concatenates fragments before decoding, so reassemble the same way
    const payload = saved.map(frame => frame.slice(frame.lastIndexOf(' ') + 1)).join('');
    const adm = JSON.parse(decodeURIComponent(payload));
    assert.strictEqual(adm.update_channel, true, `${label}: saved channel is not Pre-release`);
}

(async () => {
    const large = { band_config: 'x'.repeat(9000) };
    assert_check_follows_save(await channel_change_frames(0), 'idle socket');
    assert_check_follows_save(await channel_change_frames(120), 'socket still draining');
    assert_check_follows_save(await channel_change_frames(0, large), 'fragmented configuration');
    assert_check_follows_save(await channel_change_frames(120, large), 'fragmented and draining');
    console.log('update channel check ordering tests passed');
})();
