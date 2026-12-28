// The admin Dynamic DNS line is the only feedback a DUC attempt gives. The
// server decides the number (init/duc.cpp, tests/test_duc.cpp); this pins the
// wording, in particular that "started successfully" is reserved for the case
// where the configuration was actually written.
const assert = require('assert');
const fs = require('fs');
const vm = require('vm');

function load_client() {
    const context = { console, setTimeout, clearTimeout, setInterval, clearInterval };
    const elements = { 'id-net-duc-status': { id: 'id-net-duc-status', innerHTML: '', style: {} } };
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
    context.connect_DUC_status_cb(status);
    return elements['id-net-duc-status'].innerHTML;
}

assert.strictEqual(message(0), 'DUC started successfully');
assert.match(message(100), /Incorrect username or password/);
assert.match(message(101), /No hosts defined/);
assert.match(message(300), /DUC start failed/);
assert.match(message(301), /DUC enabled and running/);

// DUC_NOT_CREATED: nothing was configured, so it must not read as a success and
// must not be shown as an internal error either
const notCreated = message(302);
assert.match(notCreated, /not configured/i);
assert.ok(!/successfully/.test(notCreated), 'a run that wrote no configuration is not a success');
assert.ok(!/internal error/.test(notCreated), 'it is a known outcome, not an unknown one');

// where the operator is told to look has to be where the server actually wrote
// noip2's words: init/duc.cpp decides, ui/admin.cpp reports them with clprintf,
// which reaches the admin Server log, not the Console (a shell in its own page)
assert.match(notCreated, /Server log/);
