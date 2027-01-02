#include "proxy.h"
#include "test_assert.h"

#include <stdio.h>
#include <string.h>

static void check(const char* peer, const char* real, const char* forwarded,
                  const char* expected, bool forwarded_result)
{
    char remote[64];
    bool result = web888_forwarded_ip(peer, real, forwarded, remote, sizeof(remote));
    REQUIRE(strcmp(remote, expected) == 0);
    REQUIRE(result == forwarded_result);
}

int main()
{
    REQUIRE(web888_proxy_peer_trusted("127.0.0.1"));
    REQUIRE(web888_proxy_peer_trusted("::1"));
    REQUIRE(web888_proxy_peer_trusted("0:0:0:0:0:0:0:1"));
    REQUIRE(!web888_proxy_peer_trusted(":0:0:0:0:0:0:0:1"));
    REQUIRE(!web888_proxy_peer_trusted("192.168.1.20"));
    REQUIRE(!web888_proxy_peer_trusted("127.0.0.2"));
    REQUIRE(web888_proxy_marker_trusted("127.0.0.1", "nginx"));
    REQUIRE(!web888_proxy_marker_trusted("127.0.0.1", NULL));
    REQUIRE(!web888_proxy_marker_trusted("127.0.0.1", "frp"));
    REQUIRE(!web888_proxy_marker_trusted("192.168.1.20", "nginx"));

    check("127.0.0.1", "203.0.113.9", NULL, "203.0.113.9", true);
    check("127.0.0.1", NULL, "203.0.113.9, 10.0.0.1", "203.0.113.9", true);
    check("::1", NULL, "2001:db8::1, 192.168.1.2", "2001:db8::1", true);
    check("192.168.1.20", "203.0.113.9", "198.51.100.4", "192.168.1.20", false);
    check("127.0.0.1", "not an ip", NULL, "127.0.0.1", false);
    check("127.0.0.1", "203.0.113.9, 198.51.100.4", NULL, "127.0.0.1", false);
    check("127.0.0.1", "bad", "198.51.100.4, 10.0.0.1", "127.0.0.1", false);
    check("127.0.0.1", "203.0.113.9", "198.51.100.4", "127.0.0.1", false);
    check("127.0.0.1", NULL, "198.51.100.4, not an ip", "127.0.0.1", false);
    check("127.0.0.1", NULL, "198.51.100.4,", "127.0.0.1", false);
    check("127.0.0.1", "::ffff:203.0.113.9", NULL, "203.0.113.9", true);
    check("127.0.0.1", "127.0.0.1", "127.0.0.1", "127.0.0.1", true);
    check("127.0.0.1", "0:0:0:0:0:0:0:1", NULL, "0:0:0:0:0:0:0:1", true);
    check("127.0.0.1", NULL, NULL, "127.0.0.1", false);

    printf("proxy: OK\n");
    return 0;
}
