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
    test_archive_entries();
    test_release_parse();

    printf("update_release: OK\n");
    return 0;
}
