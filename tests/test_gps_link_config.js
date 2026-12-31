// The GNSS line-speed change from TODO T37, run against a model of the receiver.
//
// tools/gps-link-config.sh is the only way the approved "9600 to a higher baud"
// change can be made without a cliff: the image runs gpsd with -p (never
// reconfigure the device), so -s sets only the local uart, and a module left at
// 9600 behind a uart opened at 115200 delivers nothing that parses. What this
// file pins is the order that keeps the link working -- discover the speed the
// receiver answers at, change the receiver before the uart, verify by listening
// again, and write down the speed that was last *heard* rather than the one that
// was wanted -- plus the two things that silently break a change on real
// hardware: an NMEA checksum that is wrong, and a change that leaves the file
// naming a speed nobody is answering at.
//
// The bench module cannot be used for this: since the 2026-12-31 session it has
// driven no bytes at all on /dev/ttyPS1 at any of six speeds (rx:0 in the kernel
// counter for a whole boot), so no hardware run today can tell a wrong checksum
// from a dead module. tests/fake_atgm336h.py is the model, documented there with
// the sources its commands come from. The real change still owes its before/after
// numbers to a bench with a working module; see tests/receiver_device_check.js,
// which reports gps_link= and gps_rx_rate= as a fraction of the port.

const assert = require('assert');
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawn, spawnSync } = require('child_process');

const probe = spawnSync('python3', ['-c', 'import pty, termios, tty'], { encoding: 'utf8' });
if (probe.status !== 0) {
    console.log('SKIP: python3 with pty/termios is not available, so the GNSS link model cannot run');
    process.exit(0);
}

const TOOL = path.join(__dirname, '..', 'tools', 'gps-link-config.sh');
const FAKE = path.join(__dirname, 'fake_atgm336h.py');

const sleepSync = ms => Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, ms);

function waitForPort(portFile) {
    for (let i = 0; i < 200; i++) {
        try {
            const port = fs.readFileSync(portFile, 'utf8').trim();
            if (port) return port;
        } catch (e) {}
        sleepSync(50);
    }
    assert.fail('the GNSS model never created a pty');
}

function stopFake(fake) {
    return new Promise(resolve => {
        let done = false;
        const finish = () => { if (!done) { done = true; resolve(); } };
        fake.on('close', finish);
        fake.kill('SIGTERM');
        setTimeout(finish, 4000);
    });
}

// fakeArgs are for the model, toolArgs for the program under test. force=false
// leaves the "gpsd already holds the port" guard switched on.
async function run(name, fakeArgs, toolArgs, options = {}) {
    const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'gps-link-'));
    const portFile = path.join(dir, 'port');
    const rateFile = path.join(dir, 'rate');
    const pidFile = options.pidFile || path.join(dir, 'gpsd.pid');
    if (options.writePid) fs.writeFileSync(pidFile, String(process.pid) + '\n');

    const fake = spawn('python3', [FAKE, '--port-file', portFile, '--max-seconds', '90',
        ...fakeArgs], { stdio: ['ignore', 'ignore', 'pipe'] });
    let fakeLog = '';
    fake.stderr.on('data', chunk => { fakeLog += chunk; });

    const port = waitForPort(portFile);
    const args = [TOOL, '--port', port, '--out', rateFile, '--pidfile', pidFile];
    if (options.force !== false) args.push('--force');
    args.push(...toolArgs);
    const result = spawnSync('/bin/sh', args, { encoding: 'utf8' });
    await stopFake(fake);

    const rate = fs.existsSync(rateFile)? fs.readFileSync(rateFile, 'utf8') : '';
    const heard = /GPSD_BAUD=(\d+)/.exec(rate);
    const summary = /summary (.*)$/.exec(fakeLog.trim());

    console.log(`${name}: exit=${result.status} rate=${heard? heard[1] : 'none'}`);
    if (process.env.GPS_LINK_DEBUG) {
        console.log(result.stdout + result.stderr);
        console.log(fakeLog);
    }

    const out = {
        name, status: result.status, stdout: result.stdout, stderr: result.stderr,
        rate, baud: heard? Number(heard[1]) : null, fakeLog,
        summary: summary? summary[1] : '',
    };

    // the one thing that cannot be noticed without a receiver: a command with a
    // wrong checksum is thrown away by the module, and the tool would then report
    // a refusal it never actually got
    const rejected = /rejected=(\d+)/.exec(out.summary);
    assert(rejected, `${name}: the GNSS model never printed its summary`);
    assert.strictEqual(Number(rejected[1]), 0, `${name}: the model rejected a command, ` +
        `most likely a wrong NMEA checksum:\n${out.fakeLog}`);
    fs.rmSync(dir, { recursive: true, force: true });
    return out;
}

(async () => {
    const SCAN = ['--scan', '9600 115200', '--window', '1'];

    // 1. the change the maintainer approved, from a module resting at 9600
    const raised = await run('raise-115200', ['--nvm-baud', '9600', '--hz', '2'],
        [...SCAN, '--wanted', '115200']);
    assert.strictEqual(raised.status, 0, raised.stdout + raised.stderr);
    assert.strictEqual(raised.baud, 115200, 'the file must name the speed the receiver answered at');
    assert(raised.stdout.includes('the receiver answers at 9600'), raised.stdout);
    assert(raised.stdout.includes('result=changed rate=115200'), raised.stdout);
    // the checksum $PCAS01,5 actually has: an earlier note here had *04, which a
    // receiver discards, and the failure looks identical to a module that refuses
    assert(raised.stdout.includes('sent: $PCAS01,5*19'), raised.stdout);
    assert(raised.fakeLog.includes('cmd=PCAS01,5'), raised.fakeLog);
    assert(raised.fakeLog.includes('ram-baud=115200 volatile=1'), raised.fakeLog);
    // the receiver goes first and the uart follows it; flipping the local speed
    // before the command would send the command into a port the module has left
    assert(raised.fakeLog.lastIndexOf('host-baud=115200') > raised.fakeLog.indexOf('cmd=PCAS01,5'),
        raised.fakeLog);
    assert(/dropped=\d+/.test(raised.fakeLog), 'the model was expected to saturate at 9600');

    // 2. a link that already works is left alone
    const same = await run('already-there', ['--nvm-baud', '9600', '--hz', '2'], SCAN);
    assert.strictEqual(same.status, 0, same.stdout + same.stderr);
    assert.strictEqual(same.baud, 9600, same.rate);
    assert(same.stdout.includes('result=unchanged rate=9600'), same.stdout);
    assert(!same.fakeLog.includes('cmd=PCAS01'), 'a working link must not be touched:\n' + same.fakeLog);

    // 3. a module that will not move: the file still names a working speed
    const refused = await run('refused-speed', ['--nvm-baud', '9600', '--hz', '2', '--refuse-speed'],
        [...SCAN, '--wanted', '115200']);
    assert.strictEqual(refused.status, 4, refused.stdout + refused.stderr);
    assert.strictEqual(refused.baud, 9600, 'a refused change must leave the speed that still works');
    assert(refused.fakeLog.includes('refused=PCAS01 reason=modelled-refusal'), refused.fakeLog);
    assert(refused.stdout.includes('still answering at 9600'), refused.stdout);
    // the trap this case is really about: bytes framed at the wrong speed spell
    // the occasional well-formed sentence, so "at least one checksum matched" is
    // not evidence that the receiver moved
    const glitched = /glitched=(\d+)/.exec(refused.summary);
    assert(glitched && Number(glitched[1]) > 0, refused.summary);
    assert(refused.stdout.includes('fewer than the 3'), refused.stdout);

    // 4. the bench right now: no bytes at any speed
    const silent = await run('silent-link', ['--silent'], [...SCAN, '--wanted', '115200']);
    assert.strictEqual(silent.status, 3, silent.stdout + silent.stderr);
    assert.strictEqual(silent.baud, 9600, 'a silent link falls back to the shipped rate');
    assert(silent.stdout.includes('not driving the line'), silent.stdout);

    // 5. the cheaper lever: the sentence mask, which costs no line speed at all.
    // The $GSV rows are most of what the receiver puts on a 9600 port, and the
    // admin page's per-satellite table is the only thing that reads them.
    const masked = await run('mask-gsv', ['--nvm-baud', '9600', '--hz', '1'],
        ['--scan', '9600', '--window', '3', '--mask', '1,1,1,0,1,1,1,1,1,1,,,0,0']);
    assert.strictEqual(masked.status, 0, masked.stdout + masked.stderr);
    assert.strictEqual(masked.baud, 9600, 'a mask change must not move the line speed');
    assert(!masked.fakeLog.includes('cmd=PCAS01'), masked.fakeLog);
    const mask = /mask: (\d+)B\/s -> (\d+)B\/s/.exec(masked.stdout);
    assert(mask, masked.stdout);
    const before = Number(mask[1]), after = Number(mask[2]);
    assert(before > 200, `the full sentence set should fill a good part of the port: ${before}`);
    assert(after < before * 0.7,
        `masking GSV has to take a real fraction of the load off the port: ${before} -> ${after}`);
    assert(masked.fakeLog.includes('mask=1,1,1,0,') && /offered=\d+B\/s/.test(masked.fakeLog),
        masked.fakeLog);

    // 6. a mask that turns everything off is a trap worth naming: the sentence
    // field order is not documented for every constellation here
    const quiet = await run('mask-quiet', ['--nvm-baud', '9600', '--hz', '1'],
        ['--scan', '9600', '--window', '2', '--flush', '1', '--mask', '0,0,0,0,0,0,0,0,0,0,,,0,0']);
    assert(quiet.stdout.includes('mask left no checksummed sentence'), quiet.stdout);
    assert(quiet.stdout.includes('power cycle'), quiet.stdout);

    // 7. two readers split the sentences, so the daemon holding the port has to
    // stop the run rather than produce a meaningless measurement
    const held = await run('gpsd-holds-port', ['--nvm-baud', '9600', '--hz', '2'], SCAN,
        { force: false, writePid: true });
    assert.strictEqual(held.status, 2, held.stdout + held.stderr);
    assert(held.stdout.includes('gpsd holds'), held.stdout);

    // 8. --identity asked at the speed the port happens to be open at rather than
    // the speed the receiver answers at asks a module that is not listening. Run
    // before the discovery on 2026-12-31 it printed "identity: no $GPTXT reply at
    // 9600" for a bench module answering 60 checksummed sentences every 5 s at
    // 115200, which reads to an operator like an antenna problem.
    const identified = await run('identity-at-the-answered-speed', ['--nvm-baud', '115200', '--hz', '2'],
        [...SCAN, '--identity']);
    assert.strictEqual(identified.status, 0, identified.stdout + identified.stderr);
    assert(identified.stdout.includes('the receiver answers at 115200'), identified.stdout);
    assert(identified.stdout.includes('identity: $GPTXT'),
        'the identity query has to be sent at the speed the discovery proved:\n' + identified.stdout);
    assert(identified.stdout.indexOf('identity: $GPTXT') > identified.stdout.indexOf('the receiver answers at 115200'),
        'the identity query must follow the discovery, not precede it:\n' + identified.stdout);
    assert(identified.fakeLog.includes('cmd=PCAS06,0'), identified.fakeLog);

    console.log('gps link configuration tests passed');
})();
