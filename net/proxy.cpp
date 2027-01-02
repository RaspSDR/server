#include "proxy.h"

#include "config.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <string.h>

static void copy_string(char* destination, size_t destination_size, const char* source)
{
    if (destination_size == 0)
        return;
    if (source == NULL)
        source = "";
    size_t length = strlen(source);
    if (length >= destination_size)
        length = destination_size - 1;
    memcpy(destination, source, length);
    destination[length] = '\0';
}

bool web888_proxy_peer_trusted(const char* peer_ip)
{
    return peer_ip != NULL &&
           (strcmp(peer_ip, "127.0.0.1") == 0 || strcmp(peer_ip, "::1") == 0 ||
            strcmp(peer_ip, "0:0:0:0:0:0:0:1") == 0);
}

bool web888_proxy_marker_trusted(const char* peer_ip, const char* marker)
{
    return web888_proxy_peer_trusted(peer_ip) && marker != NULL && strcmp(marker, "nginx") == 0;
}

static bool parse_ip_address(const char* token, char* result, size_t result_size)
{
    size_t length = strlen(token);
    if (length == 0 || length >= NET_ADDRSTRLEN || length >= result_size)
        return false;

    struct in_addr ipv4;
    struct in6_addr ipv6;
    if (inet_pton(AF_INET, token, &ipv4) != 1) {
        if (inet_pton(AF_INET6, token, &ipv6) != 1)
            return false;
        if (IN6_IS_ADDR_V4MAPPED(&ipv6)) {
            struct in_addr mapped;
            memcpy(&mapped, &ipv6.s6_addr[12], sizeof(mapped));
            if (inet_ntop(AF_INET, &mapped, result, (socklen_t)result_size) == NULL)
                return false;
            return true;
        }
    }

    copy_string(result, result_size, token);
    return true;
}

// Validate every address in a forwarding header. X-Forwarded-For may contain
// a chain, but nginx supplies one address and a malformed chain is not safe
// to use for authorization.
static bool parse_ip_list(const char* value, bool allow_chain, char* result, size_t result_size)
{
    if (value == NULL)
        return false;

    const char* cursor = value;
    char first_ip[NET_ADDRSTRLEN];
    bool have_first = false;
    while (true) {
        while (*cursor != '\0' && isspace((unsigned char)*cursor))
            cursor++;
        const char* start = cursor;
        while (*cursor != '\0' && *cursor != ',' && !isspace((unsigned char)*cursor))
            cursor++;
        size_t length = (size_t)(cursor - start);
        if (length == 0 || length >= sizeof(first_ip))
            return false;

        char token[NET_ADDRSTRLEN];
        memcpy(token, start, length);
        token[length] = '\0';
        char parsed[NET_ADDRSTRLEN];
        if (!parse_ip_address(token, parsed, sizeof(parsed)))
            return false;
        if (!have_first) {
            copy_string(first_ip, sizeof(first_ip), parsed);
            have_first = true;
        }

        while (*cursor != '\0' && isspace((unsigned char)*cursor))
            cursor++;
        if (*cursor == '\0')
            break;
        if (*cursor != ',' || !allow_chain)
            return false;
        cursor++;
    }

    if (!have_first)
        return false;
    copy_string(result, result_size, first_ip);
    return true;
}

bool web888_forwarded_ip(const char* peer_ip, const char* x_real_ip,
                         const char* x_forwarded_for, char* remote_ip,
                         size_t remote_ip_size)
{
    if (remote_ip == NULL || remote_ip_size == 0)
        return false;

    copy_string(remote_ip, remote_ip_size, peer_ip);
    if (!web888_proxy_peer_trusted(peer_ip))
        return false;

    char real_ip[NET_ADDRSTRLEN];
    char forwarded_ip[NET_ADDRSTRLEN];
    bool have_real = x_real_ip != NULL;
    bool have_forwarded = x_forwarded_for != NULL;
    if ((have_real && !parse_ip_list(x_real_ip, false, real_ip, sizeof(real_ip))) ||
        (have_forwarded && !parse_ip_list(x_forwarded_for, true, forwarded_ip, sizeof(forwarded_ip))))
        return false;
    if (have_real && have_forwarded && strcmp(real_ip, forwarded_ip) != 0)
        return false;

    if (!have_real && !have_forwarded)
        return false;
    const char* candidate = have_real ? real_ip : forwarded_ip;
    copy_string(remote_ip, remote_ip_size, candidate);
    return true;
}
