#include "update_release.h"

#include "types.h"
#include "jsmn_ext.h"

#include <string.h>
#include <ctype.h>
#include <stdio.h>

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

bool is_safe_release_filename(const std::string& filename)
{
    if (filename.size() < 5 || filename.substr(filename.size() - 4) != ".zip")
        return false;
    for (size_t i = 0; i < filename.size(); i++) {
        unsigned char ch = filename[i];
        if (!isalnum(ch) && ch != '.' && ch != '_' && ch != '-')
            return false;
    }
    return true;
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
