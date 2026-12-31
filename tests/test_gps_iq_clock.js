// The admin GPS page is where an operator looks when a receiver has no usable
// timestamps. The ADC clock badge there says the clock is GPS corrected, which
// does not mean the samples are stamped, so the page also has to say what the
// sample clock itself reports -- and it has to say it in the server's words,
// because "no sample anchor in this bitstream or driver" (never fixable on that
// receiver) and "no anchor" (connect the antenna) have different fixes.
// The server decides the strings (init/sample_clock.cpp, tests/
// test_sample_clock.cpp) and publishes them on /status and in this JSON; this
// pins the rendering.
const assert = require('assert');
const fs = require('fs');
const vm = require('vm');

function load_client() {
    const context = { console, setTimeout, clearTimeout, setInterval, clearInterval };
    const elements = {
        'id-gps-ch': { id: 'id-gps-ch', innerHTML: '', style: {} },
        'id-gps-info': { id: 'id-gps-info', innerHTML: '', style: {} },
        'id-gps-iq': { id: 'id-gps-iq', innerHTML: '', style: {} }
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

// both halves of the state, as the server sends them
function render(sample_clock, sample_clock_gps, gps_diff, gps_link, gps_rx_rate) {
    const { context, elements } = load_client();
    context.gps = {
        ch: [], stype: 1, run: '1:00', ttff: null, gpstime: null, utc_offset: null,
        lat: 0, acq: 0, track: 0, good: 0, fixes: 0, fixes_min: 0,
        adc_clk: 122.88, adc_corr: 0, is_corr: 0,
        sample_clock, sample_clock_gps, sample_clock_gps_diff: gps_diff,
        gps_link, gps_rx_rate
    };
    context.gps_update_admin_cb();
    return elements['id-gps-iq'].innerHTML;
}

// pull the badge the page rendered for a label: its colour classes and text
function badge(html, label) {
    const m = html.match(new RegExp(label + '</div>: <div w3d-span class="([^"]*)">([^<]*)</div>'));
    assert.ok(m, `no badge for ${label} in ${html}`);
    return { classes: m[1].split(' '), value: m[2] };
}

// the only good state, on both halves
let html = render('locked', 'locked');
assert.deepStrictEqual(badge(html, 'IQ sample clock'), { classes: ['w3-round-xlarge', 'w3-padding-LR-6', 'w3-green', 'w3-show-span'], value: 'locked' });
assert.deepStrictEqual(badge(html, 'GPS second'), { classes: ['w3-round-xlarge', 'w3-padding-LR-6', 'w3-green', 'w3-show-span'], value: 'locked' });

// a HF receiver waiting for its PPS edge: not green, and still quoting the server
html = render('no anchor', 'no anchor');
assert.strictEqual(badge(html, 'IQ sample clock').value, 'no anchor');
assert.ok(badge(html, 'IQ sample clock').classes.includes('w3-red'));
assert.strictEqual(badge(html, 'GPS second').value, 'no anchor');
assert.ok(badge(html, 'GPS second').classes.includes('w3-red'));

// the permanent case has to stay distinguishable from the antenna case, so the
// wording is not shortened for the sake of fitting in the page
html = render('no sample anchor in this bitstream or driver',
              'no sample anchor in this bitstream or driver');
assert.strictEqual(badge(html, 'IQ sample clock').value, 'no sample anchor in this bitstream or driver');

// one half can be good while the other is not: the IQ grid comes from the
// anchor, the GPS second needs the PPS edge paired with it
html = render('locked', 'PPS edge not paired');
assert.ok(badge(html, 'IQ sample clock').classes.includes('w3-green'));
assert.strictEqual(badge(html, 'GPS second').value, 'PPS edge not paired');

// a server that predates the fields must not be rendered as a reason the server
// actually reported
html = render(undefined, undefined);
assert.match(html, /IQ sample clock<\/div>: unknown/);
assert.match(html, /GPS second<\/div>: unknown/);

// The third piece is the distance between the second a solution names and the
// second the receiver's own grid named when that solution arrived. The stamps are
// built from the grid, so this is the witness that the clock underneath them is
// at the right absolute second, and it is measured on arrival so the only thing
// it can report is how late the path that carried the report was. A serial link
// that cannot carry its receiver's sentences shows up here as seconds of lag
// while both halves above stay locked; measured on the bench at 9600 baud with
// sample_clock= and sample_clock_gps= both locked: -5.4 s.
html = render('locked', 'locked', -0.004);
assert.deepStrictEqual(badge(html, 'GPS solution second'),
    { classes: ['w3-round-xlarge', 'w3-padding-LR-6', 'w3-green', 'w3-show-span'], value: '-0.004 s' });

html = render('locked', 'locked', -5.417);
assert.strictEqual(badge(html, 'GPS solution second').value, '-5.417 s');
assert.ok(badge(html, 'GPS solution second').classes.includes('w3-red'));

// no witness is not agreement: a receiver with no solution, or one whose edge
// cannot be named, says so rather than showing a reassuring zero
html = render('locked', 'locked', null);
assert.strictEqual(badge(html, 'GPS solution second').value, 'none to compare');
assert.ok(badge(html, 'GPS solution second').classes.includes('w3-red'));

// and a server that predates the field is in the same category
html = render(undefined, undefined, undefined);
assert.strictEqual(badge(html, 'GPS solution second').value, 'none to compare');

// The fourth badge is the one that does not come from the daemon at all: the
// kernel's count of bytes received on the GNSS uart. Every field above reports
// what the daemon knows, and "no solution" looks the same whether the module has
// stopped driving its TX line (measured on the bench: rx:0 for five minutes, and
// nothing from a direct read of /dev/ttyPS1 with gpsd stopped either) or the link
// cannot carry what the module emits (measured at power-on: 10190 bytes in ~11 s,
// ~926 B/s against the 960 B/s a 9600 8N1 port can carry in total).
html = render('no anchor', 'no anchor', null, 'silent', 0);
assert.deepStrictEqual(badge(html, 'GPS serial link'),
    { classes: ['w3-round-xlarge', 'w3-padding-LR-6', 'w3-red', 'w3-show-span'], value: 'silent (0 B/s)' });

// a link at the ceiling of its baud is the T37 case: alive, and the rate is what
// says so, because a saturated link still reports a fix
html = render('locked', 'locked', -5.417, 'active', 926);
assert.deepStrictEqual(badge(html, 'GPS serial link'),
    { classes: ['w3-round-xlarge', 'w3-padding-LR-6', 'w3-green', 'w3-show-span'], value: 'active (926 B/s)' });

// the first interval has no difference to divide yet, and that is not silence
html = render('locked', 'locked', null, 'measuring', null);
assert.strictEqual(badge(html, 'GPS serial link').value, 'measuring');
assert.ok(badge(html, 'GPS serial link').classes.includes('w3-yellow'));

// the harness has no uart in front of it: it must not be shown as a dead module
html = render('locked', 'locked', null, 'no counter', null);
assert.strictEqual(badge(html, 'GPS serial link').value, 'no counter');
assert.ok(badge(html, 'GPS serial link').classes.includes('w3-red'));

// a server that predates the fields is not the same as a link that is silent
html = render('locked', 'locked', null, undefined, undefined);
assert.match(html, /GPS serial link<\/div>: unknown/);

console.log('admin GPS page IQ sample clock state tests passed');
