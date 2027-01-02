#include "web/transport.h"
#include "test_assert.h"

#include <stdio.h>
#include <string.h>

static void check_path(const char* input, const char* expected)
{
    char path[256];
    strcpy(path, input);
    web_remove_double_dots_and_double_slashes(path);
    REQUIRE(strcmp(path, expected) == 0);
}

int main()
{
    check_path("/a//b", "/a/b");
    check_path("/a/../b", "/a/b");
    check_path("/a/..", "/a/");
    check_path("/a/./b", "/a/b");
    check_path("/a\\..\\b", "/a\\b");
    check_path("/a/.../b", "/a/.../b");

    char encoded[64];
    REQUIRE(web_url_encode("a b/&", 5, encoded, sizeof(encoded)) == 11);
    REQUIRE(strcmp(encoded, "a%20b%2f%26") == 0);
    char decoded[64];
    REQUIRE(web_url_decode("a%20b%2f%26", 11, decoded, sizeof(decoded), 0) == 5);
    REQUIRE(strcmp(decoded, "a b/&") == 0);
    REQUIRE(web_url_decode("a%2", 3, decoded, sizeof(decoded), 0) == 3);
    REQUIRE(strcmp(decoded, "a%2") == 0);

    printf("transport util: OK\n");
    return 0;
}
