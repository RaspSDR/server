// The admin "Check port open" panel used to show "Error checking port status"
// for every answer because the server's reply never matched the format the
// browser parsed. The server now sends one byte with one nibble per question
// (net/port_check.h PORT_CHECK_*, packed by port_check_pack()), and
// tests/test_port_check.cpp pins the server half with the same byte values. This pins the browser half: which nibble belongs to which
// address and what each state is rendered as, without a browser.
const assert = require('assert');
const fs = require('fs');
const vm = require('vm');

const DOM_IDS = ['id-net-check-port-dom-s', 'id-net-check-port-ip-s'];

function load_client() {
    const context = { console, setTimeout, clearTimeout, setInterval, clearInterval };
    const elements = {};
    for (const id of DOM_IDS)
        elements[id] = { id, innerHTML: '' };
    context.document = {
        readyState: 'complete',
        addEventListener: () => {},
        getElementById: id => elements[id] || null,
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
    for (const file of ['web/kiwi/w3_util.js', 'web/kiwi/kiwi_util.js', 'web/kiwi/kiwi.js',
                        'web/extensions/ext.js', 'web/kiwi/admin.js'])
        vm.runInContext(fs.readFileSync(file, 'utf8'), context, { filename: file });
    return { context, elements };
}

function check(status) {
    const { context, elements } = load_client();
    context.network_check_port_status_cb(status);
    return { dom: elements['id-net-check-port-dom-s'].innerHTML,
             ip: elements['id-net-check-port-ip-s'].innerHTML };
}

// the values the server sends today for the combinations that matter
assert.deepStrictEqual(check(0x00), { dom: 'YES', ip: 'YES' }, 'both reachable');
assert.deepStrictEqual(check(0x11), { dom: 'NO', ip: 'NO' }, 'both unreachable');
assert.deepStrictEqual(check(0x01), { dom: 'YES', ip: 'NO' }, 'dns resolves elsewhere');
assert.deepStrictEqual(check(0x10), { dom: 'NO', ip: 'YES' }, 'server_url is wrong');

// PORT_CHECK_UNKNOWN: the remote site said nothing usable, which is not "closed"
assert.deepStrictEqual(check(0x22), { dom: '?', ip: '?' }, 'no answer for either');
assert.deepStrictEqual(check(0x20), { dom: '?', ip: 'YES' }, 'domain unknown');
assert.deepStrictEqual(check(0x02), { dom: 'YES', ip: '?' }, 'public ip unknown');

// the nibbles are not interchangeable: a broken server_url answer must not
// be shown against the public IP address
assert.strictEqual(check(0x10).ip, 'YES');
assert.strictEqual(check(0x10).dom, 'NO');

// a nibble the server does not send today must not be read as "open"
assert.deepStrictEqual(check(0x30), { dom: '?', ip: 'YES' });
assert.deepStrictEqual(check(0xf0), { dom: '?', ip: 'YES' });

console.log('test_port_check_status: OK');
