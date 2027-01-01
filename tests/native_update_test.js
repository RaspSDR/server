const assert = require('assert');
const fs = require('fs');
const net = require('net');
const path = require('path');
const { spawn } = require('child_process');
const { chromium } = require('playwright');
const { zip, apk, createUpdateFixture } = require('./update_fixture_server');

const binaryArgument = process.argv.indexOf('--binary');
if (binaryArgument < 0 || !process.argv[binaryArgument + 1])
    throw new Error('usage: node tests/native_update_test.js --binary <native websdr.bin>');
const binary = path.resolve(process.argv[binaryArgument + 1]);
assert(fs.readFileSync(binary).includes(Buffer.from('native harness: reboot ignored')),
    'update tests require a native harness binary, never a production binary');
const configPath = path.join(path.dirname(binary), 'config', 'admin.json');
const originalConfig = fs.readFileSync(configPath);
const root = fs.mkdtempSync(path.join(path.dirname(binary), 'update-test-'));
const rebootEvents = path.join(root, 'reboots');
let browser, serverProcess, fixture, page;
let output = '';

function release(date, options = {}) {
    return {
        metadata: { date, changes: [`Mock release ${date}`], ...options.metadata },
        filename: `fixture-${date}.zip`,
        archive: zip([
            ['websdr.bin', `binary ${date}\n`],
            ['release-marker.txt', date],
            ['config/sentinel.conf', 'must not overwrite local configuration\n']
        ]),
        ...options
    };
}

function catalog() {
    return {
        '20990103': release('2099-01-03'),
        '20990102': release('2099-01-02', { metadata: { date: '2099-01-02', stable: false } }),
        '20990101': release('2099-01-01', { metadata: { date: '2099-01-01', stable: true } })
    };
}

// A release that is a package rather than a card image. The version is written
// the way packaging/build-apk.sh writes it, out of the same date, so the name
// the manifest offers is the name a package built that day would have.
//
// The services an apk release leaves in /etc for the next boot are not in the
// package: they are the copies of packaging/apkovl/etc/init.d/ compiled into the
// server, so these are the texts the server under test was built with, and they
// are the same files the image build puts in the apkovl. tests/test_package_paths.js
// is what keeps that equality from being an accident, and the reason none of them
// is package content is recorded there and in the files themselves.
const apkovl_services = [
    'web888-install', 'sdrd', 'gps-link'
].map(name => ({
    name,
    path: 'etc/init.d/' + name,
    runlevel: name === 'web888-install'? 'boot' : 'default',
    link: `etc/runlevels/${name === 'web888-install'? 'boot' : 'default'}/${name}`,
    text: fs.readFileSync(path.join(__dirname, '..', 'packaging/apkovl/etc/init.d', name))
}));

// the state that decides whether an update has anything to write in /etc
const current_etc = Object.fromEntries(apkovl_services.flatMap(service => [
    [ service.path, service.text ],
    // rc-update writes a symlink; only its presence is the state that matters
    // here, so the harness gives it a plain file
    [ service.link, '/etc/init.d/' + service.name + '\n' ]
]));

function package_release(date, options = {}) {
    const [ year, month, day ] = date.split('-');
    const version = `${year}.${Number(month) * 100 + Number(day)}`;
    return {
        metadata: { date, changes: [`Mock package ${date}`], ...options.metadata },
        filename: `web888-server-${version}-r0.apk`,
        archive: apk([
            [ '.PKGINFO', `pkgname = web888-server\npkgver = ${version}-r0\narch = armv7\n` ],
            [ 'usr/bin/websdr.bin', `binary ${date}\n` ]
        ]),
        ...options
    };
}
async function waitFor(predicate, label) {
    const deadline = Date.now() + 20000;
    while (Date.now() < deadline) {
        if (serverProcess && (serverProcess.exitCode !== null || serverProcess.signalCode !== null))
            throw new Error(`native server exited while ${label}\n${output}`);
        if (await predicate())
            return;
        await new Promise(resolve => setTimeout(resolve, 100));
    }
    throw new Error(`timed out ${label}\n${output}`);
}

// the server binds the wildcard on both families, so the port has to be free
// there too: a port held only on another interface is taken by the time the
// server gets it
async function unusedPort() {
    const probe = net.createServer();
    await new Promise((resolve, reject) => {
        probe.once('error', reject);
        probe.listen(0, resolve);
    });
    const port = probe.address().port;
    await new Promise(resolve => probe.close(resolve));
    return port;
}

async function stop() {
    if (page) {
        await page.close();
        page = null;
    }
    if (serverProcess && serverProcess.pid &&
            serverProcess.exitCode === null && serverProcess.signalCode === null) {
        const child = serverProcess;
        await new Promise(resolve => {
            const timer = setTimeout(() => child.kill('SIGKILL'), 2000);
            child.once('exit', () => {
                clearTimeout(timer);
                resolve();
            });
            child.kill('SIGTERM');
        });
    }
    serverProcess = null;
    if (fixture) {
        await new Promise(resolve => fixture.server.close(resolve));
        fixture = null;
    }
}

// 'etc' is what the card's apkovl would have restored before this run: a release
// onto an image that already carries the package's boot service, and a release
// onto one that carries an older copy of it, are different decisions and both
// have to be checkable without a receiver.
async function start({ config = {}, automatic = false, releases = catalog(), etc = {}, ...mock } = {}) {
    await stop();
    for (const name of ['update', 'config', 'etc', 'packages', 'websdr.bin', 'release-marker.txt', 'reboots']) {
        fs.rmSync(path.join(root, name), { recursive: true, force: true });
    }
    fs.mkdirSync(path.join(root, 'update'));
    fs.mkdirSync(path.join(root, 'config'));
    fs.writeFileSync(path.join(root, 'config', 'sentinel.conf'), 'local configuration\n');
    // The update writes the boot service into the /etc the next boot reads, and
    // renames it into place, so the directory has to exist either way.
    fs.mkdirSync(path.join(root, 'etc', 'init.d'), { recursive: true });
    for (const [ name, contents ] of Object.entries(etc)) {
        const target = path.join(root, name);
        fs.mkdirSync(path.dirname(target), { recursive: true });
        fs.writeFileSync(target, contents);
    }
    const admin = {
        ...JSON.parse(originalConfig),
        admin_password: '',
        admin_auto_login: true,
        update_channel: true,
        update_check: false,
        update_install: false,
        update_reboot: false,
        ...config
    };
    if (config.update_channel === null)
        delete admin.update_channel;
    fs.writeFileSync(configPath, JSON.stringify(admin));
    fixture = createUpdateFixture({ releases, ...mock });
    await new Promise((resolve, reject) => {
        fixture.server.once('error', reject);
        fixture.server.listen(0, '127.0.0.1', resolve);
    });
    const port = await unusedPort();
    const fixturePort = fixture.server.address().port;
    output = '';
    serverProcess = spawn(binary, [], {
        env: {
            ...process.env,
            WEBSDR_HARNESS_PORT: String(port),
            WEBSDR_UPDATE_API_BASE: `http://127.0.0.1:${fixturePort}/api`,
            WEBSDR_UPDATE_ROOT: root,
            WEBSDR_REBOOT_EVENTS: rebootEvents,
            WEBSDR_UPDATE_AUTOMATIC: automatic ? '1' : '0'
        },
        stdio: ['ignore', 'pipe', 'pipe']
    });
    serverProcess.stdout.on('data', chunk => { output += chunk; });
    serverProcess.stderr.on('data', chunk => { output += chunk; });
    let spawnError;
    serverProcess.once('error', error => { spawnError = error; });
    const base = `http://127.0.0.1:${port}/`;
    await waitFor(async () => {
        if (spawnError)
            throw spawnError;
        // Startup connection refusals are expected until the listener is ready.
        try {
            return (await fetch(`${base}status`)).ok;
        } catch (error) {
            if (error.cause?.code !== 'ECONNREFUSED')
                throw error;
            return false;
        }
    }, 'waiting for HTTP listener');
    assert(output.includes('native harness host'));
    page = await browser.newPage();
    await page.addInitScript(() => {
        // record the order the server receives the updater commands in, which is
        // what a channel change or an install depends on
        window.testCommands = [];
        const original_send = WebSocket.prototype.send;
        WebSocket.prototype.send = function(message) {
            if (typeof message == 'string' &&
                    (message.startsWith('SET save_') || message.startsWith('SET force_') ||
                        message.startsWith('SET release_'))) {
                window.testCommands.push(message.slice(4).split(' ')[0] +
                    (message.includes('_frag=') ? '(fragment)' : ''));
                if (window.testCommands.length > 60)
                    window.testCommands.shift();
            }
            return original_send.apply(this, arguments);
        };
    });
    await page.goto(`${base}admin`, { waitUntil: 'domcontentloaded' });
    await page.waitForFunction(() => window.adm && typeof update_status_cb === 'function' &&
        document.getElementById('id-nav-update'));
    await page.evaluate(() => {
        window.testUpdateStatuses = [];
        const original = update_status_cb;
        update_status_cb = status => {
            window.testUpdateStatuses.push(status);
            original(status);
        };
        document.getElementById('id-nav-update').click();
    });
    await page.waitForSelector('.id-update-primary-action');
}

async function statusAfter(command, action) {
    await page.evaluate(({ command, action }) => {
        window.testUpdateStatuses = [];
        if (action === 'primary')
            update_primary_cb();
        else if (action === 'duplicate-install') {
            ext_send('SET force_check=1 force_build=1 force_reboot=0');
            ext_send('SET force_check=1 force_build=1 force_reboot=1');
        } else if (command)
            ext_send(command);
    }, { command, action });
    let status;
    await waitFor(async () => {
        await page.evaluate(() => ext_send('SET update_status'));
        status = await page.evaluate(requireStart => {
            const statuses = window.testUpdateStatuses;
            const start = statuses.findIndex(value => value.message === 'Getting latest release information');
            if (requireStart && start < 0)
                return null;
            return statuses.slice(requireStart ? start + 1 : 0)
                .filter(value => value.last_check).pop();
        }, !!(command || action));
        return status && !status.in_progress;
    }, `waiting for updater completion: ${command || 'automatic startup'}`);
    return status;
}

const check = () => statusAfter('SET force_check=1 force_build=0');
const install = (reboot = false) =>
    statusAfter(`SET force_check=1 force_build=1 force_reboot=${reboot ? 1 : 0}`);
const file = name => path.join(root, name);
const exists = name => fs.existsSync(file(name));
const downloads = () => fixture.stats.primary + fixture.stats.mirror;

async function assertInstalled(date, reboots = 0) {
    assert.strictEqual(fs.readFileSync(file('websdr.bin'), 'utf8'), `binary ${date}\n`);
    assert.strictEqual(fs.readFileSync(file('release-marker.txt'), 'utf8'), date);
    assert.strictEqual(fs.readFileSync(file('config/sentinel.conf'), 'utf8'), 'local configuration\n');
    assert.strictEqual(exists('reboots') ? fs.readFileSync(rebootEvents, 'utf8') : '',
        'reboot\n'.repeat(reboots));
    if (reboots) {
        // The reboot is seen here through a file the server writes, and the
        // install that precedes it through a pipe this process reads. They are
        // not synchronized: a run on 2027-01-01 failed this assert because the
        // reboot event was already on disk when the line saying the build
        // finished had not reached `output` yet. Wait for both lines to have
        // arrived, then judge the order they were written in.
        await waitFor(() => output.includes('UPDATE: build took') &&
                output.includes('native harness: reboot ignored'),
            'both the install completion and the reboot to reach the log');
        const installed = output.indexOf('UPDATE: build took');
        const rebooted = output.indexOf('native harness: reboot ignored');
        assert(installed >= 0 && rebooted > installed, 'reboot must follow completed install');
    }
}

function assertNotInstalled() {
    assert(!exists('websdr.bin'), 'failed/check-only update must not install');
    assert(!exists('release-marker.txt'));
    assert(!exists('reboots'), 'failed/check-only update must not reboot');
    assert.strictEqual(fs.readFileSync(file('config/sentinel.conf'), 'utf8'), 'local configuration\n');
}

async function sent_commands() {
    if (!page)
        return '<no page>';
    try {
        return (await page.evaluate(() => window.testCommands.join(' '))) || '<none>';
    } catch (error) {
        return `<unavailable: ${error.message}>`;
    }
}

let passed = 0;
async function test(name, run) {
    try {
        await run();
        passed++;
        console.log(`PASS ${name}`);
    } catch (error) {
        throw new Error(`${name}: ${error.stack}\nsent: ${await sent_commands()}\n${output}`);
    }
}

(async () => {
    try {
        browser = await chromium.launch({ headless: true });
        await test('missing channel defaults to Alpha; check never downloads or installs', async () => {
            await start({ config: { update_channel: null, update_install: true, update_reboot: true } });
            const status = await check();
            assert.strictEqual(status.release_date, '2099-01-03');
            assert.strictEqual(status.fail_reason, 0);
            assert(fixture.stats.requests.some(request => request.path === '/api/releases/latest'));
            assert.strictEqual(downloads(), 0);
            assertNotInstalled();
        });
        await test('Stable selects only explicit stable:true; channel switch rechecks Alpha', async () => {
            await start({ config: { update_channel: false } });
            assert.strictEqual((await check()).release_date, '2099-01-01');
            assert(fixture.stats.requests.some(request =>
                request.path === '/api/releases/latest?stable=true'));
            await page.evaluate(() => update_channel_cb('adm.update_channel', 0, false));
            await waitFor(() => fixture.stats.requests.some(request =>
                request.path === '/api/releases/latest'), 'waiting for Alpha channel recheck');
            assert.strictEqual((await statusAfter()).release_date, '2099-01-03');
            assertNotInstalled();
        });
        await test('channel switch waits for a fragmented configuration save', async () => {
            // a large configuration is sent to the server in pieces, so this is the
            // deterministic version of the save that a channel change depends on
            const padding = {};
            for (let index = 0; index < 30; index++)
                padding[`test_padding_${index}`] = 'x'.repeat(500);
            await start({ config: { update_channel: false, ...padding } });
            assert.strictEqual((await check()).release_date, '2099-01-01');
            await page.evaluate(() => update_channel_cb('adm.update_channel', 0, false));
            await waitFor(() => fixture.stats.requests.some(request =>
                request.path === '/api/releases/latest'), 'waiting for Alpha channel recheck');
            assert.strictEqual((await statusAfter()).release_date, '2099-01-03');
            assertNotInstalled();
        });
        await test('manual install works with Auto install off; Restart UI safely requests reboot', async () => {
            await start();
            await check();
            const status = await statusAfter(null, 'primary');
            assert.strictEqual(status.fail_reason, 0);
            assert.strictEqual(status.restart_required, 1);
            await assertInstalled('2099-01-03');
            await page.waitForFunction(() => update_primary_mode === 'restart');
            await page.evaluate(() => update_primary_cb());
            await waitFor(() => exists('reboots'), 'waiting for mocked Restart');
            await assertInstalled('2099-01-03', 1);
        });
        await test('manual install-and-reboot occurs only after successful installation', async () => {
            await start();
            assert.strictEqual((await install(true)).fail_reason, 0);
            await assertInstalled('2099-01-03', 1);
        });
        await test('overlapping install request is ignored, including its reboot request', async () => {
            await start({ delayMs: 250 });
            assert.strictEqual((await statusAfter(null, 'duplicate-install')).fail_reason, 0);
            assert.strictEqual(fixture.stats.latest, 1);
            assert.strictEqual(downloads(), 1);
            await assertInstalled('2099-01-03');
        });
        await test('wrapped release JSON is accepted', async () => {
            await start({ wrapped: true });
            assert.strictEqual((await install()).fail_reason, 0);
            await assertInstalled('2099-01-03');
        });
        await test('Stable never falls back to unmarked, false, or string-true releases', async () => {
            const releases = catalog();
            delete releases['20990101'];
            releases['20990104'] = release('2099-01-04',
                { metadata: { date: '2099-01-04', stable: 'true' } });
            await start({ releases, config: { update_channel: false } });
            assert.strictEqual((await install(true)).fail_reason, 5);
            assert.strictEqual(downloads(), 0);
            assertNotInstalled();
        });
        await test('verified cached package avoids network downloads', async () => {
            const releases = catalog();
            await start({ releases });
            fs.writeFileSync(file(`update/${releases['20990103'].filename}`),
                releases['20990103'].archive);
            assert.strictEqual((await install()).fail_reason, 0);
            assert.strictEqual(downloads(), 0);
            await assertInstalled('2099-01-03');
        });
        await test('corrupt cached package is replaced, not trusted', async () => {
            await start();
            fs.writeFileSync(file('update/fixture-2099-01-03.zip'), 'corrupt cache');
            assert.strictEqual((await install()).fail_reason, 0);
            assert.strictEqual(downloads(), 1);
            await assertInstalled('2099-01-03');
        });
        await test('primary retries three times, then falls back to mirror', async () => {
            const releases = catalog();
            releases['20990103'].primaryStatus = 503;
            await start({ releases });
            assert.strictEqual((await install()).fail_reason, 0);
            assert.strictEqual(fixture.stats.primary, 3);
            assert.strictEqual(fixture.stats.mirror, 1);
            await assertInstalled('2099-01-03');
        });
        await test('interrupted transfer resumes with Range and verifies full checksum', async () => {
            const releases = catalog();
            releases['20990103'].archive = zip([
                ['websdr.bin', 'binary 2099-01-03\n'],
                ['release-marker.txt', '2099-01-03'],
                ['padding', 'x'.repeat(32768)]
            ]);
            releases['20990103'].interruptOnce = true;
            await start({ releases });
            assert.strictEqual((await install()).fail_reason, 0);
            assert(fixture.stats.requests.some(request => request.range === 'bytes=8192-'));
            await assertInstalled('2099-01-03');
        });
        await test('server rejecting Range restarts the interrupted transfer from zero', async () => {
            const releases = catalog();
            releases['20990103'].archive = zip([
                ['websdr.bin', 'binary 2099-01-03\n'],
                ['release-marker.txt', '2099-01-03'],
                ['padding', 'x'.repeat(32768)]
            ]);
            releases['20990103'].interruptOnce = true;
            releases['20990103'].ignoreRange = true;
            await start({ releases });
            assert.strictEqual((await install()).fail_reason, 0);
            const requests = fixture.stats.requests.filter(request => request.path.includes('/downloads/'));
            assert.deepStrictEqual(requests.map(request => request.range), [null, 'bytes=8192-', null]);
            await assertInstalled('2099-01-03');
        });
        for (const failure of ['unavailable', 'checksum', 'invalid zip', 'path traversal']) {
            await test(`${failure} fails without installation or reboot`, async () => {
                const releases = catalog();
                const latest = releases['20990103'];
                if (failure === 'unavailable') {
                    latest.primaryStatus = latest.mirrorStatus = 503;
                } else if (failure === 'checksum') {
                    latest.corrupt = true;
                } else if (failure === 'invalid zip') {
                    latest.archive = Buffer.from('not a ZIP, but its checksum matches');
                } else {
                    latest.archive = zip([['../escaped', 'must not extract']]);
                }
                await start({ releases });
                assert.strictEqual((await install(true)).fail_reason,
                    failure === 'unavailable' || failure === 'checksum' ? 6 : 8);
                if (failure === 'unavailable' || failure === 'checksum') {
                    assert.strictEqual(fixture.stats.primary, 3);
                    assert.strictEqual(fixture.stats.mirror, 3);
                }
                assertNotInstalled();
                assert(!fs.existsSync(path.join(root, '..', 'escaped')));
            });
        }
        for (const [name, mock] of [
            ['malformed JSON', { metadata: '{' }],
            ['HTTP error', { metadataStatus: 503 }],
            ['missing downloads', { metadata: JSON.stringify({ date: '2099-01-03' }) }],
            ['unsafe filename', { download: { filename: '../bad.zip' } }],
            ['invalid checksum', { download: { sha256: 'invalid' } }],
            ['invalid URL', { download: { link: 'file:///etc/passwd' } }]
        ]) {
            await test(`${name} rejects metadata before downloading or rebooting`, async () => {
                const releases = catalog();
                if (mock.download)
                    releases['20990103'].download = mock.download;
                await start({ releases, ...(mock.download ? {} : mock) });
                assert.strictEqual((await install(true)).fail_reason, 5);
                assert.strictEqual(downloads(), 0);
                assertNotInstalled();
            });
        }
        await test('extraction failure reports an error and never reboots', async () => {
            const releases = catalog();
            releases['20990103'].archive = zip([['blocked/file', 'cannot install']]);
            await start({ releases });
            fs.writeFileSync(file('blocked'), 'not a directory');
            assert.strictEqual((await install(true)).fail_reason, 8);
            assertNotInstalled();
        });
        await test('exact same version is not offered as a new update', async () => {
            const releases = catalog();
            await start({ releases });
            const running = await check();
            const date = `${running.vmaj}-${String(Math.floor(running.vmin / 100)).padStart(2, '0')}-` +
                String(running.vmin % 100).padStart(2, '0');
            for (const key of Object.keys(releases))
                delete releases[key];
            releases[date.replace(/-/g, '')] = release(date);
            const status = await check();
            assert.strictEqual(status.pmaj, status.vmaj);
            assert.strictEqual(status.pmin, status.vmin);
            assert.strictEqual(await page.evaluate(() => update_primary_mode), 'check');
            assert.strictEqual(downloads(), 0);
            assertNotInstalled();
        });
        await test('same/older release check reports no update; explicit install allows downgrade', async () => {
            const releases = { '20000101': release('2000-01-01') };
            await start({ releases });
            const status = await check();
            assert(status.pmaj < status.vmaj);
            assert.strictEqual(downloads(), 0);
            assertNotInstalled();
            assert.strictEqual((await install()).fail_reason, 0);
            await assertInstalled('2000-01-01');
        });
        await test('Previous Releases filters to cached packages; selected release installs from SD', async () => {
            const releases = catalog();
            const previous = releases['20990101'];
            previous.filename = 'web-888-alpine-3.20-armv7-20990101.zip';
            await start({ releases, config: { update_channel: false } });
            fs.writeFileSync(file(previous.filename), previous.archive);
            await page.evaluate(() => update_previous_releases_cb());
            await page.waitForFunction(() => Object.keys(update_release_catalog).length === 1);
            assert.deepStrictEqual(await page.evaluate(() => Object.keys(update_release_catalog)),
                ['20990101']);
            assert.strictEqual((await statusAfter('SET release_install date=20990101 reboot=1')).fail_reason, 0);
            assert.strictEqual(downloads(), 0);
            assert(fixture.stats.requests.some(request => request.path === '/api/releases/20990101'));
            await assertInstalled('2099-01-01', 1);
        });
        // A release that is an apk package is written onto the card and left
        // there: the reboot applies it, because the RAM disk holding every
        // program on this receiver is rebuilt at every boot. apk, rc-update and
        // lbu belong to the receiver, so a harness run skips those steps and runs
        // the file steps for real. What is pinned here is the part a harness can
        // decide -- what the card is left carrying for the next boot, that the
        // boot service the next boot needs is in place before the package is, and
        // that nothing was unpacked around any of it. Whether a boot really reads
        // it back is checked on a bench, not here.
        await test('package release is published to the card for the next boot, not unpacked', async () => {
            const releases = { '20990101': package_release('2099-01-01',
                { metadata: { date: '2099-01-01', stable: true } }) };
            await start({ releases, config: { update_channel: false, update_install: true } });

            const status = await install();
            assert.strictEqual(status.fail_reason, 0, output);
            assert.strictEqual(status.release_filename, 'web888-server-2099.101-r0.apk');
            assert.strictEqual(downloads(), 1);

            // the download is verified where every other release is downloaded
            const downloaded = 'update/web888-server-2099.101-r0.apk';
            assert(exists(downloaded), 'package release was not downloaded:\n' + output);

            // ... and published where the next boot can read it
            const packages = path.join(root, 'packages');
            assert(fs.existsSync(path.join(packages, 'web888-server-2099.101-r0.apk')),
                'package release did not reach the card:\n' + output);

            // The services the next boot reads. None of them is in the package: a
            // path a package owns is invisible to the 'apk audit --backup' list
            // that 'lbu commit' builds the apkovl from, and openrc does not start a
            // service that was not in /etc/init.d when it cached its dependency
            // tree. An image older than these files has no copy either, so the
            // update writes the ones compiled into this binary: byte for byte the
            // files the image build installs.
            for (const service of apkovl_services) {
                assert(exists(service.path), `the update left no ${service.path}:\n` + output);
                assert(fs.readFileSync(file(service.path)).equals(service.text),
                    `${service.path} is not the file the image build installs`);
                assert.strictEqual(fs.statSync(file(service.path)).mode & 0o777, 0o755,
                    `${service.path} is not executable`);

                // Written under another name and renamed, so what the card is
                // saved with is either the whole service or the one that was there
                // before: a truncated copy of this file is a boot with no receiver.
                assert(!exists(service.path + '.new'),
                    `the staged copy of ${service.path} was left behind`);

                // the programs only the receiver has were not run on this machine
                for (const skipped of [ `rc-update add ${service.name} ${service.runlevel}`,
                        'lbu add ' + service.path ])
                    assert(output.includes(`native harness does not run '${skipped}`),
                        `the harness did not skip '${skipped}'`);
            }
            assert(output.includes("native harness does not run 'lbu commit -d"),
                'the harness did not skip the one save of /etc');

            // /etc is saved once, not once per service: each save rewrites the
            // archive on the card, and the card is what wears out
            // one save of /etc for the whole set of scripts, not one per service
            assert.strictEqual((output.match(/lbu commit -d/g) || []).length, 1,
                'the update saved /etc more than once:\n' + output);

            // Nothing names the package in /etc/apk. The boot installs the world
            // list without --allow-untrusted, and an unsigned package in it takes
            // every other package down with it, so an update must never write one.
            assert(!exists('etc/apk/world'), 'the update added the package to /etc/apk/world');
            assert(!exists('etc/apk/repositories'), 'the update edited the repository list');

            // nothing was unpacked onto the card, which is what the zip path does
            assert(!exists('release-marker.txt'), 'a package release was unpacked like an image');
            assert(!exists('websdr.bin'), 'a package release was unpacked like an image');

            // the running receiver is still the one that booted, and the package
            // on the card is newer, so the UI has to say a reboot is owed
            assert.strictEqual(status.restart_required, 1,
                'a package release must report that a reboot activates it');

            // A second update leaves exactly one package on the card: the boot
            // service takes the last file its glob matches, so a card holding two
            // would make which receiver boots depend on what an earlier update
            // happened to leave behind.
            releases['20990102'] = package_release('2099-01-02',
                { metadata: { date: '2099-01-02', stable: true } });
            assert.strictEqual((await install()).fail_reason, 0, output);
            assert.deepStrictEqual(fs.readdirSync(packages), [ 'web888-server-2099.102-r0.apk' ],
                'the previous package is still on the card');
        });

        // An image built with the package already has these services, because the
        // image build puts them in the apkovl. Such a receiver takes the new apk and
        // nothing else: rewriting /etc and re-saving the card's copy of it on every
        // update would wear at the card for no reason.
        await test('a release onto an image that already has the services changes only the card', async () => {
            const releases = { '20990101': package_release('2099-01-01',
                { metadata: { date: '2099-01-01', stable: true } }) };
            await start({ releases, config: { update_channel: false, update_install: true },
                etc: current_etc });

            assert.strictEqual((await install()).fail_reason, 0, output);
            assert(fs.existsSync(path.join(root, 'packages', 'web888-server-2099.101-r0.apk')),
                'the package did not reach the card:\n' + output);

            // No enable steps at all -- not even the ones a harness can run -- so
            // nothing wrote /etc and nothing asked for it to be saved.
            for (const service of apkovl_services) {
                assert(!exists(service.path + '.new'), `${service.path} was rewritten for nothing`);
                for (const not_run of [ `rc-update add ${service.name} ${service.runlevel}`,
                        'lbu add ' + service.path, 'lbu commit -d' ])
                    assert(!output.includes(not_run),
                        `the update ran '${not_run}' on an image that has it`);
            }
        });

        // The scripts are versioned with the server that carries them, so an update
        // also carries changed scripts to a receiver whose image has older ones --
        // and they have to arrive before the package that needs them. One older
        // script out of three is enough to make the update rewrite all of them and
        // save /etc once.
        await test('an older service is replaced before the package is published', async () => {
            const releases = { '20990101': package_release('2099-01-01',
                { metadata: { date: '2099-01-01', stable: true } }) };
            const older = Object.assign({}, current_etc,
                { 'etc/init.d/sdrd': '#!/sbin/openrc-run\n# sdrd as the image shipped it\n' });

            await start({ releases, config: { update_channel: false, update_install: true },
                etc: older });

            assert.strictEqual((await install()).fail_reason, 0, output);
            for (const service of apkovl_services) {
                assert(fs.readFileSync(file(service.path)).equals(service.text),
                    `the image\'s older ${service.path} was not replaced:\n` + output);
                assert(output.includes(`rc-update add ${service.name} ${service.runlevel}`),
                    `${service.path} was replaced but not enabled:\n` + output);
                assert(!exists(service.path + '.new'),
                    `the staged copy of ${service.path} was left behind`);
            }
            assert.strictEqual((output.match(/lbu commit -d/g) || []).length, 1,
                'replacing the services saved /etc more than once');
        });

        await test('a release named like a package but not one is refused, not downloaded', async () => {
            const releases = { '20990101': {
                ...package_release('2099-01-01', { metadata: { date: '2099-01-01', stable: true } }),
                filename: 'payload.apk'
            } };
            await start({ releases, config: { update_channel: false, update_install: true } });
            const status = await install();
            assert.strictEqual(status.fail_reason, 5, 'payload.apk must not reach an installer');
            assert.strictEqual(downloads(), 0);
            assertNotInstalled();
            assert(!exists('packages'), 'a refused release was published to the card');
            for (const service of apkovl_services)
                assert(!exists(service.path), `a refused release wrote ${service.path}`);
        });
        for (const policy of [
            { name: 'disabled', config: {}, installed: false, downloaded: false },
            { name: 'download only', config: { update_check: true }, installed: false, downloaded: true },
            { name: 'install without reboot', config: { update_install: true }, installed: true, downloaded: true },
            { name: 'install and reboot', config: { update_install: true, update_reboot: true },
                installed: true, downloaded: true }
        ]) {
            await test(`automatic startup policy: ${policy.name}`, async () => {
                await start({ automatic: true, config: policy.config });
                const status = await statusAfter();
                assert.strictEqual(status.fail_reason, 0);
                assert.strictEqual(downloads() > 0, policy.downloaded);
                assert.strictEqual(exists('update/fixture-2099-01-03.zip'), policy.downloaded);
                if (policy.installed)
                    await assertInstalled('2099-01-03', policy.config.update_reboot ? 1 : 0);
                else
                    assertNotInstalled();
            });
        }
        await test('automatic download failure is reported; no install or reboot', async () => {
            const releases = catalog();
            releases['20990103'].primaryStatus = releases['20990103'].mirrorStatus = 503;
            await start({ automatic: true, releases, config: { update_check: true, update_reboot: true } });
            assert.strictEqual((await statusAfter()).fail_reason, 6);
            assertNotInstalled();
        });
        await test('automatic install failure never requests reboot', async () => {
            const releases = catalog();
            releases['20990103'].corrupt = true;
            await start({ automatic: true, releases, config: { update_install: true, update_reboot: true } });
            assert.strictEqual((await statusAfter()).fail_reason, 6);
            assertNotInstalled();
        });
        await test('automatic same/older release never downloads, installs, or reboots', async () => {
            await start({
                automatic: true,
                releases: { '20000101': release('2000-01-01') },
                config: { update_check: true, update_install: true, update_reboot: true }
            });
            assert.strictEqual((await statusAfter()).fail_reason, 0);
            assert.strictEqual(downloads(), 0);
            assertNotInstalled();
        });
        console.log(`native updater integration: ${passed} scenarios passed`);
    } finally {
        try {
            await stop();
            if (browser)
                await browser.close();
        } finally {
            fs.writeFileSync(configPath, originalConfig);
            fs.rmSync(root, { recursive: true, force: true });
        }
    }
})().catch(error => {
    console.error(error.stack || error);
    process.exitCode = 1;
});
