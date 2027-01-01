const crypto = require('crypto');
const fs = require('fs');
const http = require('http');
const path = require('path');
const zlib = require('zlib');

const crcTable = Array.from({ length: 256 }, (_, index) => {
    let value = index;
    for (let bit = 0; bit < 8; bit++)
        value = value & 1? (value >>> 1) ^ 0xedb88320:value >>> 1;
    return value >>> 0;
});

function crc32(buffer) {
    let value = 0xffffffff;
    for (const byte of buffer)
        value = (value >>> 8) ^ crcTable[(value ^ byte) & 0xff];
    return (value ^ 0xffffffff) >>> 0;
}

function zip(entries) {
    const records = [];
    const directory = [];
    let offset = 0;
    for (const [name, value] of entries) {
        const filename = Buffer.from(name);
        const data = Buffer.from(value);
        const crc = crc32(data);
        const local = Buffer.alloc(30);
        local.writeUInt32LE(0x04034b50, 0);
        local.writeUInt16LE(20, 4);
        local.writeUInt32LE(crc, 14);
        local.writeUInt32LE(data.length, 18);
        local.writeUInt32LE(data.length, 22);
        local.writeUInt16LE(filename.length, 26);
        records.push(local, filename, data);

        const central = Buffer.alloc(46);
        central.writeUInt32LE(0x02014b50, 0);
        central.writeUInt16LE(20, 4);
        central.writeUInt16LE(20, 6);
        central.writeUInt32LE(crc, 16);
        central.writeUInt32LE(data.length, 20);
        central.writeUInt32LE(data.length, 24);
        central.writeUInt16LE(filename.length, 28);
        central.writeUInt32LE(offset, 42);
        directory.push(central, filename);
        offset += local.length + filename.length + data.length;
    }

    const directorySize = directory.reduce((size, record) => size + record.length, 0);
    const end = Buffer.alloc(22);
    end.writeUInt32LE(0x06054b50, 0);
    end.writeUInt16LE(entries.length, 8);
    end.writeUInt16LE(entries.length, 10);
    end.writeUInt32LE(directorySize, 12);
    end.writeUInt32LE(offset, 16);
    return Buffer.concat([...records, ...directory, end]);
}

// An apk is a gzip stream holding a ustar archive whose first member is
// .PKGINFO, which is what the packager produces too. The fixture only has to be
// shaped like one: the native harness never runs the receiver's apk, so nothing
// here parses the members.
function tarMember(name, value, mode = 0o644) {
    const data = Buffer.from(value);
    const header = Buffer.alloc(512);

    header.write(name, 0, 100);
    header.write((mode & 0o7777).toString(8).padStart(7, '0') + '\0', 100, 8);
    header.write('0000000\0', 108, 8);                     // uid
    header.write('0000000\0', 116, 8);                     // gid
    header.write(data.length.toString(8).padStart(11, '0') + '\0', 124, 12);
    header.write('00000000000\0', 136, 12);                // mtime
    header.write('0', 156, 1);                             // regular file
    header.write('ustar\0', 257, 6);
    header.write('00', 263, 2);
    header.write('root', 265, 32);
    header.write('root', 297, 32);

    header.write('        ', 148, 8);
    let sum = 0;
    for (const byte of header)
        sum += byte;
    header.write(sum.toString(8).padStart(6, '0') + '\0 ', 148, 8);

    return Buffer.concat([header, data, Buffer.alloc((512 - (data.length % 512)) % 512)]);
}

function apk(entries) {
    const members = [];
    for (const [ name, value ] of entries)
        members.push(tarMember(name, value, name.endsWith('.sh') || name.includes('/bin/')? 0o755: 0o644));
    members.push(Buffer.alloc(1024));
    return zlib.gzipSync(Buffer.concat(members));
}

// One release in the shape the GitHub releases API answers with.
//
// The field names, the nesting and the fields nothing here reads are GitHub's own,
// because the server's parser is written against the real API: a fixture that
// invented a shorter shape would be testing the fixture. The dates are the ones a
// release would have, and the asset digest is computed from the bytes served, which
// is the agreement the update's checksum check is made against.
function github_release(release, id, base) {
    const assets = [];
    // the asset the release descriptor names, as distinct from the extras a
    // release can also carry: one host serves all of them
    const named = {
        name: release.download?.filename || release.filename,
        archive: release.archive
    };
    const digest = release.download?.sha256 !== undefined?
        `sha256:${release.download.sha256}`:
        `sha256:${crypto.createHash('sha256').update(release.archive).digest('hex')}`;

    assets.push(asset(named.name,
        release.download?.link || `${base}/downloads/${id}/${named.name}`,
        release.download?.noDigest ? undefined : digest, named.archive.length));

    for (const extra of release.assets || []) {
        const archive = extra.archive ?? release.archive;
        assets.push(asset(extra.name, extra.link || `${base}/downloads/${id}/${extra.name}`,
            extra.noDigest ? undefined :
                `sha256:${extra.sha256 ?? crypto.createHash('sha256').update(archive).digest('hex')}`,
            archive.length));
    }

    const iso = release.date.replace(/-/g, '');
    return {
        url: `${base}/releases/${release.tag || `web-888-${iso}`}`,
        html_url: `https://github.com/RaspSDR/server/releases/tag/${release.tag || `web-888-${iso}`}`,
        assets_url: `${base}/releases/${release.tag || `web-888-${iso}`}/assets`,
        upload_url: `https://uploads.github.com/repos/RaspSDR/server/releases/${id}/assets{?name,label}`,
        id: Number(iso),
        node_id: `RE_kwD${id}`,
        tag_name: release.tag || `web-888-${iso}`,
        target_commitish: 'master',
        name: `Web-888 firmware ${release.date}`,
        draft: release.draft === true,
        prerelease: release.prerelease === undefined ? true : release.prerelease,
        // GitHub's own timestamp; only read here when the tag names no date
        published_at: release.published_at || `${release.date}T00:26:41Z`,
        created_at: release.published_at || `${release.date}T00:26:41Z`,
        body: release.body ?? `Mock release ${release.date}`,
        assets
    };
}

function asset(name, browser_download_url, digest, size) {
    const value = {
        url: browser_download_url.replace('/downloads/', '/assets/'),
        name,
        label: null,
        content_type: name.endsWith('.apk')? 'application/vnd.api+zip' : 'application/zip',
        state: 'uploaded',
        node_id: `RA_kwD${name.length}`,
        download_count: 0,
        size,
        created_at: '2099-01-01T00:00:00Z',
        updated_at: '2099-01-01T00:00:00Z',
        browser_download_url
    };
    // The digest is what the server's checksum has to come from. Absent is a real
    // case worth being able to serve: an asset the server then has no way to
    // verify, which it must refuse instead of downloading.
    if (digest !== undefined)
        value.digest = digest;
    return value;
}

function createUpdateFixture({ releases, metadata, metadataStatus = 200, delayMs = 0 }) {
    const stats = { latest: 0, redirects: 0, downloads: 0, requests: [] };
    const server = http.createServer((request, response) => {
        const base = `http://127.0.0.1:${server.address().port}/api`;
        const url = new URL(request.url, base);
        // The browser harness uses this as its readiness probe. Keep it out of
        // stats.requests: asking whether the fixture is ready is not a release
        // API or asset request and must not change the counts under test.
        if (url.pathname === '/stats') {
            response.writeHead(200, { 'Content-Type': 'application/json' });
            response.end(JSON.stringify(stats));
            return;
        }
        stats.requests.push({ path: request.url, range: request.headers.range || null });

        // in the order GitHub returns a release list: newest created first
        const ids = Object.keys(releases).sort().reverse();
        const body = (id) => JSON.stringify(github_release(releases[id], id, base));

        if (url.pathname === '/api/releases' || url.pathname.startsWith('/api/releases/')) {
            stats.latest++;

            let result;
            if (url.pathname === '/api/releases') {
                // per_page is honored so a run asks for a bounded answer, like the
                // server does against the real API
                const perPage = Number(url.searchParams.get('per_page') || 30);
                result = `[${ids.slice(0, perPage).map(id => body(id)).join(',')}]`;
            }
            else if (url.pathname === '/api/releases/latest')
                // GitHub's definition: the newest release that is neither a draft
                // nor a prerelease, or 404 when there is none
                result = ids.map(id => ({ id, release: github_release(releases[id], id, base) }))
                    .filter(entry => !entry.release.draft && entry.release.prerelease === false)
                    .map(entry => body(entry.id))[0];
            else {
                const tag = url.pathname.split('/').pop();
                const id = ids.find(id => (releases[id].tag || `web-888-${id}`) === tag);
                result = id === undefined ? undefined : body(id);
            }

            const text = metadata === undefined ? result : metadata;
            setTimeout(() => {
                response.writeHead(text === undefined ? 404 : metadataStatus,
                    { 'Content-Type': 'application/json' });
                response.end(text ?? '{"message":"Not Found","documentation_url":"https://docs.github.com/rest"}');
            }, delayMs);
            return;
        }

        // /api/downloads/<release id>/<file name> is the asset url the release
        // names, and like GitHub's it answers with a redirect: the release page
        // says which file, not which host the file is sitting on this week. An
        // updater that cannot follow one has never downloaded a real release.
        const download = url.pathname.match(/^\/api\/downloads\/(\d{8})\/([^/]+)$/);
        if (download) {
            stats.redirects++;
            response.writeHead(302, { Location: `${base}/blobs/${download[1]}/${download[2]}` });
            response.end();
            return;
        }

        // /api/blobs/<release id>/<file name>: where those bytes actually are
        const blob = url.pathname.match(/^\/api\/blobs\/(\d{8})\/([^/]+)$/);
        const wanted = blob? blob[2] : null;
        const id = blob? blob[1] : undefined;
        if (wanted === null || id === undefined || !releases[id]) {
            response.writeHead(404);
            response.end();
            return;
        }

        const release = releases[id];
        const archive = (asset_by_name(release, wanted) ?? release).archive;
        stats.downloads++;
        // downloadStatus answers an error for the asset; downloadFailures limits
        // that to the first N requests, which is the difference between a link that
        // recovered on a retry and a source that never served the file at all.
        const failing = release.downloadStatus !== undefined &&
            stats.downloads <= (release.downloadFailures ?? Infinity);
        const status = failing ? release.downloadStatus : 200;
        if (status !== 200) {
            response.writeHead(status);
            response.end('fixture download unavailable');
            return;
        }

        const response_body = release.corrupt ?
            Buffer.from('checksum mismatch') : archive;
        const range = !release.ignoreRange && request.headers.range?.match(/^bytes=(\d+)-$/);
        const start = range ? Number(range[1]) : 0;
        response.writeHead(range ? 206 : 200, {
            'Content-Type': 'application/octet-stream',
            'Content-Length': response_body.length - start,
            ...(range ? { 'Content-Range': `bytes ${start}-${response_body.length - 1}/${response_body.length}` } : {})
        });
        if (release.interruptOnce && !range && stats.downloads === 1) {
            response.write(response_body.subarray(0, 8192));
            setTimeout(() => response.destroy(), 20);
            return;
        }
        response.end(response_body.subarray(start));
        return;
    });
    return { server, stats };
}

function asset_by_name(release, name) {
    for (const extra of release.assets || [])
        if (extra.name === name)
            return extra;
    return (release.download?.filename || release.filename) === name ? release : null;
}

module.exports = { zip, apk, createUpdateFixture };

if (require.main === module) {
    const root = process.env.WEBSDR_UPDATE_ROOT;
    const port = Number(process.env.WEBSDR_UPDATE_FIXTURE_PORT || 18074);
    if (!root || !path.isAbsolute(root))
        throw new Error('WEBSDR_UPDATE_ROOT must be an absolute path');

    fs.mkdirSync(path.join(root, 'config'), { recursive: true });
    fs.mkdirSync(path.join(root, 'update'), { recursive: true });
    fs.mkdirSync(path.join(root, 'etc', 'init.d'), { recursive: true });
    fs.mkdirSync(path.join(root, 'etc', 'runlevels', 'boot'), { recursive: true });
    fs.mkdirSync(path.join(root, 'etc', 'runlevels', 'default'), { recursive: true });
    fs.writeFileSync(path.join(root, 'config', 'sentinel.conf'), 'local configuration\n');
    for (const name of fs.readdirSync(path.join(root, 'update')))
        fs.rmSync(path.join(root, 'update', name), { force: true });
    fs.rmSync(path.join(root, 'websdr.bin'), { force: true });
    fs.rmSync(path.join(root, 'release-marker.txt'), { force: true });

    const { server } = createUpdateFixture({
        releases: {
            // A browser run that clicks Install writes under the update root the
            // harness is confined to (a generated build directory), not anywhere a
            // developer keeps files. The package is the asset an installed receiver
            // can update through the real release path.
            '20990101': {
                date: '2099-01-01',
                body: '- Fixture release for updater integration testing.',
                prerelease: false,
                filename: 'web888-server-2099.101-r0.apk',
                archive: apk([
                    ['.PKGINFO', 'pkgname = web888-server\npkgver = 2099.101-r0\narch = armv7\n'],
                    ['usr/bin/websdr.bin', 'fixture binary\n']
                ])
            }
        }
    });
    server.listen(port, '127.0.0.1');
}
