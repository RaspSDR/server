/*
 The programs the receiver runs are installed by packaging/build-apk.sh, and the
 paths the running server uses to find them are compiled from CMakeLists.txt. The
 two are in different files and only ever meet on a receiver, so a change to one
 quietly produces a receiver that starts and cannot decode.

 This pins them to each other: the destinations the packager writes have to be
 the paths DIR_BIN/ACARSDEC_BIN compile to, and the start scripts the package
 carries have to name the files the package installs. It also pins the other half
 of the same change -- that nothing looks for a program on the FAT partition,
 where a file has no version, no owner and no atomic replacement.
*/

const assert = require('assert');
const fs = require('fs');
const path = require('path');

const read = file => fs.readFileSync(file, 'utf8');

const cmakelists = read('CMakeLists.txt');
const packager = read('packaging/build-apk.sh');
const sdrd = read('packaging/apkovl/etc/init.d/sdrd');
const gps_link = read('packaging/apkovl/etc/init.d/gps-link');

//
// the compiled-in side
//

function cmakeAll(name)
{
    return [ ...cmakelists.matchAll(new RegExp('set\\(' + name + ' "([^"]*)"\\)', 'g')) ].map(m => m[1]);
}

// RUNTIME_BIN_DIR is set in both branches, and which branch produces the shipped
// binary is the whole question, so pin both rather than the first match
const bin_dirs = cmakeAll('RUNTIME_BIN_DIR');
assert.deepStrictEqual(bin_dirs, [ '${PROJECT_BINARY_DIR}', '/usr/bin' ],
    'the harness looks in its own build directory, the receiver in /usr/bin');
const dir_bin = bin_dirs[1];

// acarsdec is started by path, and that path has to be the one DIR_BIN names
// rather than a second copy of the same decision
assert(/ACARSDEC_BIN="\$\{RUNTIME_BIN_DIR\}\/acarsdec"/.test(cmakelists),
    'ACARSDEC_BIN has to be built out of RUNTIME_BIN_DIR');

const hfdl = read('extensions/HFDL/HFDL.cpp');
assert(/execlp\(DIR_BIN "\/dumphfdl",\s*\n\s*DIR_BIN "\/dumphfdl"/.test(hfdl),
    'dumphfdl has to be started through DIR_BIN');

// DIR_BIN only exists because the package defines where it installs
assert(/DIR_BIN="\$\{RUNTIME_BIN_DIR\}"/.test(cmakelists), 'DIR_BIN has to be RUNTIME_BIN_DIR');

//
// the packaged side
//

function entries(text)
{
    return [ ...text.matchAll(/"([^"|]+)\|([^"|]+)\|([0-9]{3})"/g) ].map(m => ({ src: m[1], dest: m[2], mode: m[3] }));
}

const packaged = entries(packager);
assert(packaged.length >= 6, 'the packager installs too few files: ' + packaged.length);

const dests = new Set(packaged.map(e => e.dest));

for (const dest of [ 'usr/share/web888-nginx/web888.conf', 'usr/share/web888-nginx/render-conf.sh' ])
    assert(dests.has(dest), 'the package does not install ' + dest);
assert(/^\s*nginx"?$/m.test(packager), 'the package does not declare its nginx dependency');

const nginx_service = read('packaging/apkovl/etc/init.d/web888-nginx');
const nginx_conf = read('packaging/nginx/web888.conf');
assert(/command="\/usr\/sbin\/nginx"/.test(nginx_service), 'the nginx service has no nginx command');
assert(/while \[ ! -r "\$handoff" \]; do/.test(nginx_service), 'the nginx service does not wait for the backend handoff');
assert(/attempt" -ge 30/.test(nginx_service), 'the nginx service handoff wait is not bounded');
assert(/auth_request \/_web888_auth;/.test(nginx_conf), 'nginx does not gate requests with auth_request');
assert(/proxy_set_header X-Web888-Proxy nginx;/.test(nginx_conf), 'nginx does not mark trusted proxy requests');
assert(!/\b(ssl|https)\b/i.test(nginx_conf), 'the initial nginx configuration must remain HTTP-only');

// the destination the packager writes is the path the server compiles
for (const e of packaged) {
    if (!e.dest.startsWith('usr/bin/'))
        continue;
    const name = e.dest.slice('usr/bin/'.length);
    // an apk member name is rooted at /, so the file lands at '/' + dest
    assert.strictEqual('/' + e.dest, dir_bin + '/' + name,
        e.src + ' is not installed where DIR_BIN says ' + name + ' is found');
    assert.strictEqual(e.mode, '755', e.dest + ' is installed but not executable');
}

// every program the server starts by name has to be in the package
for (const name of [ 'websdr.bin', 'acarsdec', 'dumphfdl', 'gps-link-config.sh' ])
    assert(dests.has('usr/bin/' + name), 'the package installs no usr/bin/' + name);

// the start scripts the package carries name the files the package installs
const sdrd_command = sdrd.match(/^command="([^"]+)"/m);
assert(sdrd_command, 'the packaged sdrd script has no command=');
assert.strictEqual(sdrd_command[1], dir_bin + '/websdr.bin', 'sdrd does not run the packaged binary');

const gps_tool = gps_link.match(/^TOOL=(\S+)$/m);
assert(gps_tool, 'the packaged gps-link script has no TOOL=');
assert.strictEqual(gps_tool[1], dir_bin + '/gps-link-config.sh', 'gps-link does not run the packaged probe');
assert.strictEqual(packaged.find(e => e.dest === 'usr/bin/gps-link-config.sh').src,
    '$here/../tools/gps-link-config.sh', 'the packaged GNSS probe is not the one tests/test_gps_link_config.js runs');

// the libraries the cross built binaries need at run time, under the soname they
// were linked against: the DRM library's major version is the one in the file the
// build copies, and the old symlink from the card is gone
const fdk_source = cmakelists.match(/extensions\/DRM\/FDK-AAC\/lib\/arm32\/(libfdk-aac\.so)\.([0-9]+)\.([0-9]+)/);
assert(fdk_source, 'CMakeLists.txt does not name the bundled FDK-AAC library');
const fdk_soname = fdk_source[1] + '.' + fdk_source[2];
assert(dests.has('usr/lib/' + fdk_soname), 'the package installs no usr/lib/' + fdk_soname);
assert(dests.has('usr/lib/libliquid.so'), 'the package installs no usr/lib/libliquid.so');
assert(!/libfdk-aac\.so$/.test([ ...dests ].join('\n')),
    'a library without its soname is not what DT_NEEDED asks for');

// The nginx front end needs a complete disk-backed asset tree in the package.
// Keep the source lists and the packager destination pinned here so a future
// asset-list change cannot silently leave files out of the apk.
assert(/FILES_WEBROOT_ALWAYS/.test(cmakelists),
    'CMake does not define the complete web-root asset list');
assert(/add_custom_target\(webroot_target/.test(cmakelists),
    'the build does not generate the complete web root');
const webroot_dest = packager.match(/^webroot_dest="?([^"\s]+)"?$/m);
assert(webroot_dest, 'the packager does not name its web-root destination');
assert.strictEqual(webroot_dest[1], 'usr/share/web888',
    'the web root must be package content under /usr, not /etc or the card');
assert(/cp -R "\$webroot_src\/\." "\$staging\/\$webroot_dest\/"/.test(packager),
    'the packager does not copy the complete generated web root');

// No /etc path is package content, and an update reaches those files some other
// way. Two measured reasons, both recorded in packaging/apkovl/etc/init.d/web888-install:
//
//   A path a package owns and that matches its checksum is absent from the
//   'apk audit --backup' output 'lbu commit' builds the apkovl from, and 'lbu add'
//   does not put it there. The admin network and iptables pages run 'lbu commit -d',
//   so a package-owned script would disappear from the card's copy of /etc.
//
//   openrc caches its dependency tree when a runlevel begins and refreshes it only
//   if something under /etc/init.d is newer than the cache. Package files carry
//   mtime 0, so a script that arrives during the boot runlevel is never newer, and
//   a service missing from the cache is skipped without a word: measured on the
//   bench, with a package that owned etc/init.d/sdrd and etc/init.d/gps-link, the
//   install ran, the files and their runlevel links were in place, 'rc-status
//   default' listed neither service, and nothing listened on 8073.
const owned_etc = [ ...dests ].filter(d => d.startsWith('etc/'));
assert.deepStrictEqual(owned_etc, [],
    'the package owns /etc paths, which the next boot will not run it started it for: ' +
    owned_etc.join(' '));

// The services an update writes instead: one source each, the file the image build
// puts in the apkovl and the text CMakeLists.txt embeds from it.
const boot_service_src = 'packaging/apkovl/etc/init.d/web888-install';

// ... but the gpsd config is not: gpsd-openrc owns that path, and apk refuses a
// package that takes a file another package owns ('trying to overwrite
// etc/conf.d/gpsd owned by gpsd-openrc-3.25-r2', measured on the receiver), which
// would fail the install at every boot. The image's apkovl carries it.
assert(!dests.has('etc/conf.d/gpsd'),
    'the package takes etc/conf.d/gpsd, which gpsd-openrc owns, so apk refuses the install');

//
// the boot side of an update: the package on the card and the service that
// installs it have to agree on names, or an update publishes a file nothing
// looks for and the receiver comes back with no receiver
//

const update_release = read('net/update_release.cpp');
const boot_service = read(boot_service_src);

// The scripts CMakeLists.txt embeds have to be exactly the ones the update writes,
// under the paths and runlevels the boot reads. Nothing here repeats a path: both
// lists are read out of their files, so a service added on one side and not the
// other fails here instead of booting a receiver with no script to run it.
const embedded = cmakelists.match(/set\(KIWI_APKOVL_SERVICE_FILES([\s\S]*?)\n\)/);
assert(embedded, 'CMakeLists.txt has no KIWI_APKOVL_SERVICE_FILES list to embed from');
const embedded_files = [ ...embedded[1].matchAll(/"\$\{UPSTREAM_DIR\}\/([^"]*)"/g) ].map(m => m[1]);
assert.deepStrictEqual(embedded_files,
    [ 'packaging/apkovl/etc/init.d/web888-install', 'packaging/apkovl/etc/init.d/sdrd',
      'packaging/apkovl/etc/init.d/gps-link', 'packaging/apkovl/etc/init.d/web888-nginx' ],
    'the services compiled into the server are not the ones packaging/apkovl ships');

for (const file of embedded_files)
    fs.readFileSync(file);   // a listed file that is not there fails the build anyway

const written = update_release.match(/const apkovl_service_t kiwi_apkovl_services\[\] = \{([\s\S]*?)\n\};/);
assert(written, 'the update has no kiwi_apkovl_services table to write from');
const written_rows = [ ...written[1].matchAll(/"([^"]+)",\s*"([^"]+)",\s*"([^"]+)",\s*(kiwi_apkovl_[a-z_0-9]+)/g) ];
assert.strictEqual(written_rows.length, embedded_files.length,
    'the update writes ' + written_rows.length + ' services, CMakeLists.txt embeds ' + embedded_files.length);

written_rows.forEach((row, i) => {
    const [ , path, name, runlevel, symbol ] = row;
    assert.strictEqual(path, embedded_files[i].replace(/^packaging\/apkovl\//, ''),
        path + ' is not the file ' + embedded_files[i] + ' installs');

    // a service's rc-update name is the file name, which is what the runlevel link
    // openrc reads is called
    assert.strictEqual(name, path.split('/').pop(), path + ' is enabled as ' + name);

    // kiwi_apkovl_<file name>, dashes folded to underscores: the symbol CMake makes
    // out of the file name, so an embedded text cannot be handed to the wrong path
    assert.strictEqual(symbol, 'kiwi_apkovl_' + name.replace(/[^a-zA-Z0-9_]/g, '_'),
        path + ' is written from ' + symbol);

    assert([ 'boot', 'default' ].includes(runlevel), path + ' names runlevel ' + runlevel);
    if (path !== 'etc/init.d/web888-install')
        assert.strictEqual(runlevel, 'default', path + ' has to run with the receiver, not at boot');
});

const install_row = written_rows[0];
assert.strictEqual(install_row[3], 'boot',
    'the install service has to be enabled in the boot runlevel, so the programs it ' +
    'installs are in place before the default runlevel starts them');

// The text an update writes is the same file the image build puts in the apkovl,
// compiled into the server that runs the update: one source, so the service an
// update installs cannot drift from the one an image installs.
assert(/web888_apkovl_services\.cpp/.test(cmakelists) &&
    /\$\{CMAKE_BINARY_DIR\}\/web888_apkovl_services\.cpp/.test(cmakelists),
    'the embedded startup services are not compiled into websdr.bin');
const update_cpp_text = read('net/update.cpp');
assert(/kiwi_apkovl_services\[/.test(update_cpp_text),
    'the update does not write the startup services from the copies compiled in');

// and the unit test links the same generated file, so the texts it checks are the
// texts a receiver would be given
const tests_cmake = read('tests/CMakeLists.txt');
assert(/web888_apkovl_services\.cpp/.test(tests_cmake),
    'test_update_release does not link the generated services, so nothing checks the ' +
    'texts an update writes');

// sdrd is a default-runlevel service, so it is only ever started after the boot
// one -- and it says so, which is what keeps that true if a runlevel is changed
assert(/after web888-install/.test(sdrd), 'sdrd does not order itself after web888-install');
assert(/provide web888-install/.test(boot_service), 'web888-install does not provide its own name');

// the directory the update writes and the one the boot service reads are the
// same path, spelled in two files
const update_cpp = read('net/update.cpp');
const card_packages = update_cpp.match(
    /static std::string package_dir\(\)[^}]*return std::string\(update_root\(\)\) \+ "(\/[^"]*)"/);
assert(card_packages, 'the update names no package directory on the card');
const service_dir = boot_service.match(/^PACKAGE_DIR=(\S+)$/m);
assert(service_dir, 'the install service names no package directory');
assert.strictEqual(service_dir[1], '/media/mmcblk0p1' + card_packages[1],
    'the boot service looks in ' + service_dir[1] + ', the update writes to /media/mmcblk0p1' + card_packages[1]);

// ... and the file it globs is the file the packager builds under the name the
// update prunes by
const pkg_name = packager.match(/^pkg=(\S+)$/m);
assert(pkg_name, 'the packager names no package');
assert(boot_service.includes(pkg_name[1] + '-*.apk'),
    'the boot service does not glob ' + pkg_name[1] + '-*.apk, the name the package is built under');

// the fallback in sdrd has to reach the service that owns the install command,
// not a copy of it that can drift
assert(/\/etc\/init\.d\/web888-install/.test(sdrd), 'sdrd does not fall back to web888-install');
assert(!/apk add/.test(sdrd), 'sdrd repeats the install command instead of using web888-install');

// apk add records the package it was given in /etc/apk/world, and the next boot
// installs that list without --allow-untrusted: one package it cannot resolve in
// it and no package at all is installed. So the service has to take the entry
// back out, and the pattern has to match the form apk writes: with a datahash in
// the package the entry carries a checksum pin on the same line, measured on the
// receiver as 'web888-server><Q11lOjQZJXKWb85H3ByPS+4lhkEz8=', which a pattern
// anchored at the end of the name leaves behind.
assert(boot_service.includes("sed -i '/^web888-server/d' /etc/apk/world"),
    'the install service leaves ' + pkg_name[1] + ' in /etc/apk/world, which the next boot cannot install');
assert(!boot_service.includes('web888-server$/d'),
    'the install service anchors the world pattern at the end of the name, which does not ' +
    'match the line apk writes once the package carries a datahash');
assert(pkg_name[1] === 'web888-server', 'the install service hardcodes a package name the packager does not build');

// and the boot must not depend on a network it may not have. --no-cache is
// excluded on purpose: with it apk re-reads every repository index over the
// network even when --no-network is given (measured on the receiver: it prints
// "fetch https://.../APKINDEX.tar.gz", and once sat in that fetch for minutes
// while holding the apk database lock). The card's own cache is the index source.
const install = boot_service.match(/^\tapk add (\S[^\n]*)$/m);
assert(install, 'the install service has no apk add line to check');
for (const flag of [ '--no-network', '--allow-untrusted' ])
    assert(install[1].includes(flag), 'the install service installs without ' + flag);
assert(!install[1].includes('--no-cache'),
    'the install service installs with --no-cache, which makes the boot fetch repository indexes');

//
// nothing is looked up on the card any more
//

const allowed = [ 'config', 'update', 'packages' ];   // operator data and the update area
// The two spellings the loader uses: zynq/peri.cpp formats the name from the
// variant chosen at startup, so in the source it is websdr_%s.bit.
const bitstream = /^websdr_([a-z]+|%s)\.bit$/;        // loaded through /dev/xdevcfg at start

// Code, not everything with a text suffix: the tree also carries corpora
// (extensions/FT8/ft8_lib/test/FT8.test.txt), upstream notes (rx/fldigi/readme.txt)
// and the maintainer's own untracked notes at the top level (TODO.txt, ISSUES.txt),
// all of which quote the paths this check is about without using them.
const is_source = name => /\.(c|cpp|h|sh|js)$/.test(name) || name === 'CMakeLists.txt';

// The directories this repository's own programs live in, and the source files
// beside them. This is deliberately not "everything under .".
//
// It used to be, and the arm-target-build job turned that into a failure that
// said nothing about the receiver: that job keeps the Alpine root inside the
// checkout (ALPINE_ROOT=$GITHUB_WORKSPACE/alpine-root), so the walk reached
// alpine-root/etc/init.d/functions.sh -- a symlink that only resolves inside
// that root -- and the check died with ENOENT reading someone else's filesystem.
// Anything may land in a source tree; the set of directories whose card paths are
// this repository's business is a list, not a discovery.
const first_party = [ 'app', 'extensions', 'gps', 'hpsdr', 'init', 'native', 'net', 'rx',
    'si5351', 'support', 'tests', 'tools', 'ui', 'unix_env', 'zynq' ];

// A directory listed here and absent from the checkout would quietly shrink the
// scan, which is the direction that hides a regression rather than showing it.
// It is also the check that keeps this list about the repository rather than
// about one working copy: 'update' was in it until CI failed that assertion,
// because the only update/ on this host is an empty directory git cannot track.
for (const dir of first_party)
    assert(fs.existsSync(dir), `${dir} is no longer in the tree: the card-path check stopped scanning it`);

function sources(dir, out = [])
{
    for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
        const full = path.join(dir, entry.name);
        if (entry.isDirectory())
            sources(full, out);
        // isFile(), not "not a directory": a dangling symlink is the second way
        // this check dies on something that is not source
        else if (entry.isFile() && is_source(entry.name))
            out.push(full);
    }
    return out;
}

const scanned = first_party.map(dir => sources(dir));
scanned.push(fs.readdirSync('.', { withFileTypes: true })
    .filter(e => e.isFile() && (is_source(e.name) || /\.json$/.test(e.name)))
    .map(e => e.name));

function card_paths(file, text)
{
    const found = [];
    for (const line of text.split('\n')) {
        // The first path segment has to be inside the capture. Written with a
        // class that excludes the separator, this matched the mount point and
        // nothing after it, so every real case -- a program path under the mount
        // -- took the bare-mount-point branch below and the check passed having
        // looked at nothing.
        for (const match of line.matchAll(/\/media\/mmcblk0p1(\/[A-Za-z0-9_.*%/-]*)?/g)) {
            const rest = (match[1] || '').replace(/^\/+/, '');
            if (rest === '')
                continue;           // the mount point itself: remount, update root
            const head = rest.split('/')[0];
            if (allowed.includes(head) || bitstream.test(head))
                continue;
            found.push(file + ': ' + line.trim());
        }
    }
    return found;
}

// That bug is why these four assertions exist. A scan that matches nothing looks
// exactly like a scan that found nothing, and this one passed for every program
// path in the tree until the walk was widened. The mount point is spelled by
// concatenation here so this file does not become an offender of its own check.
const card = '/media/' + 'mmcblk0p1';
assert.deepStrictEqual(card_paths('self.cpp', `execlp("${card}/acarsdec", "acarsdec", NULL);`),
    [ 'self.cpp: execlp("' + card + '/acarsdec", "acarsdec", NULL);' ],
    'the card-path scan no longer reports a program read off the card');
assert.deepStrictEqual(card_paths('self.cpp', `mount -o remount,ro ${card}`), [],
    'the card-path scan reports the mount point itself');
assert.deepStrictEqual(card_paths('self.cpp', `cp -f ${card}/config/websdr.json /root/config/`), [],
    'the card-path scan reports operator configuration, which does belong on the card');
assert.deepStrictEqual(card_paths('self.cpp', `cat ${card}/websdr_hf.bit > /dev/xdevcfg`), [],
    'the card-path scan reports the FPGA bitstreams, which the driver loads');

const offenders = scanned.flat().flatMap(file => card_paths(file, read(file)));
assert.deepStrictEqual(offenders, [], 'a program or file outside the package is read from the card:\n' + offenders.join('\n'));

console.log('package_paths: OK (%d files in the package, DIR_BIN=%s)', packaged.length, dir_bin);
