/*
--------------------------------------------------------------------------------
This library is free software; you can redistribute it and/or
modify it under the terms of the GNU Library General Public
License as published by the Free Software Foundation; either
version 2 of the License, or (at your option) any later version.
This library is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
Library General Public License for more details.
You should have received a copy of the GNU Library General Public
License along with this library; if not, write to the
Free Software Foundation, Inc., 51 Franklin St, Fifth Floor,
Boston, MA  02110-1301, USA.
--------------------------------------------------------------------------------
*/

// Copyright (c) 2016 John Seamons, ZL4VO/KF6VO

#include "types.h"
#include "config.h"
#include "kiwi.h"
#include "mem.h"
#include "misc.h"
#include "str.h"
#include "timer.h"
#include "web.h"
#include "cfg.h"
#include "coroutines.h"
#include "net.h"
#include "rx.h"
#include "rx_util.h"
#include "services.h"
#include "peri.h"
#include "sha256.h"
#include "update_release.h"
#ifdef NATIVE_HARNESS
#include "system.h"
#endif

#include <types.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

#include <set>
#include <string>
#include <vector>

static bool update_pending = false, update_task_running = false, update_in_progress = false;
static bool update_restart_required = false;
static time_t last_update_check;
static u4_t next_update_check;
static int pending_maj = -1, pending_min = -1;
static std::string pending_date, pending_filename, pending_changes;
static std::string requested_release_date;

static bool file_auto_download_check = false;
static bool file_auto_download_oneshot = false;

static const long update_download_timeout_s = 120;
static const u4_t update_check_interval_s = 24 * 60 * 60;

static const char* update_root()
{
#ifdef NATIVE_HARNESS
    const char* root = getenv("WEBSDR_UPDATE_ROOT");
    if (root != NULL && root[0] == '/')
        return root;
#endif
    return "/media/mmcblk0p1";
}

static std::string update_dir()
{
    return std::string(update_root()) + "/update";
}

// Where the card keeps the package the next boot installs. The card survives a
// reboot and is mounted read-only before anything runs; the RAM disk that holds
// every program on this receiver does not survive it.
static std::string package_dir()
{
    return std::string(update_root()) + "/packages";
}

// The directory the package's own paths are relative to. On the receiver that
// is "/", because the service it carries belongs in the real /etc that the boot
// reads back from the card; a native harness is confined to its update root and
// gets the same tree one level down.
static std::string package_root_dir()
{
#ifdef NATIVE_HARNESS
    return update_root();
#else
    return "/";
#endif
}

// The binary an installed system would run. On the receiver that is the file the
// web888-server package owns; the harness installer writes into the update root
// it is allowed to write, which is where its comparison has always been made.
static std::string installed_binary()
{
#ifdef NATIVE_HARNESS
    return std::string(update_root()) + "/websdr.bin";
#else
    return std::string(DIR_BIN) + "/websdr.bin";
#endif
}

// Releases are published on GitHub, so GitHub is where an update asks what the
// newest one is. It used to ask a hand-maintained proxy that described the same
// release a second time and pointed its "link" back at GitHub: two descriptions
// with only a person keeping them in step, and a receiver could be offered a file
// name the release page did not carry. The release page's own API makes the asset
// an operator uploaded the asset a receiver downloads, and its digest the one
// checked.
//
// Unauthenticated, the API answers 60 requests an hour per address. A receiver
// asks once a day and once per admin check, which is nowhere near that, so no
// caching or conditional request is worth the state it would need. What does
// belong here is reporting the API's own explanation when it refuses, because a
// rate-limit answer and a deleted release otherwise look identical to the operator.
static const char* release_api_base()
{
#ifdef NATIVE_HARNESS
    const char* base = getenv("WEBSDR_UPDATE_API_BASE");
    if (base != NULL && strncmp(base, "http://127.0.0.1:", 17) == 0)
        return base;
#endif
    return "https://api.github.com/repos/RaspSDR/server";
}

// How many releases to ask for. The single-release endpoints answer for one, and
// the two calls that need a list are bounded rather than "everything", so the
// token budget in net/update_release.cpp has a fixed size to fit: 24 releases and
// 107 KB is the whole of this repository's history today.
static const int release_check_page_size = 10;
static const int release_list_page_size = 20;

// the only base an http release link may be fetched from; empty in production,
// where a link then has to be https
static std::string release_url_base()
{
#ifdef NATIVE_HARNESS
    const char* base = release_api_base();
    if (strncmp(base, "http://127.0.0.1:", 17) == 0)
        return base;
#endif
    return "";
}

enum fail_reason_e {
    FAIL_NONE = 0,
    FAIL_FS_FULL = 1,
    FAIL_NO_INET = 2,
    FAIL_NO_GITHUB = 3,
    FAIL_GIT = 4,
    FAIL_VERSION = 5,
    FAIL_DOWNLOAD = 6,
    FAIL_CHECKSUM = 7,
    FAIL_INSTALL = 8
};
fail_reason_e fail_reason;

static bool sha256_file(const char* filename, char actual[65]);

static void update_restart_required_refresh()
{
    char running_digest[65], installed_digest[65];
    update_restart_required = sha256_file("/proc/self/exe", running_digest) &&
                              sha256_file(installed_binary().c_str(), installed_digest) &&
                              strcmp(running_digest, installed_digest) != 0;
}

static void report_result(conn_t* conn) {
    // let admin interface know result
    assert(conn != NULL);
    char* date_m = kiwi_str_encode((char*)__DATE__);
    char* time_m = kiwi_str_encode((char*)__TIME__);
    char* release_date_m = kiwi_str_encode((char*)pending_date.c_str());
    char* release_filename_m = kiwi_str_encode((char*)pending_filename.c_str());
    char* release_changes_m = kiwi_str_encode((char*)pending_changes.c_str());
    send_msg(conn, false, "MSG update_cb="
                          "{\"f\":%d,\"p\":%d,\"i\":%d,\"r\":%d,\"g\":%d,\"rr\":%d,"
                          "\"v1\":%d,\"v2\":%d,\"p1\":%d,\"p2\":%d,\"d\":\"%s\",\"t\":\"%s\","
                          "\"rd\":\"%s\",\"rf\":\"%s\",\"rc\":\"%s\",\"lc\":%lld}",
             fail_reason, update_pending, update_in_progress, rx_chans, gps_chans,
             update_restart_required, version_maj, version_min, pending_maj, pending_min, date_m, time_m,
             release_date_m, release_filename_m, release_changes_m, (long long) last_update_check);
    kiwi_ifree(date_m, "date_m");
    kiwi_ifree(time_m, "time_m");
    kiwi_ifree(release_date_m, "release_date_m");
    kiwi_ifree(release_filename_m, "release_filename_m");
    kiwi_ifree(release_changes_m, "release_changes_m");
}

static void report_progress(conn_t* conn, const char* msg) {
    // let admin interface know result
    assert(conn != NULL);
    char* msg_m = kiwi_str_encode((char*)msg);
    send_msg(conn, false, "MSG update_cb={\"msg\":\"%s\"}\n", msg_m);

    kiwi_ifree(msg_m, "msg_m");
}

static bool sha256_file(const char* filename, char actual[65])
{
    FILE* fp = fopen(filename, "rb");
    if (fp == NULL)
        return false;

    SHA256_CTX ctx;
    sha256_init(&ctx);
    u1_t buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), fp)) != 0)
        sha256_update(&ctx, buf, n);
    bool ok = !ferror(fp);
    fclose(fp);
    if (!ok)
        return false;

    u1_t digest[32];
    sha256_final(&ctx, digest);
    for (int i = 0; i < 32; i++)
        snprintf(&actual[i * 2], 3, "%02x", digest[i]);
    actual[64] = '\0';
    return true;
}

static bool sha256_file_matches(const char* filename, const std::string& expected)
{
    char actual[65];
    if (!sha256_file(filename, actual))
        return false;
    return strcasecmp(actual, expected.c_str()) == 0;
}

// One source per release: the asset GitHub's own release page names, over https,
// under the digest the same page reports. The digest also stops a truncated
// attempt from being installed. archive_path is the verified file to publish,
// which can be the package already on the card rather than a new download.
static bool download_release(conn_t* conn, bool report, const release_t& release,
    std::string* archive_path)
{
    std::string archive = update_dir() + "/" + release.filename;
    std::string published = package_dir() + "/" + release.filename;
    struct stat st;
    if (stat(archive.c_str(), &st) == 0 && sha256_file_matches(archive.c_str(), release.sha256)) {
        if (archive_path != NULL)
            *archive_path = archive;
        if (report) report_progress(conn, "Using previously downloaded verified release package");
        return true;
    }
    if (stat(published.c_str(), &st) == 0 && S_ISREG(st.st_mode) &&
            sha256_file_matches(published.c_str(), release.sha256)) {
        if (archive_path != NULL)
            *archive_path = published;
        if (report) report_progress(conn, "Using verified release package from the SD card");
        return true;
    }
    if (stat(archive.c_str(), &st) == 0 || errno != ENOENT)
        unlink(archive.c_str());

    for (int attempt = 1; attempt <= 3; attempt++) {
        if (report) {
            char* msg;
            asprintf(&msg, "Downloading release package %s (attempt %d of 3)",
                     release.filename.c_str(), attempt);
            report_progress(conn, msg);
            kiwi_asfree(msg);
        }

        int status = curl_get_file_resume(release.link.c_str(), archive.c_str(), update_download_timeout_s);
        if (status == 0) {
            if (sha256_file_matches(archive.c_str(), release.sha256)) {
                if (archive_path != NULL)
                    *archive_path = archive;
                return true;
            }
            lprintf("UPDATE: downloaded release package checksum did not match on attempt %d\n", attempt);
            unlink(archive.c_str());
        }
        else if (status == -2) {
            lprintf("UPDATE: stored partial download cannot be resumed; restarting transfer\n");
            unlink(archive.c_str());
        }
    }
    return false;
}

static bool update_dir_create()
{
    std::string dir = update_dir();
    if (mkdir(dir.c_str(), 0755) == 0 || errno == EEXIST)
        return true;

    lprintf("UPDATE: unable to create %s: %s\n", dir.c_str(), strerror(errno));
    fail_reason = FAIL_INSTALL;
    return false;
}

// apk and lbu are programs the receiver has and the machine running a native
// test does not, so the steps marked as needing them are skipped in the
// harness. The file steps still run, and they are the ones that decide what an
// update leaves on the card for the next boot.
static bool run_apk_steps(const std::vector<apk_step_t>& steps)
{
    for (const auto& step : steps) {
#ifdef NATIVE_HARNESS
        if (step.needs_target) {
            lprintf("UPDATE: native harness does not run '%s'\n", step.command.c_str());
            continue;
        }
#endif
        lprintf("UPDATE: %s\n", step.command.c_str());

        int status = system(step.command.c_str());
        if (status != 0) {
            lprintf("UPDATE: '%s' failed (status %d)\n", step.command.c_str(), status);
            fail_reason = FAIL_INSTALL;
            return false;
        }
    }
    return true;
}

// The scripts the receiver's boot reads out of /etc, as the CMake build of the
// same files put them into this binary (web888_apkovl_services.cpp). They travel
// with the server because the update is the only thing that can reach a receiver
// whose card image predates them, and it cannot get them from the card (nothing
// there has a version) or out of the downloaded package (a running server does not
// unpack payloads, and a service that only appears when the package is installed
// during a boot is a service openrc never starts).

// Write each script beside where it belongs; renaming them into place is a set of
// steps that follows. Written under the same directory because a rename only
// stays atomic within one filesystem, and /etc is a RAM disk whose contents an
// update saves onto the card: a half-written file there is a half-written file the
// next boot reads, and it is the one file that boot needs in order to have a
// receiver at all.
static bool write_apkovl_services()
{
    for (int i = 0; kiwi_apkovl_services[i].text != NULL; i++) {
        const apkovl_service_t& service = kiwi_apkovl_services[i];
        const std::string staged = apkovl_service_staged_file(package_root_dir(), service.path);

        FILE* fp = fopen(staged.c_str(), "w");
        if (fp == NULL) {
            lprintf("UPDATE: unable to write %s: %s\n", staged.c_str(), strerror(errno));
            fail_reason = FAIL_INSTALL;
            return false;
        }

        const size_t len = strlen(service.text);
        bool ok = (fwrite(service.text, 1, len, fp) == len);
        if (fclose(fp) != 0)
            ok = false;

        if (!ok) {
            lprintf("UPDATE: %s was not written in full\n", staged.c_str());

            // including the ones this loop already wrote: none of them is in
            // place, and a leftover copy next to a script the boot reads is a
            // file an operator has to notice and delete
            for (int done = 0; done <= i; done++)
                unlink(apkovl_service_staged_file(package_root_dir(), kiwi_apkovl_services[done].path).c_str());

            fail_reason = FAIL_INSTALL;
            return false;
        }
    }

    return true;
}

// A release that is an apk package replaces the package on the card and stops
// there. Nothing is unpacked and nothing is installed into the running system:
// the reboot that follows installs it, which is the same way every other program
// on this receiver arrives -- the RAM disk is rebuilt at every boot from the
// packages the card carries.
static int build_package(conn_t* conn, bool report, const release_t& release)
{
    if (!update_dir_create())
        return EXIT_FAILURE;

    std::string archive;
    if (!download_release(conn, report, release, &archive)) {
        fail_reason = FAIL_DOWNLOAD;
        return EXIT_FAILURE;
    }

    // Release selection only accepts a name shaped like a package, so the name the
    // boot service globs for is always there by now. It is used to prune the
    // version this one replaces, which is why it has to be the name and not a
    // guess.
    const std::string package_name = apk_package_name(release.filename);
    if (package_name.empty()) {
        lprintf("UPDATE: %s is not a package name\n", release.filename.c_str());
        fail_reason = FAIL_VERSION;
        return EXIT_FAILURE;
    }

    apk_install_t install;
    install.archive = archive;
    install.package_dir = package_dir();
    install.root_dir = package_root_dir();
    install.package_name = package_name;
    install.filename = release.filename;

    // Before the package is put where the boot will find it: a card that carries
    // a package and nothing that installs it boots into a receiver that is not
    // there, so this is done first and saved first. On an image built with the
    // package this normally changes nothing and costs nothing, because the
    // service and its runlevel link are already what they should be.
    if (apkovl_services_need_change(install.root_dir)) {
        if (report) report_progress(conn, "Installing the services that apply the package at boot");
        if (!write_apkovl_services())
            return EXIT_FAILURE;
        if (!run_apk_steps(apkovl_service_enable_steps(install.root_dir)))
            return EXIT_FAILURE;
    }

    if (report) report_progress(conn, "Installing release package to the card");
    if (!run_apk_steps(package_publish_steps(install)))
        return EXIT_FAILURE;

    // The process answering this request is still the one that booted, and the
    // package now on the card is newer, so a reboot is required -- the file
    // comparison the image path uses cannot see it, because nothing in the
    // running system was written. update_init() clears it on the next boot, when
    // the binary this process is running is the one /usr/bin has.
    update_restart_required = true;
    return EXIT_SUCCESS;
}

static int update_build(conn_t* conn, bool report, const release_t& release)
{
    if (!is_apk_release_filename(release.filename)) {
        lprintf("UPDATE: refusing release without a web888-server apk asset\n");
        fail_reason = FAIL_VERSION;
        return EXIT_FAILURE;
    }

    sd_enable(true);
    int status = build_package(conn, report, release);
    sd_enable(false);
    return status;
}

// What a release answer that could not be used actually said. The API's own
// message is short and names the reason; anything else is reported squashed and
// truncated, which is enough to tell JSON from an error page from an empty reply
// without filling the console.
static std::string answer_summary(kstr_t* body)
{
    if (body == NULL)
        return "<no answer>";

    std::string text = kstr_sp(body);
    std::string message;
    size_t at = text.find("\"message\"");
    if (at != std::string::npos) {
        size_t from = text.find('"', at + 9);
        size_t to = (from == std::string::npos)? std::string::npos : text.find('"', from + 1);
        if (from != std::string::npos && to != std::string::npos)
            message = text.substr(from + 1, to - from - 1);
    }

    std::string summary;
    for (size_t i = 0; i < text.size() && i < 200; i++) {
        char ch = text[i];
        summary += (ch == '\n' || ch == '\r' || ch == '\t')? ' ' : ch;
    }
    if (text.size() > 200)
        summary += "...";

    return message.empty()? ("body: " + summary) : ("message: " + message + " [" + summary + "]");
}

static void _update_task(void* param) {
    conn_t* conn = (conn_t*)FROM_VOID_PARAM(param);
    bool force_check = (conn && conn->update_check == FORCE_CHECK);
    bool force_release = (conn && (conn->update_check == FORCE_RELEASE_BUILD ||
                                   conn->update_check == FORCE_RELEASE_BUILD_REBOOT));
    bool force_build = (conn && (conn->update_check == FORCE_BUILD || conn->update_check == FORCE_BUILD_REBOOT ||
                                 force_release));
    bool force_build_reboot = (conn && (conn->update_check == FORCE_BUILD_REBOOT ||
                                        conn->update_check == FORCE_RELEASE_BUILD_REBOOT));
    bool report = (force_check || force_build);
    bool release_changed, update_download, update_install;
    int status, http_status = 0;
    kstr_t* metadata = NULL;
    release_t release;
    std::string metadata_url;
    fail_reason = FAIL_NONE;
    pending_maj = pending_min = -1;
    pending_date.clear();
    pending_filename.clear();
    pending_changes.clear();

    update_in_progress = true;
    last_update_check = time(NULL);

    bool err;
    // The stored key still predates GitHub's vocabulary, where the channel that
    // takes releases marked Pre-release was called Alpha; the labels the operator
    // sees now match the release page. Renaming the key itself needs a
    // configuration migration, which is in TODO.txt, not this line.
    bool pre_release = admcfg_bool("update_channel", &err, CFG_OPTIONAL);
    if (err) pre_release = true;

    lprintf("UPDATE: checking for updates\n");
    if (force_check) update_pending = false; // don't let pending status override version reporting when a forced check

    if (report) report_progress(conn, "Getting latest release information");
    if (force_release)
        metadata_url = std::string(release_api_base()) + "/releases/tags/" +
                       RELEASE_TAG_PREFIX + requested_release_date;
    else if (pre_release)
        // /releases/latest is, by GitHub's definition, the newest release that is
        // not marked Pre-release. That channel wants the newest including those,
        // and the only way to see a Pre-release is the list.
        metadata_url = std::string(release_api_base()) + "/releases?per_page=" +
                       std::to_string(release_check_page_size);
    else
        metadata_url = std::string(release_api_base()) + "/releases/latest";

    // Keep the body an error status came with: "API rate limit exceeded" and
    // "Not Found" are the difference between waiting and republishing.
    metadata = curl_get_reply(metadata_url.c_str(), 15, &status, &http_status);

    std::vector<github_release_t> releases;
    std::string skip_reason;
    // A release is only offered from an answer the release host agreed to. The
    // body is kept when the status is an error because that body is the reason
    // (rate limit, deleted release), but a page that says "I could not do that"
    // is not a release list however well it transferred.
    bool answer_ok = (metadata != NULL && status == 0 && http_status / 100 == 2 &&
                      github_releases_parse(kstr_sp(metadata), &releases));
    // A release chosen from the list is one the operator can see, so it is offered
    // whatever the channel filter did to the list.
    bool found = answer_ok && release_select(releases, (force_release || pre_release),
                                             release_url_base(), &release, &skip_reason);

    // Say out loud which releases were looked at and passed over, and why: an
    // operator comparing the release page with what the receiver reports needs the
    // list, and a skipped Pre-release or draft is the answer more often than a
    // download failure is.
    if (!skip_reason.empty())
        lprintf("UPDATE: passed over by %s:\n%s", metadata_url.c_str(), skip_reason.c_str());

    if (!found) {
        lprintf("UPDATE: no release offered by %s (curl status %d, http %d)\n",
                metadata_url.c_str(), status, http_status);

        // Also when the answer parsed: {"message":"API rate limit exceeded"} parses
        // as an object with no release in it, and that message is the whole answer
        // to an operator's "why has my receiver not updated".
        lprintf("UPDATE: release answer: %s\n", answer_summary(metadata).c_str());
        if (metadata) kstr_free(metadata);
        fail_reason = FAIL_VERSION;
        if (report) report_result(conn);
        goto common_return;
    }

    pending_maj = release.maj;
    pending_min = release.min;
    pending_date = release.date;
    pending_filename = release.filename;
    pending_changes = release.changes;
    release_changed = (pending_maj > version_maj || (pending_maj == version_maj && pending_min > version_min));
    update_download = (admcfg_bool("update_check", NULL, CFG_REQUIRED) == true);
    update_install = (admcfg_bool("update_install", NULL, CFG_REQUIRED) == true);
    kstr_free(metadata);

    {
        if (kiwi_file_exists("/root/config/force_update")) {
            release_changed = true;
            update_install = true;
        }
    }

    if (force_check) {
        update_in_progress = false;
        if (release_changed)
            lprintf("UPDATE: release changed (current %d.%d, new %d.%d), but check only\n",
                    version_maj, version_min, pending_maj, pending_min);
        else
            lprintf("UPDATE: running the most current release\n");

        if (report) report_result(conn);
        goto common_return;
    }
    else

        if (release_changed && !update_install && !force_build) {
        lprintf("UPDATE: release changed (current %d.%d, new %d.%d), automatic install not enabled\n",
                version_maj, version_min, pending_maj, pending_min);

        if (update_download) {
            lprintf("UPDATE: downloading release package for later installation\n");
            sd_enable(true);
            bool downloaded = update_dir_create() && download_release(NULL, false, release, NULL);
            sd_enable(false);
            if (!downloaded) {
                if (fail_reason == FAIL_NONE)
                    fail_reason = FAIL_DOWNLOAD;
                lprintf("UPDATE: automatic release download failed\n");
            }
        }
    }
    else

        if (release_changed || force_build) {
        lprintf("UPDATE: installing release, current %d.%d, new %d.%d\n",
                version_maj, version_min, pending_maj, pending_min);

        u4_t build_time = timer_sec();
        status = update_build(conn, report, release);

        if (status) {
            lprintf("UPDATE: installation failed\n");
            if (force_build && report) report_result(conn);
            goto common_return;
        }

        lprintf("UPDATE: build took %d secs\n", timer_sec() - build_time);
        bool reboot = force_build? force_build_reboot : admcfg_bool("update_reboot", NULL, CFG_REQUIRED);
        if (reboot) {
            lprintf("UPDATE: rebooting after successful installation\n");
#ifdef NATIVE_HARNESS
            system_reboot();
#else
            system("sleep 3; reboot");
#endif
        } else {
            lprintf("UPDATE: update installed; reboot is required to activate it\n");
            if (report) {
                update_in_progress = false;
                report_result(conn);
                report_progress(conn, "Update installed. Reboot the receiver to activate it.");
            }
        }
    }
    else {
        lprintf("UPDATE: release %d.%d is current\n", version_maj, version_min);
    }

common_return:
    if (file_auto_download_oneshot) {
        file_auto_download_oneshot = false;
        // printf("file_GET: update check normal\n");
        file_GET(TO_VOID_PARAM(FILE_DOWNLOAD_DIFF_RESTART));
    }

    if (conn) conn->update_check = WAIT_UNTIL_NO_USERS; // restore default
    requested_release_date.clear();
    update_pending = update_task_running = update_in_progress = false;
}

// called at update check TOD, on each user logout in case update is pending or on demand by admin UI
void check_for_update(update_check_e type, conn_t* conn) {
#ifdef NATIVE_HARNESS
    const char* automatic = getenv("WEBSDR_UPDATE_AUTOMATIC");
    if (type == WAIT_UNTIL_NO_USERS && (automatic == NULL || strcmp(automatic, "1") != 0))
        return;
#endif

    bool force = (type != WAIT_UNTIL_NO_USERS);

    if (force) {
        lprintf("UPDATE: force %s by admin\n", (type == FORCE_CHECK) ? "update check" : "build");
        assert(conn != NULL);
        if (update_task_running) {
            lprintf("UPDATE: update task already running\n");
            report_result(conn);
            return;
        }
        else {
            conn->update_check = type;
        }
    }

    if (file_auto_download_check) {
        file_auto_download_oneshot = true;
        file_auto_download_check = false;
    }

    if ((force || (update_pending && rx_count_server_conns(EXTERNAL_ONLY) == 0)) && !update_task_running) {
        update_task_running = true;
        CreateTask(_update_task, TO_VOID_PARAM(conn), ADMIN_PRIORITY);
    }
}

void update_init()
{
    update_restart_required_refresh();
}

void update_start()
{
    next_update_check = timer_sec() + update_check_interval_s;
    update_pending = true;
    check_for_update(WAIT_UNTIL_NO_USERS, NULL);
}

void update_send_status(conn_t* conn)
{
    assert(conn != NULL);
    report_result(conn);
}

void update_send_release_list(conn_t* conn)
{
    assert(conn != NULL);
    // The picker is where an operator installs a release that is not the newest
    // one, so it has to be the same query the check makes rather than a second
    // description of the releases somewhere else.
    int status;
    int http_status = 0;
    bool err;
    bool pre_release = admcfg_bool("update_channel", &err, CFG_OPTIONAL);
    if (err) pre_release = true;

    std::string releases_url = std::string(release_api_base()) + "/releases?per_page=" +
        std::to_string(release_list_page_size);
    kstr_t* reply = curl_get_reply(releases_url.c_str(), 20, &status, &http_status);

    std::vector<github_release_t> releases;
    if (reply == NULL || status != 0 || http_status / 100 != 2 ||
        !github_releases_parse(kstr_sp(reply), &releases)) {
        lprintf("UPDATE: release list from %s unusable (http %d): %s\n",
                releases_url.c_str(), http_status, answer_summary(reply).c_str());
        if (reply) kstr_free(reply);
        send_msg_encoded(conn, "MSG", "release_list_cb", "%s",
                         "{\"error\":\"Unable to retrieve release list\"}");
        return;
    }

    std::string list = release_list_json(releases, pre_release, release_url_base());
    kstr_free(reply);

    std::set<std::string> local_releases;
    const std::string dirs[] = { update_dir(), package_dir() };
    for (const std::string& dir : dirs) {
        DIR* dp = opendir(dir.c_str());
        if (dp == NULL)
            continue;
        struct dirent* entry;
        while ((entry = readdir(dp)) != NULL) {
            std::string filename = entry->d_name;
            if (!is_apk_release_filename(filename))
                continue;
            std::string path = dir + "/" + filename;
            struct stat st;
            if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
                continue;
            local_releases.insert(filename);
        }
        closedir(dp);
    }

    std::string response = "{\"local\":[";
    bool first = true;
    for (std::set<std::string>::const_iterator it = local_releases.begin();
            it != local_releases.end(); ++it) {
        if (!first)
            response += ",";
        response += "\"" + *it + "\"";
        first = false;
    }
    response += "],";
    response += list.substr(1);

    send_msg_encoded(conn, "MSG", "release_list_cb", "%s", response.c_str());
}

void update_install_release(const char* date, bool reboot, conn_t* conn)
{
    assert(conn != NULL);
    if (strlen(date) != 8) {
        lprintf("UPDATE: invalid requested release date\n");
        report_progress(conn, "Invalid release selection.");
        return;
    }
    for (const char* p = date; *p != '\0'; p++) {
        if (!isdigit((unsigned char) *p)) {
            lprintf("UPDATE: invalid requested release date\n");
            report_progress(conn, "Invalid release selection.");
            return;
        }
    }

    requested_release_date = date;
    check_for_update(reboot? FORCE_RELEASE_BUILD_REBOOT : FORCE_RELEASE_BUILD, conn);
}

// called at the top of each minute
void schedule_update(int min) {
    (void) min;
    u4_t now = timer_sec();
    if (next_update_check == 0 || now < next_update_check)
        return;

    lprintf("UPDATE: 24-hour check scheduled\n");
    next_update_check = now + update_check_interval_s;
    update_pending = true;
    check_for_update(WAIT_UNTIL_NO_USERS, NULL);
}
