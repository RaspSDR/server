// The admin UI uploads the station photo (/PIX) and a DX list (/DX) as
// XMLHttpRequest FormData carrying a one-time authkey taken from the admin web
// socket. Both endpoints parse the multipart body by hand and reject bodies
// that are not the expected file type, so they need a client that behaves like
// the real admin page: a Node-side POST cannot obtain the authkey.
//
// Run with: node tests/native_upload_test.js --binary build-native/websdr.bin

const assert = require('assert');
const fs = require('fs');
const net = require('net');
const path = require('path');
const { spawn } = require('child_process');
const { chromium } = require('playwright');

const binaryArgument = process.argv.indexOf('--binary');
if (binaryArgument < 0 || !process.argv[binaryArgument + 1])
    throw new Error('usage: node tests/native_upload_test.js --binary <native websdr.bin>');
const binary = path.resolve(process.argv[binaryArgument + 1]);
assert(fs.readFileSync(binary).includes(Buffer.from('native harness: reboot ignored')),
    'upload tests require a native harness binary, never a production binary');

// DIR_CFG of a native build is <build directory>/config
const configDir = path.join(path.dirname(binary), 'config');
const configFiles = ['admin.json', 'dx.json', 'photo.upload', 'upload.dx.json'];
const savedConfig = new Map(configFiles.map(name => {
    const file = path.join(configDir, name);
    return [name, fs.existsSync(file) ? fs.readFileSync(file) : null];
}));

// the server only checks the JPEG markers, so a JFIF header and an EOI tail
// with filler between them are enough to be accepted
const jpeg = Buffer.concat([
    Buffer.from([0xff, 0xd8, 0xff, 0xe0, 0x00, 0x10]), Buffer.from('JFIF\0'),
    Buffer.alloc(64, 0x20), Buffer.from([0xff, 0xd9])
]);
const png = Buffer.concat([
    Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]), Buffer.alloc(64)
]);
const dxJson = JSON.stringify({ dx: [] });

let browser, page, serverProcess, output = '';

function writeConfig(name, content) {
    fs.writeFileSync(path.join(configDir, name), content);
}

function removeConfig(name) {
    fs.rmSync(path.join(configDir, name), { force: true });
}

function restoreConfig() {
    for (const [name, content] of savedConfig) {
        if (content === null)
            removeConfig(name);
        else
            writeConfig(name, content);
    }
}

async function stop() {
    if (browser) {
        await browser.close();
        browser = null;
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

async function start() {
    const admin = {
        ...JSON.parse(fs.readFileSync(path.join(configDir, 'admin.json'))),
        admin_password: '',
        admin_auto_login: true
    };
    writeConfig('admin.json', JSON.stringify(admin));
    removeConfig('photo.upload');
    removeConfig('upload.dx.json');

    const port = await unusedPort();
    output = '';
    serverProcess = spawn(binary, [], {
        env: { ...process.env, WEBSDR_HARNESS_PORT: String(port) },
        stdio: ['ignore', 'pipe', 'pipe']
    });
    serverProcess.stdout.on('data', chunk => { output += chunk; });
    serverProcess.stderr.on('data', chunk => { output += chunk; });

    const base = `http://127.0.0.1:${port}/`;
    await waitFor(async () => {
        try {
            return (await fetch(`${base}status`)).ok;
        } catch (error) {
            if (error.cause?.code !== 'ECONNREFUSED')
                throw error;
            return false;
        }
    }, 'waiting for the harness to listen');

    browser = await chromium.launch();
    page = await browser.newPage();
    await page.goto(`${base}admin`, { waitUntil: 'domcontentloaded' });
    await page.waitForFunction(() => window.adm && typeof kiwi_ajax_send === 'function' &&
        typeof ext_get_authkey === 'function');

    // the authkey request has to wait for the extension socket to be open and
    // for the server configuration to have reached the page
    await waitFor(async () => {
        const key = await authkey();
        return key !== null;
    }, 'waiting for the admin page to be ready');
    return base;
}

// the server frees current_authkey as soon as one upload has used it, so every
// request needs a fresh one
async function authkey() {
    return page.evaluate(() => new Promise(resolve => {
        try {
            ext_get_authkey(key => resolve(key));
        } catch (error) {
            resolve(null);
        }
        setTimeout(() => resolve(null), 2000);
    }));
}

async function browserUpload(url, field, fileName, bytes) {
    const key = await authkey();
    assert(key, `no authkey available for ${url}`);
    return page.evaluate(({ url, field, fileName, bytes, key }) => new Promise(resolve => {
        const data = new FormData();
        data.append(field, new File([Uint8Array.from(bytes)], fileName));
        kiwi_ajax_send(data, `${url}?${key}`, obj => resolve(obj));
        setTimeout(() => resolve({ AJAX_error: 'timeout' }), 15000);
    }), { url, field, fileName, bytes: Array.from(bytes), key });
}

async function rawUpload(url, body) {
    const key = await authkey();
    assert(key, `no authkey available for ${url}`);
    const response = await fetch(`${url}?${key}`, {
        method: 'PUT',
        headers: { 'Content-Type': 'text/plain' },
        body
    });
    assert(response.ok, `${url} raw upload returned ${response.status}`);
    return response.json();
}

const photoFile = path.join(configDir, 'photo.upload');

async function main() {
    const base = await start();

    // a JPEG is accepted and reaches config/photo.upload unchanged
    let result = await browserUpload(`${base}PIX`, 'photo', 'test.jpg', jpeg);
    assert.strictEqual(result.r, 0, `jpeg upload: ${JSON.stringify(result)}\n${output}`);
    assert(fs.existsSync(photoFile), 'jpeg upload did not write photo.upload');
    assert(fs.readFileSync(photoFile).equals(jpeg), 'photo.upload does not match the uploaded bytes');

    // the marker check still rejects a file that is not a JPEG, and the
    // previous upload is left alone
    result = await browserUpload(`${base}PIX`, 'photo', 'test.png', png);
    assert.strictEqual(result.r, 2, `png upload: ${JSON.stringify(result)}`);
    assert(fs.readFileSync(photoFile).equals(jpeg), 'rejected upload changed photo.upload');

    // a body that is not multipart at all is reported instead of being used as
    // the file contents
    result = await rawUpload(`${base}PIX`, 'this is not a multipart body');
    assert.strictEqual(result.r, 3, `non-multipart upload: ${JSON.stringify(result)}`);
    assert(fs.readFileSync(photoFile).equals(jpeg), 'non-multipart upload changed photo.upload');

    // the authkey from a previous, already used upload must not be accepted
    result = await page.evaluate(({ base, bytes }) => new Promise(resolve => {
        const data = new FormData();
        data.append('photo', new File([Uint8Array.from(bytes)], 'test.jpg'));
        kiwi_ajax_send(data, `${base}PIX?stale-authkey`, obj => resolve(obj));
        setTimeout(() => resolve({ AJAX_error: 'timeout' }), 15000);
    }), { base, bytes: Array.from(jpeg) });
    assert.strictEqual(result.r, 1, `upload with a stale key: ${JSON.stringify(result)}`);

    // the DX import path parses the same kind of multipart body
    const dxFile = path.join(configDir, 'dx.json');
    removeConfig('dx.json');
    result = await browserUpload(`${base}DX`, 'json', 'dx.json', Buffer.from(dxJson));
    assert.strictEqual(result.rc, 0, `DX upload: ${JSON.stringify(result)}\n${output}`);
    assert(fs.existsSync(dxFile), 'DX upload did not write dx.json');
    assert(fs.readFileSync(dxFile, 'utf8') === dxJson, 'dx.json does not match the uploaded content');

    result = await rawUpload(`${base}DX`, 'this is not a multipart body');
    assert.strictEqual(result.rc, 3, `DX non-multipart: ${JSON.stringify(result)}`);

    console.log('native_upload_test: PIX jpeg/png/non-multipart/stale-key and DX upload/non-multipart passed');
}

main().then(async () => {
    restoreConfig();
    await stop();
}).catch(async error => {
    restoreConfig();
    await stop();
    console.error(error.message);
    process.exit(1);
});
