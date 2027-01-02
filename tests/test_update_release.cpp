/*
 Coverage for the rules a release answer from GitHub has to satisfy
 (net/update_release.cpp) before the downloader is handed anything.

 The native_update suite exercises the same code through a real server, but only
 for the releases its fixture API chooses to serve. These are the checks that
 decide whether a hostile or malformed answer is rejected, and which of a
 release's assets a receiver should take, so they are pinned directly -- against
 the shape the API really returns, including one body captured from it verbatim.
*/

#include "update_release.h"
#include "test_assert.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/stat.h>

// One release exactly as the GitHub API answers for it, captured verbatim from
// https://api.github.com/repos/RaspSDR/server/releases/latest on 2027-01-01. All
// the fields nothing here reads are kept, because that is what the parser has to
// work against: a reader written against a hand-trimmed example is not written
// against the API.
static const char *LATEST_REAL = R"JSON({
  "url": "https://api.github.com/repos/RaspSDR/server/releases/436615960",
  "assets_url": "https://api.github.com/repos/RaspSDR/server/releases/436615960/assets",
  "upload_url": "https://uploads.github.com/repos/RaspSDR/server/releases/436615960/assets{?name,label}",
  "html_url": "https://github.com/RaspSDR/server/releases/tag/web-888-20261106",
  "id": 436615960,
  "author": {
    "login": "howard0su",
    "id": 766788,
    "node_id": "MDQ6VXNlcjc2Njc4OA==",
    "avatar_url": "https://avatars.githubusercontent.com/u/766788?v=4",
    "gravatar_id": "",
    "url": "https://api.github.com/users/howard0su",
    "html_url": "https://github.com/howard0su",
    "followers_url": "https://api.github.com/users/howard0su/followers",
    "following_url": "https://api.github.com/users/howard0su/following{/other_user}",
    "gists_url": "https://api.github.com/users/howard0su/gists{/gist_id}",
    "starred_url": "https://api.github.com/users/howard0su/starred{/owner}{/repo}",
    "subscriptions_url": "https://api.github.com/users/howard0su/subscriptions",
    "organizations_url": "https://api.github.com/users/howard0su/orgs",
    "repos_url": "https://api.github.com/users/howard0su/repos",
    "events_url": "https://api.github.com/users/howard0su/events{/privacy}",
    "received_events_url": "https://api.github.com/users/howard0su/received_events",
    "type": "User",
    "user_view_type": "public",
    "site_admin": false
  },
  "node_id": "RE_kwDOMazjzM4aBjsY",
  "tag_name": "web-888-20261106",
  "target_commitish": "master",
  "name": "Web-888 firmware 2026-11-06",
  "draft": false,
  "immutable": false,
  "prerelease": false,
  "created_at": "2026-10-18T13:10:17Z",
  "updated_at": "2026-11-07T02:01:27Z",
  "published_at": "2026-11-07T01:57:11Z",
  "assets": [
    {
      "url": "https://api.github.com/repos/RaspSDR/server/releases/assets/717644467",
      "id": 717644467,
      "node_id": "RA_kwDOMazjzM4qxmKz",
      "name": "web-888-alpine-3.20-armv7-20261106.zip",
      "label": null,
      "uploader": {
        "login": "howard0su",
        "id": 766788,
        "node_id": "MDQ6VXNlcjc2Njc4OA==",
        "avatar_url": "https://avatars.githubusercontent.com/u/766788?v=4",
        "gravatar_id": "",
        "url": "https://api.github.com/users/howard0su",
        "html_url": "https://github.com/howard0su",
        "followers_url": "https://api.github.com/users/howard0su/followers",
        "following_url": "https://api.github.com/users/howard0su/following{/other_user}",
        "gists_url": "https://api.github.com/users/howard0su/gists{/gist_id}",
        "starred_url": "https://api.github.com/users/howard0su/starred{/owner}{/repo}",
        "subscriptions_url": "https://api.github.com/users/howard0su/subscriptions",
        "organizations_url": "https://api.github.com/users/howard0su/orgs",
        "repos_url": "https://api.github.com/users/howard0su/repos",
        "events_url": "https://api.github.com/users/howard0su/events{/privacy}",
        "received_events_url": "https://api.github.com/users/howard0su/received_events",
        "type": "User",
        "user_view_type": "public",
        "site_admin": false
      },
      "content_type": "application/x-zip-compressed",
      "state": "uploaded",
      "size": 108503396,
      "digest": "sha256:e817ae817ba9fd24298edd5ffe371155d5c8486653af32cf7819fae822ae8e75",
      "download_count": 522,
      "created_at": "2026-11-06T15:44:28Z",
      "updated_at": "2026-11-06T16:10:18Z",
      "browser_download_url": "https://github.com/RaspSDR/server/releases/download/web-888-20261106/web-888-alpine-3.20-armv7-20261106.zip"
    }
  ],
  "tarball_url": "https://api.github.com/repos/RaspSDR/server/tarball/web-888-20261106",
  "zipball_url": "https://api.github.com/repos/RaspSDR/server/zipball/web-888-20261106",
  "body": "* Fix the OpenSSH password authentication bypass known as *sshole (CVE-2026-123158). On affected systems, an attacker can access certain accounts without knowing their passwords. See the Alpine Linux security advisor(https://alpinelinux.org/posts/2026-11-05-openssh-password-authentication-bypass/).\",\r\n* Fix FST4W spot reporting to WSPRnet alongside PSK Reporter.\r\n* Add a new update installer using release ZIP images. It will take effect for the next release.\r\n* Add Super NR noise reduction for receiver audio, with adjustable noise reduction and output gain.\r\n* Improve CW Skimmer with Bayesian decoding and tracking.\r\n* Fix the FST4W receive frequency offset.",
  "reactions": {
    "url": "https://api.github.com/repos/RaspSDR/server/releases/436615960/reactions",
    "total_count": 1,
    "+1": 0,
    "-1": 0,
    "laugh": 0,
    "hooray": 1,
    "confused": 0,
    "heart": 0,
    "rocket": 0,
    "eyes": 0
  }
}
)JSON";

// The same release plus the asset a packaged release carries: the image a card is
// reflashed with, and the package an installed receiver replaces itself with.
static const char *BOTH_ASSETS = R"JSON({"tag_name":"web-888-20261106","prerelease":false,"draft":false,
 "published_at":"2026-11-07T01:57:11Z","body":"- first change","assets":[
 {"name":"web888-server-2026.1106-r0.apk","browser_download_url":"https://github.com/RaspSDR/server/releases/download/web-888-20261106/web888-server-2026.1106-r0.apk","digest":"sha256:111122223333444455556666777788889999aaaabbbb0000cccc111122223333"},
 {"name":"web-888-alpine-3.20-armv7-20261106.zip","browser_download_url":"https://github.com/RaspSDR/server/releases/download/web-888-20261106/web-888-alpine-3.20-armv7-20261106.zip","digest":"sha256:e817ae817ba9fd24298edd5ffe371155d5c8486653af32cf7819fae822ae8e75"}]})JSON";

static const char *DIGEST_ZIP = "e817ae817ba9fd24298edd5ffe371155d5c8486653af32cf7819fae822ae8e75";

static void test_url_rules()
{
    REQUIRE(is_https_url("https://www.rx-888.com/files/a.zip"));

    // an update package must never be fetched over plaintext
    REQUIRE(!is_https_url("http://www.rx-888.com/a.zip"));
    REQUIRE(!is_https_url("HTTPS://www.rx-888.com/a.zip"));
    REQUIRE(!is_https_url("https:/www.rx-888.com/a.zip"));
    REQUIRE(!is_https_url("httpsx://www.rx-888.com/a.zip"));
    REQUIRE(!is_https_url(""));
    REQUIRE(!is_https_url("ftp://www.rx-888.com/a.zip"));

    // the loopback exception matches the configured base only
    REQUIRE(url_matches_base("http://127.0.0.1:8073/api/files/x.zip", "http://127.0.0.1:8073/api"));
    REQUIRE(!url_matches_base("http://127.0.0.1:8074/api/x.zip", "http://127.0.0.1:8073/api"));
    REQUIRE(!url_matches_base("http://127.0.0.1:8073/other/x.zip", "http://127.0.0.1:8073/api"));
    REQUIRE(!url_matches_base("https://www.rx-888.com/x.zip", "http://127.0.0.1:8073/api"));

    // an empty base must not turn into "match everything"
    REQUIRE(!url_matches_base("http://anything/x.zip", ""));

    // the policy on top of them: https, or under the loopback base when given one
    REQUIRE(is_valid_release_url("https://www.rx-888.com/a.zip", ""));
    REQUIRE(!is_valid_release_url("http://www.rx-888.com/a.zip", ""));
    REQUIRE(is_valid_release_url("http://127.0.0.1:8073/api/a.zip", "http://127.0.0.1:8073/api"));
    REQUIRE(!is_valid_release_url("http://127.0.0.1:8073/other/a.zip", "http://127.0.0.1:8073/api"));
    REQUIRE(!is_valid_release_url("https://www.rx-888.com/a.zip", "http://127.0.0.1:8073/api"));
}

static void test_date_to_version()
{
    int maj, min;

    REQUIRE(release_date_to_version("2026-10-14", &maj, &min));
    REQUIRE(maj == 2026 && min == 1014);

    REQUIRE(!release_date_to_version("26-10-14", &maj, &min));
    REQUIRE(!release_date_to_version("2026/10/14", &maj, &min));
    REQUIRE(!release_date_to_version("2026-10-1", &maj, &min));
    REQUIRE(!release_date_to_version("2026-10-1 ", &maj, &min));
    REQUIRE(!release_date_to_version("2026-10-14x", &maj, &min));
    REQUIRE(!release_date_to_version("", &maj, &min));
    REQUIRE(!release_date_to_version("2026-00-14", &maj, &min));
    REQUIRE(!release_date_to_version("2026-13-14", &maj, &min));
    REQUIRE(!release_date_to_version("2026-10-00", &maj, &min));
    REQUIRE(!release_date_to_version("2026-10-32", &maj, &min));
    REQUIRE(!release_date_to_version("2O26-10-14", &maj, &min));
}

static void test_sha256()
{
    REQUIRE(is_hex_sha256("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"));
    REQUIRE(is_hex_sha256("ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789"));

    REQUIRE(!is_hex_sha256(""));
    REQUIRE(!is_hex_sha256("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcde"));
    REQUIRE(!is_hex_sha256("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef00"));
    REQUIRE(!is_hex_sha256("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdeg"));
    REQUIRE(!is_hex_sha256("                                                                "));
}

static void test_filenames()
{
    REQUIRE(is_safe_release_filename("web888-server-2027.101-r0.apk"));
    REQUIRE(is_safe_release_filename("a.b_c-d.apk"));

    // the name is joined onto the update directory and passed to a shell command
    REQUIRE(!is_safe_release_filename(""));
    REQUIRE(!is_safe_release_filename(".apk"));
    REQUIRE(!is_safe_release_filename("release.tar.gz"));
    REQUIRE(!is_safe_release_filename("a.apkx"));
    REQUIRE(!is_safe_release_filename("a b.apk"));
    REQUIRE(!is_safe_release_filename("../etc/passwd.apk"));
    REQUIRE(!is_safe_release_filename("web888-server;rm -rf /.apk"));
    REQUIRE(!is_safe_release_filename("web$(id).apk"));
    REQUIRE(!is_safe_release_filename("web-888-alpine-20261014.zip"));
}

// The one installer is 'apk add'. The name has to say which package it is safe
// for: an apk-named file that is not the receiver package is rejected.
static void test_apk_filenames()
{
    REQUIRE(is_safe_release_filename("web888-server-2027.101-r0.apk"));
    REQUIRE(is_apk_release_filename("web888-server-2027.101-r0.apk"));
    REQUIRE(is_apk_release_filename("web888-server-2027.101-r12.apk"));
    REQUIRE(!is_apk_release_filename("other-package-2027.101-r0.apk"));
    REQUIRE(is_installable_release_filename("web888-server-2027.101-r0.apk"));
    REQUIRE(!is_installable_release_filename("web-888-alpine-3.20-armv7-20270101.zip"));
    REQUIRE(!is_installable_release_filename("../bad.zip"));
    REQUIRE(!is_installable_release_filename("payload.zip"));

    // an apk file name is pkgname-pkgver-rN.apk: a version is not a name, and a
    // revision has to be the numeric one apk writes
    REQUIRE(!is_apk_release_filename("web888-server.apk"));
    REQUIRE(!is_apk_release_filename("web888-server-2027.101.apk"));
    REQUIRE(!is_apk_release_filename("web888-server-r0.apk"));
    REQUIRE(!is_apk_release_filename("2027.101-r0.apk"));
    REQUIRE(!is_apk_release_filename("web888-server-2027.101-rx.apk"));
    REQUIRE(!is_apk_release_filename("web888-server-2x27.101-r0.apk"));
    REQUIRE(!is_apk_release_filename("web888-server-2027.101-r0.apkx"));
    REQUIRE(!is_apk_release_filename("web888-server 2027.101-r0.apk"));
    REQUIRE(!is_apk_release_filename("web-888-alpine-3.20-armv7-20270101.zip"));
    REQUIRE(!is_apk_release_filename("other-package-2027.101-r0.apk"));

    // shaped like a file, but not like the receiver package: rejected
    REQUIRE(is_safe_release_filename("web888-server.apk"));
    REQUIRE(!is_installable_release_filename("web888-server.apk"));
    REQUIRE(!is_installable_release_filename("web888-2026-10-14.tar"));
}

// The package name is what /etc/apk/world names and what an update removes when
// it replaces a package, so it has to come out of the file name exactly.
static void test_apk_package_name()
{
    REQUIRE(apk_package_name("web888-server-2027.101-r0.apk") == "web888-server");
    REQUIRE(apk_package_name("web888-server-2027.101-r12.apk") == "web888-server");
    REQUIRE(apk_package_name("a-1-r0.apk") == "a");

    // not a package name: no name to write into the world file
    REQUIRE(apk_package_name("web888-server.apk") == "");
    REQUIRE(apk_package_name("web888-server-2x27.101-r0.apk") == "");
    REQUIRE(apk_package_name("2027.101-r0.apk") == "");
    REQUIRE(apk_package_name("") == "");
}

// The two file operations test_apkovl_service_state needs: enough of a directory
// tree to hold the paths the update writes, and a file with given contents in it.
static void make_path(const std::string& file)
{
    std::string dir;

    for (size_t i = 0; i < file.size(); i++) {
        if (file[i] != '/')
            continue;
        dir = file.substr(0, i);
        if (!dir.empty())
            mkdir(dir.c_str(), 0755);
    }
}

static void write_text(const std::string& file, const char* text)
{
    FILE* fp = fopen(file.c_str(), "w");
    REQUIRE(fp != NULL);
    fwrite(text, 1, strlen(text), fp);
    fclose(fp);
}

// What an apk release leaves on the card. Nothing is installed into the running
// system and nothing is unpacked around it: the package goes where the next boot
// can find it, and the reboot applies it.
static void test_package_publish_steps()
{
    apk_install_t install;
    install.archive = "/media/mmcblk0p1/update/web888-server-2027.101-r0.apk";
    install.package_dir = "/media/mmcblk0p1/packages";
    install.root_dir = "/";
    install.package_name = apk_package_name("web888-server-2027.101-r0.apk");
    install.filename = "web888-server-2027.101-r0.apk";

    std::vector<apk_step_t> steps = package_publish_steps(install);

    REQUIRE(steps.size() == 3u);
    REQUIRE(steps[0].command == "mkdir -p " + install.package_dir);
    REQUIRE(steps[1].command == "cp -f " + install.archive + " " + install.package_dir + "/");
    REQUIRE(steps[2].command == "find " + install.package_dir + " -maxdepth 1 -name 'web888-server-*.apk' "
        "! -name 'web888-server-2027.101-r0.apk' -delete");

    // The new package is on the card before the version it replaces is taken off,
    // because the boot service takes the last file its glob matches: a card
    // holding only the older one for one instant is a card that boots the older
    // receiver, and a card holding both makes which one boots depend on what an
    // earlier update happened to leave behind.
    REQUIRE(steps[1].command.compare(0, 5, "cp -f") == 0);
    REQUIRE(steps[2].command.compare(0, 4, "find") == 0);

    // These are file operations, so a harness runs them for real: what the
    // card is left carrying is the half of an apk release a host can decide.
    for (size_t i = 0; i < steps.size(); i++) {
        REQUIRE(!steps[i].needs_target);

        // Nothing names /etc/apk/world or /etc/apk/repositories. The boot installs
        // that list without --allow-untrusted, and an unsigned package named in it
        // fails the install of every package, so an update must never add one: the
        // boot service installs this package from its file on the card instead.
        REQUIRE(steps[i].command.find("apk/world") == std::string::npos);
        REQUIRE(steps[i].command.find("apk/repositories") == std::string::npos);

        // and nothing installs into the system that is running, which is what makes
        // the reboot the thing that applies the update
        REQUIRE(steps[i].command.find("apk add") == std::string::npos);
    }

    // Selecting the package already on the card must not copy it onto itself.
    install.archive = install.package_dir + "/" + install.filename;
    steps = package_publish_steps(install);
    REQUIRE(steps.size() == 2u);
    REQUIRE(steps[0].command == "mkdir -p " + install.package_dir);
    REQUIRE(steps[1].command.compare(0, 4, "find") == 0);
}

// The other half of an apk release: the services the next boot reads out of /etc.
// These paths are the same files the image build puts in the apkovl, spelled three
// ways -- and they are not package content, which is what the runlevel steps below
// are for.
static void test_apkovl_service_paths()
{
    // The table an update writes from, in order, NULL terminated.
    REQUIRE(kiwi_apkovl_services[0].text != NULL);
    REQUIRE(kiwi_apkovl_services[1].text != NULL);
    REQUIRE(kiwi_apkovl_services[2].text != NULL);
    REQUIRE(kiwi_apkovl_services[3].text != NULL);
    REQUIRE(kiwi_apkovl_services[4].text == NULL);

    // The install service runs a runlevel ahead of the services that run the
    // programs it installs, so the programs are in place before they are started.
    REQUIRE(std::string(kiwi_apkovl_services[0].path) == "etc/init.d/web888-install");
    REQUIRE(std::string(kiwi_apkovl_services[0].name) == "web888-install");
    REQUIRE(std::string(kiwi_apkovl_services[0].runlevel) == "boot");

    REQUIRE(std::string(kiwi_apkovl_services[1].path) == "etc/init.d/sdrd");
    REQUIRE(std::string(kiwi_apkovl_services[1].name) == "sdrd");
    REQUIRE(std::string(kiwi_apkovl_services[1].runlevel) == "default");

    REQUIRE(std::string(kiwi_apkovl_services[2].path) == "etc/init.d/gps-link");
    REQUIRE(std::string(kiwi_apkovl_services[2].name) == "gps-link");
    REQUIRE(std::string(kiwi_apkovl_services[2].runlevel) == "default");

    REQUIRE(std::string(kiwi_apkovl_services[3].path) == "etc/init.d/web888-nginx");
    REQUIRE(std::string(kiwi_apkovl_services[3].name) == "web888-nginx");
    REQUIRE(std::string(kiwi_apkovl_services[3].runlevel) == "default");

    // Every entry has to be a real script: an empty text is an update that writes
    // an empty /etc/init.d/sdrd onto a card.
    for (int i = 0; kiwi_apkovl_services[i].text != NULL; i++) {
        REQUIRE(strstr(kiwi_apkovl_services[i].text, "#!/sbin/openrc-run") != NULL);
        REQUIRE(strlen(kiwi_apkovl_services[i].text) > 200);
    }

    // On a receiver the root is "/" and these are the paths the boot reads; a
    // harness is confined to its update root and gets the same tree one level
    // down. "/" is not joined, or the path an update writes and the path the
    // image build writes would differ.
    REQUIRE(apkovl_service_file("/", "etc/init.d/sdrd") == "/etc/init.d/sdrd");
    REQUIRE(apkovl_service_file("/tmp/root", "etc/init.d/sdrd") == "/tmp/root/etc/init.d/sdrd");
    REQUIRE(apkovl_service_staged_file("/", "etc/init.d/sdrd") == "/etc/init.d/sdrd.new");
    REQUIRE(apkovl_service_staged_file("/tmp/root", "etc/init.d/sdrd") == "/tmp/root/etc/init.d/sdrd.new");

    REQUIRE(apkovl_service_runlevel_link("/", kiwi_apkovl_services[0]) ==
        "/etc/runlevels/boot/web888-install");
    REQUIRE(apkovl_service_runlevel_link("/tmp/root", kiwi_apkovl_services[1]) ==
        "/tmp/root/etc/runlevels/default/sdrd");
    REQUIRE(apkovl_service_runlevel_link("/", kiwi_apkovl_services[2]) ==
        "/etc/runlevels/default/gps-link");
    REQUIRE(apkovl_service_runlevel_link("/tmp/root", kiwi_apkovl_services[3]) ==
        "/tmp/root/etc/runlevels/default/web888-nginx");

    std::vector<apk_step_t> steps = apkovl_service_enable_steps("/");

    // four steps per service plus one save of /etc
    int services = 0;
    for (int i = 0; kiwi_apkovl_services[i].text != NULL; i++)
        services++;
    REQUIRE(steps.size() == (size_t) (4 * services + 1));

    REQUIRE(steps[0].command == "mv -f /etc/init.d/web888-install.new /etc/init.d/web888-install");
    REQUIRE(steps[1].command == "chmod 755 /etc/init.d/web888-install");
    REQUIRE(steps[2].command == "rc-update add web888-install boot");
    REQUIRE(steps[3].command == "lbu add etc/init.d/web888-install");
    REQUIRE(steps[4].command == "mv -f /etc/init.d/sdrd.new /etc/init.d/sdrd");
    REQUIRE(steps[6].command == "rc-update add sdrd default");
    REQUIRE(steps[7].command == "lbu add etc/init.d/sdrd");
    REQUIRE(steps[steps.size() - 1].command == "lbu commit -d");

    // Renamed into place, not written in place: these are the files the next boot
    // needs in order to have a receiver, and they are saved onto the card.
    for (int i = 0; i < services; i++)
        REQUIRE(steps[4 * i].command.compare(0, 5, "mv -f") == 0);

    // Every service is named to lbu, and named before the one commit that saves
    // /etc. It is not decoration: measured on a receiver, /etc/init.d is not a
    // protected directory by default, so without the '+' line 'apk audit --backup
    // /etc/init.d' reports nothing for a file no package owns.
    for (int i = 0; i < services; i++) {
        std::string add = std::string("lbu add ") + kiwi_apkovl_services[i].path;
        bool named = false;
        for (size_t s = 0; s + 1 < steps.size(); s++)
            if (steps[s].command == add)
                named = true;
        REQUIRE(named);
    }
    REQUIRE(steps[steps.size() - 2].command.compare(0, 7, "lbu add") == 0);

    // rc-update and lbu are programs of the receiver; the file steps around them
    // run in a harness
    for (size_t s = 0; s + 1 < steps.size(); s++) {
        bool is_file = steps[s].command.compare(0, 5, "mv -f") == 0 ||
            steps[s].command.compare(0, 9, "chmod 755") == 0;
        REQUIRE(is_file == !steps[s].needs_target);
    }
    REQUIRE(steps[steps.size() - 1].needs_target);

    // /etc is saved once, last: the scripts and their runlevel links only reach
    // the next boot through the archive on the card
    REQUIRE(steps[steps.size() - 1].command == "lbu commit -d");
    for (size_t s = 0; s + 1 < steps.size(); s++)
        REQUIRE(steps[s].command != "lbu commit -d");
}

// The decision an update makes before it touches /etc, against real files: write
// the services and save /etc only when something is missing or older. A receiver
// whose image already carries them normally takes the second branch, and the cost
// of getting it wrong is an apkovl rewritten on every update, or a card whose
// scripts are the ones its package cannot run.
static void test_apkovl_service_state()
{
    char tmpl[] = "/tmp/web888-apkovl-services-XXXXXX";
    const char* made = mkdtemp(tmpl);
    REQUIRE(made != NULL);
    const std::string root = made;

    for (int i = 0; kiwi_apkovl_services[i].text != NULL; i++) {
        const apkovl_service_t& service = kiwi_apkovl_services[i];

        make_path(apkovl_service_file(root, service.path));
        make_path(apkovl_service_runlevel_link(root, service));
    }

    // nothing on disk at all
    REQUIRE(apkovl_services_need_change(root));

    // one older copy anywhere is enough: the text an update compiled in is newer
    const apkovl_service_t& sdrd = kiwi_apkovl_services[1];
    write_text(apkovl_service_file(root, sdrd.path), "#!/sbin/openrc-run\n# an older sdrd\n");
    REQUIRE(apkovl_service_out_of_date(root, sdrd));
    REQUIRE(apkovl_services_need_change(root));

    // a file that is only a prefix of the wanted text is not the wanted text
    write_text(apkovl_service_file(root, sdrd.path), "#!/sbin");
    REQUIRE(apkovl_service_out_of_date(root, sdrd));

    // every script current, but no runlevel links: the scripts are there and
    // nothing runs them, which is a separate failure with the same fix
    for (int i = 0; kiwi_apkovl_services[i].text != NULL; i++)
        write_text(apkovl_service_file(root, kiwi_apkovl_services[i].path),
            kiwi_apkovl_services[i].text);
    REQUIRE(apkovl_services_need_change(root));

    // and every link except one: a card can carry a script and lose the link,
    // which is its own entry in the apkovl
    for (int i = 0; kiwi_apkovl_services[i].text != NULL; i++) {
        const apkovl_service_t& service = kiwi_apkovl_services[i];
        if (i == 0)
            continue;
        write_text(apkovl_service_runlevel_link(root, service),
            (std::string("/etc/init.d/") + service.name + "\n").c_str());
    }
    REQUIRE(apkovl_services_need_change(root));

    // all of them in place: an update leaves /etc, and the card's copy of it,
    // alone, which is what keeps an update from rewriting the apkovl every time
    const apkovl_service_t& install_service = kiwi_apkovl_services[0];
    write_text(apkovl_service_runlevel_link(root, install_service),
        (std::string("/etc/init.d/") + install_service.name + "\n").c_str());
    REQUIRE(!apkovl_services_need_change(root));

    for (int i = 0; kiwi_apkovl_services[i].text != NULL; i++) {
        const apkovl_service_t& service = kiwi_apkovl_services[i];
        remove(apkovl_service_file(root, service.path).c_str());
        remove(apkovl_service_runlevel_link(root, service).c_str());
    }

    rmdir((root + "/etc/runlevels/boot").c_str());
    rmdir((root + "/etc/runlevels/default").c_str());
    rmdir((root + "/etc/runlevels").c_str());
    rmdir((root + "/etc/init.d").c_str());
    rmdir((root + "/etc").c_str());
    rmdir(root.c_str());
}

static void test_apk_filename_version()
{
    REQUIRE(apk_filename_version("web888-server-2027.101-r0.apk") == "2027.101");
    REQUIRE(apk_filename_version("web888-server-2027.101-r12.apk") == "2027.101");

    // not a package name at all, so there is no version to read out of it
    REQUIRE(apk_filename_version("payload.apk") == "");
    REQUIRE(apk_filename_version("web-888-alpine-3.20-armv7-20261106.zip") == "");
}

static void test_release_changes()
{
    std::vector<std::string> bullets = release_changes(R"BODY(# Web-888 2027-01-01

## Fixed
- Fix the *sshole SSH bypass.
* Update gpsd to 3.25.
  - indented bullet still belongs

```
- this is a log line, not a change
```
)BODY");
    REQUIRE(bullets.size() == 3);
    REQUIRE(bullets[0] == "Fix the *sshole SSH bypass.");
    REQUIRE(bullets[1] == "Update gpsd to 3.25.");
    REQUIRE(bullets[2] == "indented bullet still belongs");

    // CRLF notes do not carry a \r into the panel
    REQUIRE(release_changes("- one\r\n- two\r\n").size() == 2);

    // a release written in sentences says something rather than nothing
    std::vector<std::string> prose = release_changes("This build fixes the clock.\nIt also fixes the panel.");
    REQUIRE(prose.size() == 1);
    REQUIRE(prose[0] == "This build fixes the clock. It also fixes the panel.");

    // a dash that is not a bullet marker is not a change line
    REQUIRE(release_changes("a-b-c").size() == 1);
    REQUIRE(release_changes("a-b-c")[0] == "a-b-c");
    REQUIRE(release_changes("").empty());
}

// The GitHub answer has to be parsed as the API writes it, not as a trimmed
// version of it that a test invented.
static void test_release_parse()
{
    std::vector<github_release_t> releases;

    REQUIRE(github_releases_parse(LATEST_REAL, &releases));
    REQUIRE(releases.size() == 1);
    REQUIRE(releases[0].tag == "web-888-20261106");
    REQUIRE(releases[0].date == "2026-11-06");
    REQUIRE(releases[0].prerelease == false);
    REQUIRE(releases[0].unusable.empty());
    REQUIRE(releases[0].assets.size() == 1);
    REQUIRE(releases[0].assets[0].name == "web-888-alpine-3.20-armv7-20261106.zip");
    REQUIRE(releases[0].assets[0].sha256 == DIGEST_ZIP);

    // a page of them, in the array the /releases endpoint returns
    releases.clear();
    REQUIRE(github_releases_parse(R"JSON([{"tag_name":"web-888-20270101","prerelease":true,"draft":false,"assets":[]},
        {"tag_name":"web-888-20261106","prerelease":false,"draft":false,"assets":[]}])JSON", &releases));
    REQUIRE(releases.size() == 2);
    REQUIRE(releases[0].prerelease == true);
    REQUIRE(releases[1].date == "2026-11-06");

    // an empty page is an answer, not a failure
    releases.clear();
    REQUIRE(github_releases_parse("[]", &releases));
    REQUIRE(releases.size() == 0);

    // A draft, and a marker that is not the boolean the API is meant to send, are
    // recorded rather than guessed at: a draft must never be offered, and a
    // prerelease that cannot be read is a release that cannot be gated.
    releases.clear();
    REQUIRE(github_releases_parse(R"JSON([{"tag_name":"web-888-20270102","draft":true},
        {"tag_name":"web-888-20270103","prerelease":"true"},
        {"tag_name":"web-888-20270104"}])JSON", &releases));
    REQUIRE(releases.size() == 3);
    REQUIRE(releases[0].unusable == "draft");
    REQUIRE(releases[1].unusable == "prerelease marker is not true/false");
    REQUIRE(releases[2].unusable.empty());

    // No date in the tag: published_at answers. A release with neither is recorded
    // as unusable rather than offered with an invented version.
    releases.clear();
    REQUIRE(github_releases_parse(R"JSON([{"tag_name":"v3","published_at":"2026-12-31T09:00:00Z"},
        {"tag_name":"v3","published_at":"never"}])JSON", &releases));
    REQUIRE(releases.size() == 2);
    REQUIRE(releases[0].date == "2026-12-31");
    REQUIRE(releases[1].date.empty());
    REQUIRE(releases[1].unusable == "no release date in the tag or the timestamp");

    // A digest names its algorithm, so one that is missing or is some other
    // algorithm leaves the asset unverifiable rather than assumed.
    releases.clear();
    REQUIRE(github_releases_parse(R"JSON([{"tag_name":"web-888-20270105","assets":[
        {"name":"a.zip","browser_download_url":"https://x/a.zip","digest":"md5:0123456789abcdef"},
        {"name":"b.zip","browser_download_url":"https://x/b.zip"}]}])JSON", &releases));
    REQUIRE(releases[0].assets[0].sha256.empty());
    REQUIRE(releases[0].assets[1].sha256.empty());

    // not a release answer at all
    REQUIRE(!github_releases_parse("", &releases));
    REQUIRE(!github_releases_parse("not json", &releases));
    REQUIRE(!github_releases_parse("null", &releases));

    // An array whose elements are not release objects is an empty page. The
    // contract is about the shape of the answer; release_select() is what decides
    // that an empty page offers nothing.
    releases.clear();
    REQUIRE(github_releases_parse("[1,2]", &releases));
    REQUIRE(releases.size() == 0);

    // more structure than the token budget holds is rejected, not truncated
    std::string deep = R"JSON([{"tag_name":"web-888-20270106","assets":[)JSON";
    for (int i = 0; i < 4000; i++)
        deep += "{\"name\":\"n" + std::to_string(i) + ".zip\",\"url\":\"u\",\"label\":null},";
    deep += R"JSON({"name":"last.zip","digest":"sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"}]}])JSON";
    releases.clear();
    REQUIRE(!github_releases_parse(deep.c_str(), &releases));
    REQUIRE(releases.size() == 0);
}

// The release an update is offered, and out of its assets which file.
static void test_release_select()
{
    release_t release;
    std::string reason;
    std::vector<github_release_t> releases;

    // A real image-only answer parses, but is not an OTA installer.
    REQUIRE(github_releases_parse(LATEST_REAL, &releases));
    REQUIRE(!release_select(releases, false, "", &release, &reason));
    REQUIRE(reason.find("no matching web888-server apk asset") != std::string::npos);

    // A release carrying both offers the package. The image remains a release
    // asset for reflashing, but is never downloaded by this update path.
    releases.clear();
    REQUIRE(github_releases_parse(BOTH_ASSETS, &releases));
    REQUIRE(release_select(releases, false, "", &release, &reason));
    REQUIRE(release.date == "2026-11-06");
    REQUIRE(release.filename == "web888-server-2026.1106-r0.apk");
    REQUIRE(release.sha256 == "111122223333444455556666777788889999aaaabbbb0000cccc111122223333");
    REQUIRE(release.link.compare(0, 8, "https://") == 0);
    REQUIRE(release.maj == 2026 && release.min == 1106);
    REQUIRE(release.changes == "first change");

    // A package from another day is not offered as this day's release, and the
    // matching image cannot be used as a fallback.
    releases.clear();
    REQUIRE(github_releases_parse(R"JSON({"tag_name":"web-888-20261106","assets":[
        {"name":"web888-server-2026.1001-r0.apk","browser_download_url":"https://x/a.apk","digest":"sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"},
        {"name":"web-888-alpine-3.20-armv7-20261106.zip","browser_download_url":"https://x/i.zip","digest":"sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"}]})JSON", &releases));
    REQUIRE(!release_select(releases, false, "", &release, &reason));
    REQUIRE(reason.find("web888-server-2026.1001-r0.apk is not version 2026.1106") != std::string::npos);

    // An arbitrary apk name is not the receiver package.
    releases.clear();
    REQUIRE(github_releases_parse(R"JSON({"tag_name":"web-888-20261106","assets":[
        {"name":"payload.apk","browser_download_url":"https://x/payload.apk","digest":"sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"}]})JSON", &releases));
    REQUIRE(!release_select(releases, false, "", &release, &reason));
    REQUIRE(reason.find("no matching web888-server apk asset") != std::string::npos);

    // A path in the asset name cannot escape the update directory.
    releases.clear();
    REQUIRE(github_releases_parse(R"JSON({"tag_name":"web-888-20261106","assets":[
        {"name":"web888-server-2026.1106-r0.apk/../bad.apk","browser_download_url":"https://x/a.apk","digest":"sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"}]})JSON", &releases));
    REQUIRE(!release_select(releases, false, "", &release, &reason));
    REQUIRE(reason.find("no matching web888-server apk asset") != std::string::npos);

    // An asset with no usable digest is never downloaded.
    releases.clear();
    REQUIRE(github_releases_parse(R"JSON({"tag_name":"web-888-20261106","assets":[
        {"name":"web888-server-2026.1106-r0.apk","browser_download_url":"https://x/a.apk"}]})JSON", &releases));
    REQUIRE(!release_select(releases, false, "", &release, &reason));
    REQUIRE(reason.find("has no sha256 digest") != std::string::npos);

    // https in production; http only under the base a native harness supplied.
    releases.clear();
    REQUIRE(github_releases_parse(R"JSON({"tag_name":"web-888-20261106","assets":[
        {"name":"web888-server-2026.1106-r0.apk","browser_download_url":"http://127.0.0.1:8073/api/a.apk","digest":"sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"}]})JSON", &releases));
    REQUIRE(!release_select(releases, false, "", &release, &reason));
    REQUIRE(reason.find("not offered over https") != std::string::npos);
    REQUIRE(release_select(releases, false, "http://127.0.0.1:8073/api", &release, &reason));
    REQUIRE(release.link == "http://127.0.0.1:8073/api/a.apk");

    // The channel decides what a release marked Pre-release is worth.
    releases.clear();
    REQUIRE(github_releases_parse(R"JSON([{"tag_name":"web-888-20270101","prerelease":true,"assets":[
        {"name":"web888-server-2027.101-r0.apk","browser_download_url":"https://x/a.apk","digest":"sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"}]}])JSON", &releases));
    REQUIRE(!release_select(releases, false, "", &release, &reason));
    REQUIRE(reason.find("web-888-20270101: marked Pre-release, and the update channel is Release") != std::string::npos);
    REQUIRE(release_select(releases, true, "", &release, &reason));
    REQUIRE(release.maj == 2027 && release.min == 101);

    // The newest usable package wins even when an older release has only an image.
    releases.clear();
    REQUIRE(github_releases_parse(R"JSON([{"tag_name":"web-888-20261106","assets":[{"name":"web-888-alpine-3.20-armv7-20261106.zip","browser_download_url":"https://x/old.zip","digest":"sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"}]},
        {"tag_name":"web-888-20270101","assets":[{"name":"web888-server-2027.101-r0.apk","browser_download_url":"https://x/new.apk","digest":"sha256:111122223333444455556666777788889999aaaabbbb0000cccc111122223333"}]}])JSON", &releases));
    REQUIRE(release_select(releases, true, "", &release, &reason));
    REQUIRE(release.filename == "web888-server-2027.101-r0.apk");

    // A tag or timestamp that is not a string cannot supply a version.
    releases.clear();
    REQUIRE(github_releases_parse(R"JSON([{"tag_name":20270101,"published_at":20270101,"assets":[
        {"name":"web888-server-2027.101-r0.apk","browser_download_url":"https://x/a.apk","digest":"sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"}]}])JSON", &releases));
    REQUIRE(!release_select(releases, true, "", &release, &reason));
    REQUIRE(reason.find("no release date in the tag or the timestamp") != std::string::npos);

    releases.clear();
    REQUIRE(github_releases_parse("[]", &releases));
    REQUIRE(!release_select(releases, true, "", &release, &reason));
}

static void test_release_list_json()
{
    std::vector<github_release_t> releases;
    REQUIRE(github_releases_parse(R"JSON([{"tag_name":"web-888-20270101","prerelease":true,"body":"- Add \"quoted\" notes",
        "assets":[{"name":"web888-server-2027.101-r0.apk","browser_download_url":"https://x/a.apk","digest":"sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"},
        {"name":"web-888-alpine-3.20-armv7-20270101.zip","browser_download_url":"https://x/i.zip","digest":"sha256:111122223333444455556666777788889999aaaabbbb0000cccc111122223333"}]},
        {"tag_name":"web-888-20261106","prerelease":false,"body":"- Fix something",
        "assets":[{"name":"notes.txt","browser_download_url":"https://x/n.txt","digest":"sha256:0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"}]}])JSON", &releases));
    REQUIRE(releases.size() == 2);

    std::string list = release_list_json(releases, true, "");

    // The picker gets one download entry, and it is the apk. The image and the
    // release with no package are not offered as installable releases.
    REQUIRE(list == R"JSON({"releases":{"20270101":{"date":"2027-01-01","prerelease":true,"changes":["Add \"quoted\" notes"],"downloads":[{"filename":"web888-server-2027.101-r0.apk","sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","link":"https://x/a.apk"}]}}})JSON");
    REQUIRE(list.find("20270101") != std::string::npos);
    REQUIRE(list.find("20261106") == std::string::npos);
    REQUIRE(list.find("web888-server-2027.101-r0.apk") != std::string::npos);
    REQUIRE(list.find("web-888-alpine-3.20-armv7-20270101.zip") == std::string::npos);
    REQUIRE(list.find("notes.txt") == std::string::npos);
    REQUIRE(list.find("quoted") != std::string::npos);

    // A prerelease the channel does not allow is not listed, and an image-only
    // release does not become installable when the channel is Release.
    std::string stable = release_list_json(releases, false, "");
    REQUIRE(stable == "{\"releases\":{}}");

    REQUIRE(release_list_json(releases, true, "", 2027, 101) == "{\"releases\":{}}");

    releases.clear();
    REQUIRE(github_releases_parse("[]", &releases));
    REQUIRE(release_list_json(releases, true, "") == "{\"releases\":{}}");
}

int main()
{
    test_url_rules();
    test_date_to_version();
    test_sha256();
    test_filenames();
    test_apk_filenames();
    test_apk_package_name();
    test_apk_filename_version();
    test_package_publish_steps();
    test_apkovl_service_paths();
    test_apkovl_service_state();
    test_release_changes();
    test_release_parse();
    test_release_select();
    test_release_list_json();

    printf("update_release: OK\n");
    return 0;
}
