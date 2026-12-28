/*
 The admin "Check port open" result is decided here, so this pins both halves:
 the request has to be the https form of the API (the plain host answers the
 http form with a redirect page, which used to be parsed as an answer), and the
 reply is judged by its content. The bodies below are the three the service
 really returns today: isOpen:true for a reachable port, an error page for a
 probe the service could not complete, and the nginx redirect text for a
 request built without a scheme.
*/

#include "port_check.h"
#include "test_assert.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main() {
    char* url = port_check_url("sdr.example.com", 8073);
    REQUIRE((url) != (NULL));
    REQUIRE((strcmp(url, "https://www.rx-888.com/api/check_port_open?url=sdr.example.com:8073")) == (0));
    free(url);

    // the proxy case, and an address rather than a name
    url = port_check_url("203.0.113.9", 8073);
    REQUIRE((strstr(url, "?url=203.0.113.9:8073")) != (NULL));
    free(url);

    // nothing to ask about: the admin page has to be told that, not shown a
    // failed check
    REQUIRE((port_check_url("", 8073)) == (NULL));
    REQUIRE((port_check_url(NULL, 8073)) == (NULL));
    REQUIRE((port_check_url("sdr.example.com", 0)) == (NULL));
    REQUIRE((port_check_url("sdr.example.com", -1)) == (NULL));

    // a request built without a scheme gets the redirect page, which is not an
    // answer and must never be reported as one
    REQUIRE((port_check_state("<html>\n<head><title>301 Moved Permanently</title></head>\n</html>\n")) == (PORT_CHECK_UNKNOWN));
    REQUIRE((port_check_state("")) == (PORT_CHECK_UNKNOWN));
    REQUIRE((port_check_state(NULL)) == (PORT_CHECK_UNKNOWN));

    // what the service says when it can and cannot reach the receiver
    REQUIRE((port_check_state("{\"isOpen\":true}")) == (PORT_CHECK_OPEN));
    REQUIRE((port_check_state("{\"isOpen\": false}")) == (PORT_CHECK_CLOSED));
    REQUIRE((port_check_state("{\"isOpen\":false}")) == (PORT_CHECK_CLOSED));
    REQUIRE((port_check_state("{ \"isOpen\" : true, \"latency_ms\": 12 }")) == (PORT_CHECK_OPEN));

    // the service reports a failed probe as an error page: say nothing rather
    // than call that a closed port
    REQUIRE((port_check_state("Internal Server Error")) == (PORT_CHECK_UNKNOWN));
    REQUIRE((port_check_state("{\"error\":\"unreachable\"}")) == (PORT_CHECK_UNKNOWN));
    REQUIRE((port_check_state("{\"isOpen\":maybe}")) == (PORT_CHECK_UNKNOWN));

    // what the browser is given: the answers must not land in each other's
    // nibble, because the panel puts them next to different addresses
    REQUIRE((port_check_pack(PORT_CHECK_OPEN, PORT_CHECK_OPEN)) == (0x00));
    REQUIRE((port_check_pack(PORT_CHECK_OPEN, PORT_CHECK_CLOSED)) == (0x01));
    REQUIRE((port_check_pack(PORT_CHECK_CLOSED, PORT_CHECK_OPEN)) == (0x10));
    REQUIRE((port_check_pack(PORT_CHECK_CLOSED, PORT_CHECK_CLOSED)) == (0x11));
    REQUIRE((port_check_pack(PORT_CHECK_UNKNOWN, PORT_CHECK_OPEN)) == (0x20));
    REQUIRE((port_check_pack(PORT_CHECK_OPEN, PORT_CHECK_UNKNOWN)) == (0x02));

    printf("port_check: OK\n");
    return 0;
}
