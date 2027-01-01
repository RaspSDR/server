#include "update_release.h"

#include "types.h"
#include "jsmn_ext.h"

#include <string.h>
#include <ctype.h>
#include <stdio.h>
#include <sys/stat.h>

bool is_https_url(const std::string& url)
{
    return url.compare(0, 8, "https://") == 0;
}

bool url_matches_base(const std::string& url, const std::string& base)
{
    return !base.empty() && url.compare(0, base.size(), base) == 0;
}

bool is_valid_release_url(const std::string& url, const std::string& loopback_base)
{
    if (!loopback_base.empty())
        return url_matches_base(url, loopback_base);
    return is_https_url(url);
}

static int json_skip(const jsmntok_t* tok, int index)
{
    int next = index + 1;
    for (int i = 0; i < tok[index].size; i++)
        next = json_skip(tok, next);
    return next;
}

static bool json_token_eq(const char* json, const jsmntok_t* tok, const char* value)
{
    int len = tok->end - tok->start;
    return tok->type == JSMN_STRING && (int) strlen(value) == len &&
        strncmp(&json[tok->start], value, len) == 0;
}

static int json_object_value(const char* json, const jsmntok_t* tok, int object, const char* key)
{
    if (tok[object].type != JSMN_OBJECT)
        return -1;

    int pos = object + 1;
    for (int i = 0; i < tok[object].size; i++) {
        if (json_token_eq(json, &tok[pos], key))
            return pos + 1;
        pos = json_skip(tok, pos + 1);
    }
    return -1;
}

static bool json_string_value(const char* json, const jsmntok_t* tok, int index, std::string* value)
{
    if (index < 0 || tok[index].type != JSMN_STRING)
        return false;
    value->assign(&json[tok[index].start], tok[index].end - tok[index].start);
    return true;
}

bool release_date_to_version(const std::string& date, int* maj, int* min)
{
    if (date.size() != 10 || date[4] != '-' || date[7] != '-')
        return false;

    // sscanf() accepts a short field followed by junk ("2026-10-1 "), so check
    // the whole layout before reading the numbers
    for (int i = 0; i < 10; i++) {
        if (i != 4 && i != 7 && !isdigit((unsigned char) date[i]))
            return false;
    }

    int year, month, day;
    if (sscanf(date.c_str(), "%4d-%2d-%2d", &year, &month, &day) != 3 ||
        month < 1 || month > 12 || day < 1 || day > 31)
        return false;

    *maj = year;
    *min = month * 100 + day;
    return true;
}

bool is_hex_sha256(const std::string& sha256)
{
    if (sha256.size() != 64)
        return false;
    for (size_t i = 0; i < sha256.size(); i++) {
        if (!isxdigit((unsigned char) sha256[i]))
            return false;
    }
    return true;
}

static bool filename_ends_with(const std::string& filename, const char* suffix)
{
    const size_t len = strlen(suffix);
    return filename.size() > len && filename.compare(filename.size() - len, len, suffix) == 0;
}
bool is_safe_release_filename(const std::string& filename)
{
    // The suffix decides how the release is installed, so a name that ends in
    // anything else is rejected rather than guessed at.
    if (!filename_ends_with(filename, ".zip") && !filename_ends_with(filename, ".apk"))
        return false;

    for (size_t i = 0; i < filename.size(); i++) {
        unsigned char ch = filename[i];
        if (!isalnum(ch) && ch != '.' && ch != '_' && ch != '-')
            return false;
    }
    return true;
}

// An apk file name is "pkgname-pkgver-rN.apk", and the package name inside it
// has to match, so a release cannot name an arbitrary file and have it
// installed as the receiver. Checking the shape here is what lets the install
// use the name it was given instead of trusting the archive.
static bool is_apk_package_filename(const std::string& filename)
{
    if (!filename_ends_with(filename, ".apk"))
        return false;

    // "<name>-<something starting with a digit>-r<digits>" before the suffix
    const std::string stem = filename.substr(0, filename.size() - 4);
    const size_t revision = stem.rfind("-r");
    if (revision == std::string::npos || revision + 2 >= stem.size())
        return false;

    for (size_t i = revision + 2; i < stem.size(); i++) {
        if (!isdigit((unsigned char) stem[i]))
            return false;
    }

    // the '-' before the revision, not the revision's own '-'
    if (revision == 0)
        return false;
    const size_t version = stem.rfind('-', revision - 1);
    if (version == std::string::npos || version == 0 || version + 1 >= revision)
        return false;

    // apk writes the version as digits and dots followed by "-rN"; a segment
    // that is not that is not a package version, whatever the file is called
    for (size_t i = version + 1; i < revision; i++) {
        if (!isdigit((unsigned char) stem[i]) && stem[i] != '.')
            return false;
    }

    return true;
}

bool is_apk_release_filename(const std::string& filename)
{
    return is_safe_release_filename(filename) && is_apk_package_filename(filename);
}

std::string apk_package_name(const std::string& filename)
{
    if (!is_apk_package_filename(filename))
        return "";

    const std::string stem = filename.substr(0, filename.size() - 4);
    const size_t revision = stem.rfind("-r");
    return stem.substr(0, stem.rfind('-', revision - 1));
}

bool is_installable_release_filename(const std::string& filename)
{
    return filename_ends_with(filename, ".zip") || is_apk_release_filename(filename);
}

// The text CMakeLists.txt embeds from packaging/apkovl/etc/init.d/ , one symbol
// per file, named after the file. tests/test_package_paths.js checks this list
// against the file list there, so a service added on one side without the other
// fails a test instead of booting a receiver with no script to run it.
extern const char kiwi_apkovl_web888_install[];
extern const char kiwi_apkovl_sdrd[];
extern const char kiwi_apkovl_gps_link[];

const apkovl_service_t kiwi_apkovl_services[] = {
    { "etc/init.d/web888-install", "web888-install", "boot",    kiwi_apkovl_web888_install },

    // default, not boot: these are the services that run the receiver, and they
    // have to come up after the network, gpsd and the clock. Their scripts are in
    // the apkovl rather than in the package for the reason recorded in
    // CMakeLists.txt -- openrc has to read them before the package is installed.
    { "etc/init.d/sdrd",           "sdrd",           "default", kiwi_apkovl_sdrd },
    { "etc/init.d/gps-link",       "gps-link",       "default", kiwi_apkovl_gps_link },

    { NULL, NULL, NULL, NULL }
};

// The package's paths are stored absolute, so the directory they are written
// under is the whole difference between putting a file where a receiver's boot
// reads it and putting it in the one tree a native test may write. "/" needs no
// prefix; joining it to the path would name "//etc/...", which works but is not
// the path the image build and the service itself use.
std::string apkovl_service_file(const std::string& root_dir, const char* path)
{
    return (root_dir == "/"? "" : root_dir) + "/" + path;
}

// Whether the copy of the service under root_dir is the one this binary was built
// with. By content, not by existence, because an update also carries a changed
// service to a receiver that already has an older copy.
bool apkovl_service_out_of_date(const std::string& root_dir, const apkovl_service_t& service)
{
    FILE* fp = fopen(apkovl_service_file(root_dir, service.path).c_str(), "r");
    if (fp == NULL)
        return true;

    bool out_of_date = false;
    const size_t wanted_len = strlen(service.text);
    size_t seen = 0;
    int ch;

    while ((ch = fgetc(fp)) != EOF) {
        if (seen >= wanted_len || ch != (unsigned char) service.text[seen]) {
            out_of_date = true;
            break;
        }
        seen++;
    }

    fclose(fp);

    // shorter file, or a longer one whose prefix matched
    if (!out_of_date && seen != wanted_len)
        out_of_date = true;

    return out_of_date;
}

// The path an update writes a service to before it is in place. It is renamed
// over the real file rather than written into it, so a download that stopped
// halfway or a card that filled up cannot leave a receiver with a half-written
// startup script saved into the apkovl -- which is the file the next boot needs
// in order to have a receiver at all.
std::string apkovl_service_staged_file(const std::string& root_dir, const char* path)
{
    return apkovl_service_file(root_dir, path) + ".new";
}

// The symlink rc-update writes. The service being up to date is not enough: a
// card can carry the script and have lost the link (it is a separate entry in the
// apkovl), and then nothing runs it at boot.
std::string apkovl_service_runlevel_link(const std::string& root_dir, const apkovl_service_t& service)
{
    return (root_dir == "/"? "" : root_dir) + "/etc/runlevels/" + service.runlevel +
        "/" + service.name;
}

bool apkovl_services_need_change(const std::string& root_dir)
{
    for (int i = 0; kiwi_apkovl_services[i].text != NULL; i++) {
        const apkovl_service_t& service = kiwi_apkovl_services[i];

        if (apkovl_service_out_of_date(root_dir, service))
            return true;

        struct stat st;
        if (lstat(apkovl_service_runlevel_link(root_dir, service).c_str(), &st) != 0)
            return true;
    }

    return false;
}

// What it takes to make the next boot run the services: put each staged copy in
// place, give it the mode bits, add its runlevel link, and save /etc to the card,
// which is where the next boot reads both from. rc-update and lbu are programs of
// the receiver, so a native harness skips those steps and runs the file steps for
// real.
//
// 'lbu add' names each service in /etc/apk/protected_paths.d/lbu.list, and the
// reason it is needed comes from two measurements taken on a receiver:
//
//   A file no package owns is reported by 'apk audit --backup' -- the list
//   'lbu commit' saves /etc from -- only when a '+' line names it, because
//   /etc/init.d is not protected by default. With this service sitting in
//   /etc/init.d and no such line, 'apk audit --backup /etc/init.d' listed the
//   sdrd and gps-link scripts, which production's lbu.list names, and not this
//   one; the line went in and it appeared. /etc/runlevels, where rc-update writes
//   the link, is protected by default: every link there is reported on its own.
//
//   A file a package owns, whose contents match its stored checksum, is not
//   reported even when a '+' line names it. That is why none of these three is
//   package content: 'lbu commit -d' is run by the admin network and iptables
//   pages, and the moment a package owned one of these paths the next commit
//   would leave the card without the script the boot needs. The other reason, in
//   the table above and in CMakeLists.txt, is that openrc would not see a service
//   that only appears when the package is installed during the boot.
//
// The list is itself in the apkovl ('etc/apk/protected_paths.d/lbu.list' appears
// in audit's output), so naming a service here reaches every later boot.
std::vector<apk_step_t> apkovl_service_enable_steps(const std::string& root_dir)
{
    std::vector<apk_step_t> steps;

    for (int i = 0; kiwi_apkovl_services[i].text != NULL; i++) {
        const apkovl_service_t& service = kiwi_apkovl_services[i];

        steps.push_back({ "mv -f " + apkovl_service_staged_file(root_dir, service.path) +
            " " + apkovl_service_file(root_dir, service.path), false });
        steps.push_back({ "chmod 755 " + apkovl_service_file(root_dir, service.path), false });

        steps.push_back({ std::string("rc-update add ") + service.name + " " +
            service.runlevel, true });

        // before the commit that saves it, and named by path the way production's
        // list does it
        steps.push_back({ std::string("lbu add ") + service.path, true });
    }

    // last, and once: /etc is a RAM disk rebuilt from the archive on the card, so
    // the services above only reach the next boot if they are saved there
    steps.push_back({ "lbu commit -d", true });

    return steps;
}

// The card: the boot mounts it read-only and never throws it away, so the
// package has to be there rather than in the RAM disk a reboot discards.
std::vector<apk_step_t> package_publish_steps(const apk_install_t& install)
{
    // All three are file operations, so a native harness runs them for real:
    // what the card is left carrying for the next boot is the part of an apk
    // release a machine that is not a receiver can decide and check.
    return {
        { "mkdir -p " + install.package_dir, false },
        { "cp -f " + install.archive + " " + install.package_dir + "/", false },

        // Older versions of the package, once the new one is in place: the boot
        // service takes the last file its glob matches, so a card holding two
        // versions of the receiver would make which one boots depend on what an
        // earlier update happened to leave behind.
        { "find " + install.package_dir + " -maxdepth 1 -name '" + install.package_name +
            "-*.apk' ! -name '" + install.filename + "' -delete", false },

    };
}

bool is_sd_image_release_filename(const std::string& filename)
{
    static const char* prefix = "web-888-alpine-";
    const size_t prefix_len = strlen(prefix);
    const size_t date_len = 8;
    const size_t suffix_len = 4;
    if (filename.compare(0, prefix_len, prefix) != 0 ||
        filename.size() < prefix_len + date_len + suffix_len ||
        filename.compare(filename.size() - suffix_len, suffix_len, ".zip") != 0)
        return false;
    size_t date_start = filename.size() - suffix_len - date_len;
    for (size_t i = date_start; i < date_start + date_len; i++) {
        if (!isdigit((unsigned char) filename[i]))
            return false;
    }
    return true;
}

// A path from "unzip -Z1" must not escape the directory it is unpacked into:
// reject absolute paths, backslashes, empty components and any ".." component.
bool archive_entry_path_safe(const char* path)
{
    if (path == NULL || path[0] == '\0' || path[0] == '/' || strstr(path, "\\") != NULL)
        return false;

    const char* part = path;
    while (*part != '\0') {
        const char* slash = strchr(part, '/');
        size_t len = slash? (size_t) (slash - part) : strlen(part);
        if (len == 0 || (len == 2 && strncmp(part, "..", 2) == 0))
            return false;
        if (slash == NULL)
            break;
        part = slash + 1;
    }

    return true;
}

bool release_parse(const char* json, release_t* release, const std::string& loopback_base)
{
    jsmn_parser parser;
    jsmntok_t tok[128];
    jsmn_init(&parser);
    int ntok = jsmn_parse(&parser, json, strlen(json), tok, ARRAY_LEN(tok));
    if (ntok < 1 || tok[0].type != JSMN_OBJECT)
        return false;

    int release_object = json_object_value(json, tok, 0, "release");
    if (release_object < 0)
        release_object = 0;

    int downloads = json_object_value(json, tok, release_object, "downloads");
    if (!json_string_value(json, tok, json_object_value(json, tok, release_object, "date"), &release->date) ||
        downloads < 0 || tok[downloads].type != JSMN_ARRAY || tok[downloads].size < 1)
        return false;

    int download = downloads + 1;
    if (tok[download].type != JSMN_OBJECT ||
        !json_string_value(json, tok, json_object_value(json, tok, download, "filename"), &release->filename) ||
        !json_string_value(json, tok, json_object_value(json, tok, download, "sha256"), &release->sha256) ||
        !json_string_value(json, tok, json_object_value(json, tok, download, "link"), &release->link) ||
        !release_date_to_version(release->date, &release->maj, &release->min) ||
        !is_hex_sha256(release->sha256) ||
        !is_safe_release_filename(release->filename) ||
        !is_installable_release_filename(release->filename) ||
        !is_valid_release_url(release->link, loopback_base))
        return false;

    int mirror = json_object_value(json, tok, download, "mirror");
    if (mirror >= 0 && (!json_string_value(json, tok, mirror, &release->mirror) ||
                       !is_valid_release_url(release->mirror, loopback_base)))
        return false;

    int changes = json_object_value(json, tok, release_object, "changes");
    if (changes >= 0 && tok[changes].type == JSMN_ARRAY) {
        int pos = changes + 1;
        for (int i = 0; i < tok[changes].size; i++) {
            std::string change;
            if (!json_string_value(json, tok, pos, &change))
                return false;
            if (!release->changes.empty())
                release->changes += "\n";
            release->changes += change;
            pos = json_skip(tok, pos);
        }
    }

    return true;
}
