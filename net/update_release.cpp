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

// Append a string token with its JSON escapes turned back into characters.
//
// jsmn hands back the bytes of the token, backslashes and all, and those bytes are
// what every reader here compares against -- a release date, a file name, an https
// prefix. Release notes from the API are JSON-encoded, so a note containing a quote
// arrives as \" and would otherwise be copied into the admin panel with the
// backslash in it, and then escaped a second time by the release list written from
// it.
static void json_unescape(const char* from, int len, std::string* out)
{
    for (int i = 0; i < len; i++) {
        char ch = from[i];
        if (ch != '\\' || i + 1 >= len) {
            *out += ch;
            continue;
        }

        char next = from[++i];
        switch (next) {
            case '"': *out += '"'; break;
            case '\\': *out += '\\'; break;
            case '/': *out += '/'; break;
            case 'b': *out += '\b'; break;
            case 'f': *out += '\f'; break;
            case 'n': *out += '\n'; break;
            case 'r': *out += '\r'; break;
            case 't': *out += '\t'; break;
            case 'u': {
                // \uXXXX, written back out as UTF-8. A malformed escape is kept as
                // the text that arrived rather than dropped: release notes are not
                // the thing an update decides on, and losing them is worse than
                // showing one odd character.
                if (i + 4 >= len) {
                    *out += "\\u";
                    break;
                }
                unsigned int cp = 0;
                bool ok = true;
                for (int d = 1; d <= 4; d++) {
                    char digit = from[i + d];
                    if (digit >= '0' && digit <= '9') cp = cp * 16 + (digit - '0');
                    else if (digit >= 'a' && digit <= 'f') cp = cp * 16 + (digit - 'a' + 10);
                    else if (digit >= 'A' && digit <= 'F') cp = cp * 16 + (digit - 'A' + 10);
                    else { ok = false; break; }
                }
                if (!ok) {
                    *out += "\\u";
                    break;
                }
                i += 4;
                if (cp < 0x80)
                    *out += (char) cp;
                else if (cp < 0x800) {
                    *out += (char) (0xc0 | (cp >> 6));
                    *out += (char) (0x80 | (cp & 0x3f));
                }
                else {
                    *out += (char) (0xe0 | (cp >> 12));
                    *out += (char) (0x80 | ((cp >> 6) & 0x3f));
                    *out += (char) (0x80 | (cp & 0x3f));
                }
                break;
            }
            default:
                // not an escape JSON defines; keep both characters
                *out += '\\';
                *out += next;
                break;
        }
    }
}

static bool json_string_value(const char* json, const jsmntok_t* tok, int index, std::string* value)
{
    // Only a JSON string counts: a release whose tag is a number, or whose date is
    // an unquoted digit run, is not a release this update can offer
    if (index < 0 || tok[index].type != JSMN_STRING)
        return false;

    json_unescape(&json[tok[index].start], tok[index].end - tok[index].start, value);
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
    // The update has one installer. A card image is a release asset for
    // reflashing, never a file this path downloads or unpacks.
    if (!filename_ends_with(filename, ".apk"))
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
    // The boot service installs web888-server specifically. Another valid apk
    // name would be published to the card but would never replace the receiver.
    return is_safe_release_filename(filename) && is_apk_package_filename(filename) &&
        apk_package_name(filename) == "web888-server";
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
    return is_apk_release_filename(filename);
}

// The text CMakeLists.txt embeds from packaging/apkovl/etc/init.d/ , one symbol
// per file, named after the file. tests/test_package_paths.js checks this list
// against the file list there, so a service added on one side without the other
// fails a test instead of booting a receiver with no script to run it.
extern const char kiwi_apkovl_web888_install[];
extern const char kiwi_apkovl_sdrd[];
extern const char kiwi_apkovl_gps_link[];
extern const char kiwi_apkovl_web888_nginx[];

const apkovl_service_t kiwi_apkovl_services[] = {
    { "etc/init.d/web888-install", "web888-install", "boot",    kiwi_apkovl_web888_install },

    // default, not boot: these are the services that run the receiver, and they
    // have to come up after the network, gpsd and the clock. Their scripts are in
    // the apkovl rather than in the package for the reason recorded in
    // CMakeLists.txt -- openrc has to read them before the package is installed.
    { "etc/init.d/sdrd",           "sdrd",           "default", kiwi_apkovl_sdrd },
    { "etc/init.d/gps-link",       "gps-link",       "default", kiwi_apkovl_gps_link },
    { "etc/init.d/web888-nginx",   "web888-nginx",   "default", kiwi_apkovl_web888_nginx },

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
//   reported even when a '+' line names it. That is why none of these services is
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
    std::vector<apk_step_t> steps = {
        { "mkdir -p " + install.package_dir, false }
    };

    // An update can select an already verified package in the card's package
    // directory. Copying that file onto itself is an error, not an installation.
    if (install.archive != install.package_dir + "/" + install.filename)
        steps.push_back({ "cp -f " + install.archive + " " + install.package_dir + "/", false });

    // Older versions of the package, once the new one is in place: the boot
    // service takes the last file its glob matches, so a card holding two
    // versions of the receiver would make which one boots depend on what an
    // earlier update happened to leave behind.
    steps.push_back({ "find " + install.package_dir + " -maxdepth 1 -name '" + install.package_name +
        "-*.apk' ! -name '" + install.filename + "' -delete", false });
    return steps;
}

// ---------------------------------------------------------------------------
// The GitHub releases API
//
// A release is published on GitHub, so GitHub is what an update asks what the
// newest one is. Before this, the receiver asked a hand-maintained proxy for a
// manifest whose "link" pointed back at GitHub anyway: two descriptions of one
// release, with nothing but a person keeping them in step. Reading the release
// page's own API means the asset an operator uploaded is the asset a receiver
// downloads, and the digest GitHub computed for it is the digest checked.
//
// Everything below is pure for the same reason the rest of this file is: the
// shape a release answer has to have, and which of a release's files the
// receiver should take, are decided here so they can be checked against real
// API bodies in tests/test_update_release.cpp without a network or a receiver.
// ---------------------------------------------------------------------------

// How much JSON structure a release answer is allowed to have. jsmn reports
// JSMN_ERROR_NOMEM when it runs out and the parse fails, so this is a limit that
// has to stay above what the API sends rather than something to tune: measured on
// this repository's 24 releases, one page of 20 costs about 3,000 tokens, and a
// single release object under 200.
static const int RELEASE_JSON_TOKENS = 8192;

enum bool_value_e { BOOL_ABSENT, BOOL_FALSE, BOOL_TRUE, BOOL_INVALID };

static bool_value_e json_bool(const char* json, const jsmntok_t* tok, int object, const char* key)
{
    int index = json_object_value(json, tok, object, key);
    if (index < 0)
        return BOOL_ABSENT;
    if (tok[index].type != JSMN_PRIMITIVE)
        return BOOL_INVALID;

    int len = tok[index].end - tok[index].start;
    if (len == 4 && strncmp(&json[tok[index].start], "true", 4) == 0)
        return BOOL_TRUE;
    if (len == 5 && strncmp(&json[tok[index].start], "false", 5) == 0)
        return BOOL_FALSE;
    return BOOL_INVALID;
}

// "sha256:a25fed91..." -> the hex part. GitHub names the algorithm in this field,
// so a future change of algorithm has to be refused rather than read as a sha256.
static bool asset_digest_sha256(const std::string& digest, std::string* sha256)
{
    if (digest.compare(0, 7, "sha256:") != 0)
        return false;

    *sha256 = digest.substr(7);
    return is_hex_sha256(*sha256);
}

std::string apk_filename_version(const std::string& filename)
{
    if (!is_apk_package_filename(filename))
        return "";

    const std::string stem = filename.substr(0, filename.size() - 4);
    const size_t revision = stem.rfind("-r");
    const size_t version = stem.rfind('-', revision - 1);
    return stem.substr(version + 1, revision - version - 1);
}

// The tag is what the download URL and the package version are built from, so it
// answers before the timestamp: a release that is edited keeps its tag and gets a
// new published_at, and the version a receiver compares must not move under it.
static bool date_from_tag(const std::string& tag, std::string* date)
{
    const size_t prefix_len = strlen(RELEASE_TAG_PREFIX);
    if (tag.size() != prefix_len + 8 || tag.compare(0, prefix_len, RELEASE_TAG_PREFIX) != 0)
        return false;

    for (size_t i = 0; i < 8; i++) {
        if (!isdigit((unsigned char) tag[prefix_len + i]))
            return false;
    }

    *date = tag.substr(prefix_len, 4) + "-" + tag.substr(prefix_len + 4, 2) + "-" + tag.substr(prefix_len + 6, 2);
    int maj, min;
    return release_date_to_version(*date, &maj, &min);
}

// published_at is "2027-01-01T00:26:41Z". Only there when the tag does not name a
// date, which is the fallback for a release published under a tag that breaks the
// convention -- the alternative is an update that reports nothing at all.
static bool date_from_published(const std::string& published_at, std::string* date)
{
    if (published_at.size() < 10)
        return false;

    *date = published_at.substr(0, 10);
    int maj, min;
    return release_date_to_version(*date, &maj, &min);
}

static void note_unusable(github_release_t* release, const char* why)
{
    if (release->unusable.empty())
        release->unusable = why;
}

// One release object out of the token stream. True when the object looked like a
// release at all; whether it can be offered is in release->unusable.
static bool parse_release(const char* json, const jsmntok_t* tok, int index, github_release_t* release)
{
    if (tok[index].type != JSMN_OBJECT)
        return false;

    std::string tag, published_at;
    json_string_value(json, tok, json_object_value(json, tok, index, "tag_name"), &tag);
    json_string_value(json, tok, json_object_value(json, tok, index, "published_at"), &published_at);
    json_string_value(json, tok, json_object_value(json, tok, index, "body"), &release->body);
    release->tag = tag;

    bool_value_e draft = json_bool(json, tok, index, "draft");
    if (draft == BOOL_TRUE)
        note_unusable(release, "draft");
    else if (draft == BOOL_INVALID)
        // Offered only if a draft can be ruled out, which it cannot when the
        // marker is there but is not true/false
        note_unusable(release, "draft marker is not true/false");

    bool_value_e prerelease = json_bool(json, tok, index, "prerelease");
    if (prerelease == BOOL_INVALID)
        note_unusable(release, "prerelease marker is not true/false");
    release->prerelease = (prerelease == BOOL_TRUE);

    if (!date_from_tag(tag, &release->date) && !date_from_published(published_at, &release->date)) {
        release->date.clear();
        note_unusable(release, "no release date in the tag or the timestamp");
    }

    int assets = json_object_value(json, tok, index, "assets");
    if (assets >= 0 && tok[assets].type == JSMN_ARRAY) {
        int pos = assets + 1;
        for (int i = 0; i < tok[assets].size; i++) {
            release_asset_t asset;
            json_string_value(json, tok, json_object_value(json, tok, pos, "name"), &asset.name);
            json_string_value(json, tok, json_object_value(json, tok, pos, "browser_download_url"), &asset.url);

            std::string digest;
            json_string_value(json, tok, json_object_value(json, tok, pos, "digest"), &digest);
            if (!asset_digest_sha256(digest, &asset.sha256))
                asset.sha256.clear();

            release->assets.push_back(asset);
            pos = json_skip(tok, pos);
        }
    }

    return true;
}

bool github_releases_parse(const char* json, std::vector<github_release_t>* releases)
{
    if (json == NULL)
        return false;

    std::vector<jsmntok_t> tok(RELEASE_JSON_TOKENS);
    jsmn_parser parser;
    jsmn_init(&parser);
    int ntok = jsmn_parse(&parser, json, strlen(json), tok.data(), (int) tok.size());
    if (ntok < 1)
        return false;

    const jsmntok_t* t = tok.data();

    // One release: /releases/latest and /releases/tags/<tag>
    if (t[0].type == JSMN_OBJECT) {
        github_release_t release;
        if (!parse_release(json, t, 0, &release))
            return false;
        releases->push_back(release);
        return true;
    }

    // A page of them: /releases. An empty page is an answer, not a failure.
    if (t[0].type != JSMN_ARRAY)
        return false;

    int pos = 1;
    for (int i = 0; i < t[0].size; i++) {
        if (pos >= ntok)
            return false;
        github_release_t release;
        if (parse_release(json, t, pos, &release))
            releases->push_back(release);
        pos = json_skip(t, pos);
    }

    return true;
}

// Which of a release's files to download, and why.
//
// A release can carry both kinds of asset: the web888-server package, which an
// installed receiver replaces itself with, and the whole-card image, which is what
// an operator reflashing a card needs. The OTA path chooses only the package. The
// image remains published for a card rewrite, but is never a fallback download.
//
// The package version in the file name has to be the release's own, because that
// version is what the boot's glob and an update's pruning of the version it
// replaces are keyed on. A release that carries a package from another day is
// passed over with the reason, rather than installing something the receiver will
// report as a different version than it downloaded.
static bool choose_release_asset(const github_release_t& release, const std::string& version,
    const std::string& loopback_base, release_asset_t* asset, std::string* why)
{
    std::string apk, unmatched;

    for (size_t i = 0; i < release.assets.size(); i++) {
        const release_asset_t& candidate = release.assets[i];

        // A name is chosen over the API's content_type because the suffix is
        // already what decides the installer, and a release page lets an
        // operator label any file as any type.
        if (is_apk_release_filename(candidate.name)) {
            if (apk_filename_version(candidate.name) == version) {
                if (apk.empty() || candidate.name > apk)
                    apk = candidate.name;
            } else if (unmatched.empty() || candidate.name > unmatched)
                unmatched = candidate.name;
        }
    }

    const std::string chosen = apk;
    if (chosen.empty()) {
        if (why != NULL && why->empty())
            *why = !unmatched.empty()?
                "package asset " + unmatched + " is not version " + version : "no matching web888-server apk asset";
        return false;
    }

    for (size_t i = 0; i < release.assets.size(); i++) {
        if (release.assets[i].name != chosen)
            continue;

        if (release.assets[i].sha256.empty()) {
            if (why != NULL)
                *why = "asset " + chosen + " has no sha256 digest";
            return false;
        }
        if (!is_valid_release_url(release.assets[i].url, loopback_base)) {
            if (why != NULL)
                *why = "asset " + chosen + " is not offered over https";
            return false;
        }

        *asset = release.assets[i];
        return true;
    }

    return false;
}

// Trim both ends. A CRLF release body would otherwise carry a \r into the change
// line the admin panel shows.
static std::string trim(const std::string& value)
{
    size_t first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return "";
    size_t last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

std::vector<std::string> release_changes(const std::string& body)
{
    std::vector<std::string> changes;
    bool in_code = false;
    std::string paragraph;

    size_t pos = 0;
    while (pos <= body.size()) {
        size_t next = body.find('\n', pos);
        std::string text = trim(body.substr(pos, next == std::string::npos? std::string::npos : next - pos));
        pos = (next == std::string::npos)? body.size() + 1 : next + 1;

        // a blank line ends a paragraph
        if (text.empty()) {
            if (!paragraph.empty()) {
                changes.push_back(paragraph);
                paragraph.clear();
            }
            continue;
        }

        // a markdown fence holds anything, including lines that begin with '-'
        if (text.compare(0, 3, "```") == 0) {
            in_code = !in_code;
            continue;
        }
        if (in_code)
            continue;

        // "- item" and "* item" are a change; "-item" is prose that starts with a dash
        if ((text[0] == '-' || text[0] == '*') && text.size() > 1 && text[1] == ' ') {
            std::string item = trim(text.substr(2));
            if (!item.empty())
                changes.push_back(item);
            continue;
        }

        // headings say which section a change is in, not what it is
        if (text[0] == '#')
            continue;

        // A release written as sentences rather than bullets still has to say
        // something in the panel, so a paragraph becomes one entry.
        paragraph = paragraph.empty()? text : paragraph + " " + text;
    }

    if (!paragraph.empty())
        changes.push_back(paragraph);

    return changes;
}

static std::string json_escape(const std::string& value)
{
    std::string out;
    for (size_t i = 0; i < value.size(); i++) {
        unsigned char ch = value[i];
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (ch < 0x20) {
                    char hex[8];
                    snprintf(hex, sizeof(hex), "\\u%04x", ch);
                    out += hex;
                } else
                    out += (char) ch;
        }
    }
    return out;
}

std::string release_list_json(const std::vector<github_release_t>& releases, bool allow_prerelease,
    const std::string& loopback_base, int running_maj, int running_min)
{
    std::string out = "{\"releases\":{";
    bool first = true;

    for (size_t i = 0; i < releases.size(); i++) {
        const github_release_t& release = releases[i];
        int maj, min;
        if (!release.unusable.empty() || (release.prerelease && !allow_prerelease) ||
            !release_date_to_version(release.date, &maj, &min))
            continue;
        if (maj == running_maj && min == running_min)
            continue;

        char id[16];
        snprintf(id, sizeof(id), "%04d%04d", maj, min);

        char version[32];
        snprintf(version, sizeof(version), "%d.%d", maj, min);
        release_asset_t asset;
        std::string why;
        if (!choose_release_asset(release, version, loopback_base, &asset, &why))
            continue;

        out += (first? "" : ",");
        out += std::string("\"") + id + "\":{\"date\":\"" + json_escape(release.date) +
            "\",\"prerelease\":" + std::string(release.prerelease? "true" : "false") + ",\"changes\":[";
        first = false;

        std::vector<std::string> changes = release_changes(release.body);
        for (size_t c = 0; c < changes.size(); c++)
            out += std::string(c == 0? "" : ",") + "\"" + json_escape(changes[c]) + "\"";
        out += "],\"downloads\":[";

        // The picker and the normal check use the same apk choice. An image-only
        // release is not shown as something this receiver can install.
        out += "{\"filename\":\"" + json_escape(asset.name) +
            "\",\"sha256\":\"" + json_escape(asset.sha256) +
            "\",\"link\":\"" + json_escape(asset.url) + "\"}";

        // close the downloads array and this release; the caller of the whole
        // list closes the releases object, so one release is one "}" here
        out += "]}";
    }

    return out + "}}";
}

bool release_select(const std::vector<github_release_t>& releases, bool allow_prerelease,
    const std::string& loopback_base, release_t* release, std::string* reason)
{
    bool found = false;
    std::string passed_over;

    for (size_t i = 0; i < releases.size(); i++) {
        const github_release_t& candidate = releases[i];
        const std::string name = candidate.tag.empty()? std::string("(untagged)") : candidate.tag;

        if (!candidate.unusable.empty()) {
            passed_over += name + ": " + candidate.unusable + "\n";
            continue;
        }
        if (candidate.prerelease && !allow_prerelease) {
            passed_over += name + ": marked Pre-release, and the update channel is Release\n";
            continue;
        }

        int maj, min;
        if (!release_date_to_version(candidate.date, &maj, &min)) {
            passed_over += name + ": release date " + candidate.date + " is not usable\n";
            continue;
        }
        if (found && (maj < release->maj || (maj == release->maj && min <= release->min)))
            continue;

        char version[32];
        snprintf(version, sizeof(version), "%d.%d", maj, min);

        release_asset_t asset;
        std::string why;
        if (!choose_release_asset(candidate, version, loopback_base, &asset, &why)) {
            passed_over += name + ": " + why + "\n";
            continue;
        }

        release->date = candidate.date;
        release->filename = asset.name;
        release->sha256 = asset.sha256;
        release->link = asset.url;
        release->maj = maj;
        release->min = min;

        std::vector<std::string> changes = release_changes(candidate.body);
        release->changes.clear();
        for (size_t c = 0; c < changes.size(); c++) {
            if (!release->changes.empty())
                release->changes += "\n";
            release->changes += changes[c];
        }

        found = true;
    }

    if (reason != NULL)
        *reason = passed_over;
    return found;
}
