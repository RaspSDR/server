#include "port_check.h"

#include <stdio.h>
#include <string.h>

// https rather than http: the API host answers the plain address with a
// redirect, and a redirect body is not an answer
#define PORT_CHECK_API "https://www.rx-888.com/api/check_port_open?url="

char* port_check_url(const char* host, int port) {
    if (host == NULL || host[0] == '\0' || port <= 0)
        return NULL;

    char* url;
    if (asprintf(&url, "%s%s:%d", PORT_CHECK_API, host, port) < 0)
        return NULL;

    return url;
}

int port_check_state(const char* reply) {
    if (reply == NULL)
        return PORT_CHECK_UNKNOWN;

    const char* p = strstr(reply, "\"isOpen\"");
    if (p == NULL)
        return PORT_CHECK_UNKNOWN;

    p += sizeof("\"isOpen\"") - 1;
    while (*p == ' ' || *p == '\t' || *p == ':')
        p++;

    if (strncmp(p, "true", 4) == 0)
        return PORT_CHECK_OPEN;
    if (strncmp(p, "false", 5) == 0)
        return PORT_CHECK_CLOSED;

    // an error page, a redirect body or a truncated answer says nothing
    return PORT_CHECK_UNKNOWN;
}

int port_check_pack(int dom_state, int ip_state) {
    return ((dom_state & 0xf) << 4) | (ip_state & 0xf);
}
