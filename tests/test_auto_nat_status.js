// What the admin Network tab says about "auto NAT" is the operator's only
// feedback from a `upnpc` run. The server classifies the run (net/upnp.h,
// tests/test_upnp.cpp) and sends the number; this pins the wording the number
// produces, in particular that a helper which is not installed is not reported
// as a router without an IGD.
const assert = require('assert');
const fs = require('fs');
const vm = require('vm');

function load_client() {
    const context = { console, setTimeout, clearTimeout, setInterval, clearInterval };
    const classes = [];
    const elements = {
        'id-net-auto-nat-msg': {
            id: 'id-net-auto-nat-msg', innerHTML: '', style: {},
            classList: {
                add: c => classes.push(c),
                remove: () => {},
                contains: c => classes.includes(c)
            }
        }
    };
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

function message(status) {
    const { context, elements } = load_client();
    context.network_auto_nat_status_cb(status);
    return elements['id-net-auto-nat-msg'].innerHTML;
}

// UPNP_CREATED / UPNP_ALREADY / UPNP_NO_IGD / UPNP_CMD_FAILED
assert.match(message(1), /Automatic add of NAT rule on firewall \/ router: succeeded/);
assert.match(message(3), /rule already exists/);
assert.match(message(2), /no device found/);
assert.match(message(4), /command failed/);

// UPNP_NO_HELPER: the helper never ran, so the router cannot be blamed
const helper = message(8);
assert.match(helper, /upnpc helper not installed/);
assert.ok(!/no device found/.test(helper), 'a missing helper must not read as a missing router');

// the pending markers, and that a delete is not described as an add
assert.match(message(5), /Automatic add of NAT rule.*pending/);
assert.match(message(6), /Automatic delete of NAT rule.*pending/);
assert.match(message(7), /Automatic delete of NAT rule on firewall \/ router: succeeded/);

// no result yet leaves the panel alone
assert.strictEqual(message(0), '');

console.log('auto_nat status: ok');
