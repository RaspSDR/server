/*
 Coverage for the rules a release manifest from the update API has to satisfy
 (net/update_release.cpp) before the downloader and unzip are handed anything.

 The native_update suite exercises the same code through a real server, but only
 for the manifests its fixture API chooses to serve. These checks are the ones
 that decide whether a hostile or malformed manifest is rejected, so they are
 pinned directly.
*/

#include "update_release.h"
#include "test_assert.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/stat.h>

static const char *VALID =
    "{\"release\":{\"date\":\"2026-10-14\",\"changes\":[\"one\",\"two\"],"
    "\"downloads\":[{\"filename\":\"web-888-2026-10-14.zip\","
    "\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\","
    "\"link\":\"https://www.rx-888.com/files/web-888-2026-10-14.zip\"}]}}";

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
    REQUIRE(is_safe_release_filename("web-888-2026-10-14.zip"));
    REQUIRE(is_safe_release_filename("a.b_c-d.zip"));

    // the name is joined onto the update directory and passed to a shell command
    REQUIRE(!is_safe_release_filename(""));
    REQUIRE(!is_safe_release_filename(".zip"));
    REQUIRE(!is_safe_release_filename("release.tar.gz"));
    REQUIRE(!is_safe_release_filename("a.zipx"));
    REQUIRE(!is_safe_release_filename("a b.zip"));
    REQUIRE(!is_safe_release_filename("../etc/passwd.zip"));
    REQUIRE(!is_safe_release_filename("web-888;rm -rf /.zip"));
    REQUIRE(!is_safe_release_filename("web$(id).zip"));

    REQUIRE(is_sd_image_release_filename("web-888-alpine-20261014.zip"));
    REQUIRE(!is_sd_image_release_filename("web-888-2026-10-14.zip"));
    REQUIRE(!is_sd_image_release_filename("web-888-alpine-2026101.zip"));
    REQUIRE(!is_sd_image_release_filename("web-888-alpine-2026101x.zip"));
    REQUIRE(!is_sd_image_release_filename("web-888-alpine-20261014.tar"));
}

// The release is installed either by unpacking a zip onto the card or by
// 'apk add', and which one happens is decided by the file name alone. So the
// name has to say which installer it is safe for: an apk-named release that is
// not a package name must not reach unzip.
static void test_apk_filenames()
{
    REQUIRE(is_safe_release_filename("web888-server-2027.101-r0.apk"));
    REQUIRE(is_apk_release_filename("web888-server-2027.101-r0.apk"));
    REQUIRE(is_apk_release_filename("web888-server-2027.101-r12.apk"));
    REQUIRE(is_installable_release_filename("web888-server-2027.101-r0.apk"));
    REQUIRE(is_installable_release_filename("web-888-alpine-3.20-armv7-20270101.zip"));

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

    // shaped like a file, not like either installer: rejected, not unpacked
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

    // All three are file operations, so a harness runs them for real: what the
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
    REQUIRE(kiwi_apkovl_services[3].text == NULL);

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

static void test_archive_entries()
{
    REQUIRE(archive_entry_path_safe("websdr.bin"));
    REQUIRE(archive_entry_path_safe("config/kiwi.conf"));
    REQUIRE(archive_entry_path_safe("a/b/c/d.bin"));
    REQUIRE(archive_entry_path_safe("./websdr.bin"));
    REQUIRE(archive_entry_path_safe("a/"));   // a directory entry is harmless

    REQUIRE(!archive_entry_path_safe(""));
    REQUIRE(!archive_entry_path_safe("/etc/passwd"));
    REQUIRE(!archive_entry_path_safe("../websdr.bin"));
    REQUIRE(!archive_entry_path_safe("config/../../../etc/passwd"));
    REQUIRE(!archive_entry_path_safe(".."));
    REQUIRE(!archive_entry_path_safe("a/.."));
    REQUIRE(!archive_entry_path_safe("a//b"));
    REQUIRE(!archive_entry_path_safe("a//"));
    REQUIRE(!archive_entry_path_safe("C:\\Windows\\evil"));
    REQUIRE(!archive_entry_path_safe("a\\b"));
}

static void test_release_parse()
{
    release_t release;

    REQUIRE(release_parse(VALID, &release, ""));
    REQUIRE(release.date == "2026-10-14");
    REQUIRE(release.filename == "web-888-2026-10-14.zip");
    REQUIRE(release.link == "https://www.rx-888.com/files/web-888-2026-10-14.zip");
    REQUIRE(release.mirror == "");
    REQUIRE(release.changes == "one\ntwo");
    REQUIRE(release.maj == 2026 && release.min == 1014);

    // a manifest may name a mirror, but not one reachable over plaintext
    REQUIRE(release_parse(
        "{\"date\":\"2026-10-14\",\"downloads\":[{\"filename\":\"a.zip\","
        "\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\","
        "\"link\":\"https://www.rx-888.com/a.zip\",\"mirror\":\"https://mirror.example/a.zip\"}]}", &release, ""));
    REQUIRE(release.mirror == "https://mirror.example/a.zip");

    REQUIRE(!release_parse(
        "{\"date\":\"2026-10-14\",\"downloads\":[{\"filename\":\"a.zip\","
        "\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\","
        "\"link\":\"https://www.rx-888.com/a.zip\",\"mirror\":\"http://mirror.example/a.zip\"}]}", &release, ""));

    // each field the downloader and unpacker rely on has to be present and shaped
    REQUIRE(!release_parse("{\"date\":\"2026-10-14\",\"downloads\":[]}", &release, ""));
    REQUIRE(!release_parse("{\"date\":\"2026-10-14\"}", &release, ""));
    REQUIRE(!release_parse("{\"date\":\"2026-10-14\",\"downloads\":{}}", &release, ""));
    REQUIRE(!release_parse("{}", &release, ""));
    REQUIRE(!release_parse("", &release, ""));
    REQUIRE(!release_parse("not json", &release, ""));
    REQUIRE(!release_parse("[1,2]", &release, ""));
    REQUIRE(!release_parse("{\"date\":\"2026-13-14\",\"downloads\":[{}]}", &release, ""));

    char bad[512];

    // wrong sha256 length or characters
    sprintf(bad, "{\"date\":\"2026-10-14\",\"downloads\":[{"
        "\"filename\":\"a.zip\",\"sha256\":\"abc\","
        "\"link\":\"https://www.rx-888.com/a.zip\"}]}");
    REQUIRE(!release_parse(bad, &release, ""));
    sprintf(bad, "{\"date\":\"2026-10-14\",\"downloads\":[{"
        "\"filename\":\"a.zip\","
        "\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcde!\","
        "\"link\":\"https://www.rx-888.com/a.zip\"}]}");
    REQUIRE(!release_parse(bad, &release, ""));

    // a filename that would escape the update directory, or a plaintext link
    sprintf(bad, "{\"date\":\"2026-10-14\",\"downloads\":[{"
        "\"filename\":\"../escape.zip\","
        "\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\","
        "\"link\":\"https://www.rx-888.com/a.zip\"}]}");
    REQUIRE(!release_parse(bad, &release, ""));
    sprintf(bad, "{\"date\":\"2026-10-14\",\"downloads\":[{"
        "\"filename\":\"a.zip\","
        "\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\","
        "\"link\":\"http://www.rx-888.com/a.zip\"}]}");
    REQUIRE(!release_parse(bad, &release, ""));

    // with a loopback base the package may be http, but only under that base
    const char *base = "http://127.0.0.1:8073/api";
    const char *loopback = "{\"date\":\"2026-10-14\",\"downloads\":[{\"filename\":\"a.zip\",\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\",\"link\":\"http://127.0.0.1:8073/api/a.zip\"}]}";
    REQUIRE(release_parse(loopback, &release, base));
    REQUIRE(!release_parse(loopback, &release, "http://127.0.0.1:8073/other"));
    REQUIRE(!release_parse(loopback, &release, ""));

    // non-string values where a string is required
    REQUIRE(!release_parse("{\"date\":20261014,\"downloads\":[{}]}", &release, ""));

    // a manifest naming an apk package is accepted, and one naming a file that
    // only looks like one is not
    REQUIRE(release_parse(
        "{\"date\":\"2027-01-02\",\"downloads\":[{\"filename\":\"web888-server-2027.102-r0.apk\","
        "\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\","
        "\"link\":\"https://www.rx-888.com/files/web888-server-2027.102-r0.apk\"}]}", &release, ""));
    REQUIRE(release.filename == "web888-server-2027.102-r0.apk");
    REQUIRE(release.maj == 2027 && release.min == 102);

    REQUIRE(!release_parse(
        "{\"date\":\"2027-01-02\",\"downloads\":[{\"filename\":\"payload.apk\","
        "\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\","
        "\"link\":\"https://www.rx-888.com/files/payload.apk\"}]}", &release, ""));

    // more nesting than the fixed token table can hold is rejected, not truncated
    std::string deep = "{\"release\":{\"date\":\"2026-10-14\",\"downloads\":[{";
    for (int i = 0; i < 60; i++)
        deep += "{\"a\":" + std::string(1, '0' + (i % 10)) + "},";
    deep += "{\"filename\":\"a.zip\","
        "\"sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\","
        "\"link\":\"https://www.rx-888.com/a.zip\"}]}}";
    REQUIRE(!release_parse(deep.c_str(), &release, ""));
}

int main()
{
    test_url_rules();
    test_date_to_version();
    test_sha256();
    test_filenames();
    test_apk_filenames();
    test_apk_package_name();
    test_package_publish_steps();
    test_apkovl_service_paths();
    test_apkovl_service_state();
    test_archive_entries();
    test_release_parse();

    printf("update_release: OK\n");
    return 0;
}
