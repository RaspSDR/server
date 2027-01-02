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

// Copyright (c) 2014-2016 John Seamons, ZL4VO/KF6VO

#include "kiwi.h"
#include "types.h"
#include "config.h"
#include "mem.h"
#include "misc.h"
#include "timer.h"
#include "web.h"
#include "net.h"
#include "coroutines.h"
#include "web/transport.h"
#include "nbuf.h"
#include "cfg.h"
#include "str.h"
#include "rx.h"
#include "rx_sound.h"
#include "clk.h"
#include "ext_int.h"
#include "printf.h"
#include "debug.h"

#include <string.h>
#include <time.h>
#include <unistd.h>
#include <stdlib.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netdb.h>
#include <poll.h>
#include <stdint.h>
#include <sys/socket.h>
#include <strings.h>

static int listen_fd = -1;
static web_handler_t transport_handler;
static web_connection* transport_connections;

static bool buffer_reserve(char** buffer, size_t* capacity, size_t needed)
{
    if (needed <= *capacity) return true;
    size_t next = *capacity ? *capacity : 256;
    while (next < needed) {
        if (next > SIZE_MAX / 2) return false;
        next *= 2;
    }
    char* resized = (char*)realloc(*buffer, next);
    if (resized == NULL) return false;
    *buffer = resized;
    *capacity = next;
    return true;
}

static bool buffer_append(char** buffer, size_t* length, size_t* capacity,
                          const void* data, size_t data_len)
{
    if (data_len > SIZE_MAX - *length) return false;
    if (!buffer_reserve(buffer, capacity, *length + data_len)) return false;
    if (data_len != 0) memcpy(*buffer + *length, data, data_len);
    *length += data_len;
    return true;
}

static bool connection_queue(web_connection* connection, const void* data, size_t data_len)
{
    return buffer_append(&connection->write_buffer, &connection->write_length,
                         &connection->write_capacity, data, data_len);
}

void web_send_status(web_connection* connection, int status_code)
{
    connection->status_code = status_code;
}

void web_send_header(web_connection* connection, const char* name, const char* value)
{
    if (name == NULL || value == NULL) return;
    size_t name_len = strlen(name), value_len = strlen(value);
    if (!buffer_append(&connection->response_header, &connection->response_header_length,
                       &connection->response_header_capacity, name, name_len) ||
        !buffer_append(&connection->response_header, &connection->response_header_length,
                       &connection->response_header_capacity, ": ", 2) ||
        !buffer_append(&connection->response_header, &connection->response_header_length,
                       &connection->response_header_capacity, value, value_len) ||
        !buffer_append(&connection->response_header, &connection->response_header_length,
                       &connection->response_header_capacity, "\r\n", 2)) {
        connection->close_after_write = true;
    }
}

void web_send_standard_headers(web_connection* connection, const char* path,
                               struct stat* st, const char* message, char* range,
                               const char* extra_headers)
{
    (void)st;
    (void)range;
    (void)extra_headers;
    if (connection->status_code == 0) connection->status_code = 200;
    web_send_header(connection, "Content-Type", web_get_mime_type(path, "text/plain"));
    (void)message;
}

size_t web_send_data(web_connection* connection, const void* data, int data_len)
{
    if (connection == NULL || data_len < 0 || (data_len != 0 && data == NULL)) return 0;
    char* body = (char*)malloc((size_t)data_len + 1);
    if (body == NULL) return 0;
    if (data_len != 0) memcpy(body, data, (size_t)data_len);
    body[data_len] = '\0';
    free(connection->response_body);
    connection->response_body = body;
    connection->response_body_length = (size_t)data_len;
    connection->response_ready = true;
    return (size_t)data_len;
}

size_t web_websocket_write(web_connection* connection, int opcode,
                           const char* data, size_t data_len)
{
    if (connection == NULL || connection->fd < 0 || (data_len != 0 && data == NULL) ||
        data_len > SIZE_MAX - 10) return 0;
    unsigned char header[10];
    size_t header_len = 2;
    header[0] = (unsigned char)(0x80 | (opcode & 0x0f));
    if (data_len < 126) {
        header[1] = (unsigned char)data_len;
    }
    else if (data_len <= 65535) {
        header[1] = 126;
        header[2] = (unsigned char)(data_len >> 8);
        header[3] = (unsigned char)data_len;
        header_len = 4;
    }
    else {
        header[1] = 127;
        for (int i = 0; i < 8; i++)
            header[2 + i] = (unsigned char)((uint64_t)data_len >> (56 - i * 8));
        header_len = 10;
    }
    if (!connection_queue(connection, header, header_len) ||
        !connection_queue(connection, data, data_len)) {
        connection->close_after_write = true;
        return 0;
    }
    if (opcode == WEBSOCKET_OPCODE_CONNECTION_CLOSE)
        connection->close_after_write = true;
    return data_len;
}

size_t web_websocket_pending(const web_connection* connection)
{
    if (connection == NULL) return 0;
    return connection->write_length - connection->write_offset;
}

const char* web_get_header(const web_connection* connection, const char* name)
{
    if (connection == NULL || name == NULL) return NULL;
    for (int i = 0; i < connection->num_headers; i++) {
        if (strcasecmp(connection->http_headers[i].name, name) == 0)
            return connection->http_headers[i].value;
    }
    return NULL;
}

static const char* status_reason(int status)
{
    switch (status) {
    case 200: return "OK";
    case 204: return "No Content";
    case 307: return "Temporary Redirect";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 411: return "Length Required";
    case 413: return "Payload Too Large";
    default: return "Error";
    }
}

static void finish_http_response(web_connection* connection)
{
    if (connection->is_websocket || connection->close_after_write) return;
    if (connection->status_code == 0) connection->status_code = connection->response_ready ? 200 : 404;
    int status = connection->status_code;
    char status_line[128];
    int status_line_len = snprintf(status_line, sizeof(status_line), "HTTP/1.1 %d %s\r\n",
                                   status, status_reason(status));
    if (status_line_len < 0) return;
    connection_queue(connection, status_line, (size_t)status_line_len);
    connection_queue(connection, connection->response_header, connection->response_header_length);
    if (status != 204 && status != 304) {
        char length[64];
        int length_len = snprintf(length, sizeof(length), "Content-Length: %zu\r\n",
                                  connection->response_body_length);
        if (length_len > 0) connection_queue(connection, length, (size_t)length_len);
    }
    static const char connection_close[] = "Connection: close\r\n\r\n";
    connection_queue(connection, connection_close, sizeof(connection_close) - 1);
    if (status != 204 && status != 304 && connection->response_body_length != 0)
        connection_queue(connection, connection->response_body, connection->response_body_length);
    connection->close_after_write = true;
}

struct web_connection* web_udp_connect(const char* url)
{
    if (url == NULL || strncmp(url, "udp://", 6) != 0) return NULL;
    const char* address = url + 6;
    const char* colon = strrchr(address, ':');
    if (colon == NULL || colon == address) return NULL;
    char host[256];
    size_t host_len = (size_t)(colon - address);
    if (host_len >= sizeof(host)) return NULL;
    memcpy(host, address, host_len);
    host[host_len] = '\0';
    int port = atoi(colon + 1);
    if (port <= 0 || port > 65535) return NULL;

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    char service[16];
    snprintf(service, sizeof(service), "%d", port);
    struct addrinfo* addresses = NULL;
    if (getaddrinfo(host, service, &hints, &addresses) != 0) return NULL;
    int fd = socket(addresses->ai_family, addresses->ai_socktype, addresses->ai_protocol);
    if (fd >= 0 && connect(fd, addresses->ai_addr, addresses->ai_addrlen) != 0) {
        close(fd);
        fd = -1;
    }
    freeaddrinfo(addresses);
    if (fd < 0) return NULL;
    web_connection* connection = (web_connection*)calloc(1, sizeof(web_connection));
    if (connection == NULL) {
        close(fd);
        return NULL;
    }
    connection->fd = fd;
    return connection;
}

size_t web_udp_write(web_connection* connection, const void* data, size_t len)
{
    if (connection == NULL || connection->fd < 0) return 0;
    ssize_t written = send(connection->fd, data, len, 0);
    return written < 0 ? 0 : (size_t)written;
}

void web_udp_close(web_connection* connection)
{
    if (connection == NULL) return;
    if (connection->fd >= 0) close(connection->fd);
    free(connection);
}

static uint32_t rotate_left(uint32_t value, unsigned int bits)
{
    return (value << bits) | (value >> (32 - bits));
}

static void sha1_block(uint32_t state[5], const unsigned char block[64])
{
    uint32_t words[80];
    for (int i = 0; i < 16; i++) {
        words[i] = ((uint32_t)block[i * 4] << 24) |
                   ((uint32_t)block[i * 4 + 1] << 16) |
                   ((uint32_t)block[i * 4 + 2] << 8) |
                   (uint32_t)block[i * 4 + 3];
    }
    for (int i = 16; i < 80; i++)
        words[i] = rotate_left(words[i - 3] ^ words[i - 8] ^ words[i - 14] ^ words[i - 16], 1);

    uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) {
            f = (b & c) | ((~b) & d);
            k = 0x5a827999;
        }
        else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ed9eba1;
        }
        else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8f1bbcdc;
        }
        else {
            f = b ^ c ^ d;
            k = 0xca62c1d6;
        }
        uint32_t temporary = rotate_left(a, 5) + f + e + k + words[i];
        e = d;
        d = c;
        c = rotate_left(b, 30);
        b = a;
        a = temporary;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
}

static void sha1_digest(const unsigned char* data, size_t len, unsigned char digest[20])
{
    uint32_t state[5] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0 };
    size_t offset = 0;
    while (len - offset >= 64) {
        sha1_block(state, data + offset);
        offset += 64;
    }
    unsigned char final_blocks[128];
    memset(final_blocks, 0, sizeof(final_blocks));
    size_t remaining = len - offset;
    if (remaining != 0) memcpy(final_blocks, data + offset, remaining);
    final_blocks[remaining] = 0x80;
    size_t final_len = remaining < 56 ? 64 : 128;
    uint64_t bit_len = (uint64_t)len * 8;
    for (int i = 0; i < 8; i++)
        final_blocks[final_len - 1 - i] = (unsigned char)(bit_len >> (i * 8));
    sha1_block(state, final_blocks);
    if (final_len == 128) sha1_block(state, final_blocks + 64);
    for (int i = 0; i < 5; i++) {
        digest[i * 4] = (unsigned char)(state[i] >> 24);
        digest[i * 4 + 1] = (unsigned char)(state[i] >> 16);
        digest[i * 4 + 2] = (unsigned char)(state[i] >> 8);
        digest[i * 4 + 3] = (unsigned char)state[i];
    }
}

static void websocket_accept(const char* key, char output[29])
{
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char input[512];
    int input_len = snprintf(input, sizeof(input), "%s%s", key, "258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
    if (input_len < 0 || (size_t)input_len >= sizeof(input)) {
        output[0] = '\0';
        return;
    }
    unsigned char digest[20];
    sha1_digest((const unsigned char*)input, (size_t)input_len, digest);
    int out = 0;
    for (int i = 0; i < 20; i += 3) {
        uint32_t value = ((uint32_t)digest[i] << 16) |
                         ((uint32_t)digest[i + 1] << 8) |
                         (i + 2 < 20 ? digest[i + 2] : 0);
        output[out++] = alphabet[(value >> 18) & 63];
        output[out++] = alphabet[(value >> 12) & 63];
        output[out++] = alphabet[(value >> 6) & 63];
        output[out++] = alphabet[value & 63];
    }
    output[27] = '=';
    output[28] = '\0';
}

static void free_request(web_connection* connection)
{
    free(connection->request_storage);
    free(connection->decoded_uri);
    free(connection->content);
    connection->request_storage = NULL;
    connection->decoded_uri = NULL;
    connection->content = NULL;
    connection->request_method = NULL;
    connection->uri = NULL;
    connection->http_version = NULL;
    connection->query_string = NULL;
    connection->num_headers = 0;
    connection->content_len = 0;
}

static void consume_input(web_connection* connection, size_t amount)
{
    if (amount >= connection->read_length) {
        connection->read_length = 0;
        return;
    }
    memmove(connection->read_buffer, connection->read_buffer + amount,
            connection->read_length - amount);
    connection->read_length -= amount;
}

static bool append_input(web_connection* connection, const char* data, size_t len)
{
    if (len > 8 * 1024 * 1024 || connection->read_length + len > 8 * 1024 * 1024)
        return false;
    return buffer_append(&connection->read_buffer, &connection->read_length,
                         &connection->read_capacity, data, len);
}

static int parse_request(web_connection* connection, size_t* header_len, size_t* body_len,
                         bool* upgrade)
{
    size_t header_end = SIZE_MAX;
    for (size_t i = 0; i + 3 < connection->read_length; i++) {
        if (connection->read_buffer[i] == '\r' && connection->read_buffer[i + 1] == '\n' &&
            connection->read_buffer[i + 2] == '\r' && connection->read_buffer[i + 3] == '\n') {
            header_end = i;
            break;
        }
    }
    if (header_end == SIZE_MAX) {
        if (connection->read_length > 16 * 1024) return -1;
        return 0;
    }
    *header_len = header_end + 4;
    if (*header_len > 16 * 1024) return -1;

    char* storage = (char*)malloc(*header_len + 1);
    if (storage == NULL) return -1;
    memcpy(storage, connection->read_buffer, *header_len);
    storage[*header_len] = '\0';
    connection->request_storage = storage;

    char* line_end = strstr(storage, "\r\n");
    if (line_end == NULL) return -1;
    *line_end = '\0';
    char* method = storage;
    char* target = strchr(method, ' ');
    if (target == NULL) return -1;
    *target++ = '\0';
    char* version = strchr(target, ' ');
    if (version == NULL) return -1;
    *version++ = '\0';
    connection->request_method = method;
    connection->http_version = version;

    char* headers = line_end + 2;
    while (*headers != '\0' && *headers != '\r') {
        char* next = strstr(headers, "\r\n");
        if (next == NULL) break;
        *next = '\0';
        char* colon = strchr(headers, ':');
        if (colon != NULL && connection->num_headers < WEB_MAX_HEADERS) {
            *colon = '\0';
            char* value = colon + 1;
            while (*value == ' ' || *value == '\t') value++;
            char* value_end = value + strlen(value);
            while (value_end > value && (value_end[-1] == ' ' || value_end[-1] == '\t'))
                *--value_end = '\0';
            connection->http_headers[connection->num_headers].name = headers;
            connection->http_headers[connection->num_headers].value = value;
            connection->num_headers++;
        }
        headers = next + 2;
    }

    char* query = strchr(target, '?');
    if (query != NULL) {
        *query = '\0';
        connection->query_string = query + 1;
    }
    connection->decoded_uri = (char*)malloc(strlen(target) + 1);
    if (connection->decoded_uri == NULL) return -1;
    if (web_url_decode(target, strlen(target), connection->decoded_uri,
                       strlen(target) + 1, 0) < 0)
        return -1;
    connection->uri = connection->decoded_uri;
    if (connection->uri[0] == '/' || connection->uri[0] == '.')
        web_remove_double_dots_and_double_slashes(connection->decoded_uri);

    const char* content_length = web_get_header(connection, "Content-Length");
    if (content_length != NULL) {
        char* end = NULL;
        unsigned long long parsed = strtoull(content_length, &end, 10);
        if (end == content_length || *end != '\0' || parsed > 4 * 1024 * 1024)
            return -1;
        *body_len = (size_t)parsed;
    }
    else {
        *body_len = 0;
    }
    if (web_get_header(connection, "Transfer-Encoding") != NULL) return -1;
    if (*header_len + *body_len > connection->read_length) {
        free_request(connection);
        return 0;
    }

    const char* upgrade_header = web_get_header(connection, "Upgrade");
    *upgrade = upgrade_header != NULL && strcasecmp(upgrade_header, "websocket") == 0;
    return 1;
}

static void send_http_error(web_connection* connection, int status)
{
    web_send_status(connection, status);
    web_send_data(connection, NULL, 0);
    finish_http_response(connection);
}

static bool handle_upgrade(web_connection* connection, size_t header_len, size_t body_len)
{
    const char* key = web_get_header(connection, "Sec-WebSocket-Key");
    const char* version = web_get_header(connection, "Sec-WebSocket-Version");
    const char* connection_header = web_get_header(connection, "Connection");
    if (key == NULL || version == NULL || strcmp(version, "13") != 0 ||
        connection_header == NULL || strcasecmp(connection_header, "upgrade") != 0) {
        send_http_error(connection, 400);
        return true;
    }
    char accept[29];
    websocket_accept(key, accept);
    if (accept[0] == '\0') {
        send_http_error(connection, 400);
        return true;
    }
    if (transport_handler != NULL) {
        int result = transport_handler(connection, WEB_WS_HANDSHAKE);
        if (result == WEB_FALSE)
            return false;
        if (connection->response_ready || connection->status_code != 0) {
            finish_http_response(connection);
            consume_input(connection, header_len + body_len);
            return true;
        }
    }
    char response[512];
    int response_len = snprintf(response, sizeof(response),
                                "HTTP/1.1 101 Switching Protocols\r\n"
                                "Upgrade: websocket\r\n"
                                "Connection: Upgrade\r\n"
                                "Sec-WebSocket-Accept: %s\r\n\r\n", accept);
    if (response_len < 0 || (size_t)response_len >= sizeof(response) ||
        !connection_queue(connection, response, (size_t)response_len))
        return false;
    connection->is_websocket = 1;
    connection->close_after_write = false;
    consume_input(connection, header_len + body_len);
    return true;
}

static bool handle_http(web_connection* connection, size_t header_len, size_t body_len,
                        bool upgrade)
{
    if (upgrade) return handle_upgrade(connection, header_len, body_len);
    connection->content = (char*)malloc(body_len + 1);
    if (connection->content == NULL) return false;
    if (body_len != 0) memcpy(connection->content, connection->read_buffer + header_len, body_len);
    connection->content[body_len] = '\0';
    connection->content_len = body_len;
    int result = transport_handler != NULL ? transport_handler(connection, WEB_REQUEST) : WEB_FALSE;
    if (result == WEB_FALSE && !connection->response_ready && connection->status_code == 0) {
        connection->status_code = 404;
        connection->response_ready = true;
    }
    finish_http_response(connection);
    consume_input(connection, header_len + body_len);
    return true;
}

static bool append_fragment(web_connection* connection, const char* data, size_t len)
{
    if (len > 1024 * 1024 || connection->fragment_length + len > 1024 * 1024)
        return false;
    if (!buffer_append(&connection->fragment_buffer, &connection->fragment_length,
                       &connection->fragment_capacity, data, len))
        return false;
    return true;
}

static bool process_websocket_frames(web_connection* connection)
{
    while (connection->read_length >= 2) {
        const unsigned char* bytes = (const unsigned char*)connection->read_buffer;
        bool fin = (bytes[0] & 0x80) != 0;
        bool masked = (bytes[1] & 0x80) != 0;
        int opcode = bytes[0] & 0x0f;
        if ((bytes[0] & 0x70) != 0 || !masked) return false;
        uint64_t payload_len = bytes[1] & 0x7f;
        size_t header_len = 2;
        if (payload_len == 126) {
            if (connection->read_length < 4) return true;
            payload_len = ((uint64_t)bytes[2] << 8) | bytes[3];
            header_len = 4;
        }
        else if (payload_len == 127) {
            if (connection->read_length < 10) return true;
            payload_len = 0;
            for (int i = 0; i < 8; i++) payload_len = (payload_len << 8) | bytes[2 + i];
            header_len = 10;
        }
        if ((opcode == WEBSOCKET_OPCODE_CONNECTION_CLOSE || opcode == WEBSOCKET_OPCODE_PING ||
             opcode == WEBSOCKET_OPCODE_PONG) && (!fin || payload_len > 125))
            return false;
        if (payload_len > 1024 * 1024) return false;
        if (!masked || connection->read_length < header_len + 4) return true;
        size_t total_len = header_len + 4 + (size_t)payload_len;
        if (connection->read_length < total_len) return true;
        const unsigned char* mask = bytes + header_len;
        char* payload = (char*)malloc((size_t)payload_len + 1);
        if (payload == NULL) return false;
        for (size_t i = 0; i < (size_t)payload_len; i++)
            payload[i] = (char)(bytes[header_len + 4 + i] ^ mask[i & 3]);
        payload[payload_len] = '\0';
        consume_input(connection, total_len);

        if (opcode == WEBSOCKET_OPCODE_CONNECTION_CLOSE) {
            connection->content = payload;
            connection->content_len = (size_t)payload_len;
            connection->wsbits = opcode;
            if (transport_handler != NULL) transport_handler(connection, WEB_REQUEST);
            free(connection->content);
            connection->content = NULL;
            connection->content_len = 0;
            connection->close_after_write = true;
            return true;
        }
        if (opcode == WEBSOCKET_OPCODE_PING) {
            web_websocket_write(connection, WEBSOCKET_OPCODE_PONG, payload, (size_t)payload_len);
            free(payload);
            continue;
        }
        if (opcode == WEBSOCKET_OPCODE_PONG) {
            free(payload);
            continue;
        }

        if (opcode == WEBSOCKET_OPCODE_CONTINUATION) {
            if (connection->fragment_opcode == 0 || !append_fragment(connection, payload, (size_t)payload_len)) {
                free(payload);
                return false;
            }
            free(payload);
            if (!fin) continue;
            if (!buffer_reserve(&connection->fragment_buffer, &connection->fragment_capacity,
                                connection->fragment_length + 1)) {
                free(connection->fragment_buffer);
                connection->fragment_buffer = NULL;
                connection->fragment_length = connection->fragment_capacity = 0;
                connection->fragment_opcode = 0;
                return false;
            }
            connection->fragment_buffer[connection->fragment_length] = '\0';
            connection->content = connection->fragment_buffer;
            connection->content_len = connection->fragment_length;
            connection->fragment_buffer = NULL;
            connection->fragment_length = 0;
            connection->fragment_capacity = 0;
            opcode = connection->fragment_opcode;
            connection->fragment_opcode = 0;
        }
        else if (opcode == WEBSOCKET_OPCODE_TEXT || opcode == WEBSOCKET_OPCODE_BINARY) {
            if (connection->fragment_opcode != 0) {
                free(payload);
                return false;
            }
            if (!fin) {
                connection->fragment_opcode = opcode;
                if (!append_fragment(connection, payload, (size_t)payload_len)) {
                    free(payload);
                    return false;
                }
                free(payload);
                continue;
            }
            connection->content = payload;
            connection->content_len = (size_t)payload_len;
        }
        else {
            free(payload);
            return false;
        }

        if (connection->content == NULL || connection->content_len > 1024 * 1024) {
            free(connection->content);
            connection->content = NULL;
            return false;
        }
        connection->wsbits = opcode;
        int result = transport_handler != NULL ? transport_handler(connection, WEB_REQUEST) : WEB_FALSE;
        free(connection->content);
        connection->content = NULL;
        connection->content_len = 0;
        if (result == WEB_FALSE && !connection->close_after_write)
            web_websocket_write(connection, WEBSOCKET_OPCODE_CONNECTION_CLOSE, "", 0);
        if (connection->close_after_write) return true;
    }
    return true;
}

static bool process_input(web_connection* connection)
{
    if (connection->is_websocket) return process_websocket_frames(connection);
    size_t header_len = 0, body_len = 0;
    bool upgrade = false;
    int parsed = parse_request(connection, &header_len, &body_len, &upgrade);
    if (parsed < 0) return false;
    if (parsed == 0) return true;
    return handle_http(connection, header_len, body_len, upgrade);
}

static void remove_connection(web_connection* connection, bool notify)
{
    web_connection** link = &transport_connections;
    while (*link != NULL && *link != connection) link = &(*link)->next;
    if (*link == connection) *link = connection->next;
    if (notify && transport_handler != NULL) transport_handler(connection, WEB_CLOSE);
    if (connection->fd >= 0) close(connection->fd);
    free_request(connection);
    free(connection->read_buffer);
    free(connection->write_buffer);
    free(connection->response_header);
    free(connection->response_body);
    free(connection->fragment_buffer);
    free(connection);
}

static bool flush_connection(web_connection* connection)
{
    while (connection->write_offset < connection->write_length) {
        ssize_t written = send(connection->fd, connection->write_buffer + connection->write_offset,
                               connection->write_length - connection->write_offset, MSG_NOSIGNAL);
        if (written > 0) {
            connection->write_offset += (size_t)written;
            continue;
        }
        if (written < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) break;
        return false;
    }
    if (connection->write_offset == connection->write_length) {
        connection->write_offset = connection->write_length = 0;
    }
    return true;
}

int web_transport_listen(int port, web_handler_t handler)
{
    if (listen_fd >= 0 || port <= 0 || port > 65535) return -1;
    transport_handler = handler;
    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) return -1;
    int one = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    fcntl(listen_fd, F_SETFL, fcntl(listen_fd, F_GETFL, 0) | O_NONBLOCK);
    fcntl(listen_fd, F_SETFD, FD_CLOEXEC);
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons((unsigned short)port);
    if (bind(listen_fd, (struct sockaddr*)&address, sizeof(address)) != 0 ||
        listen(listen_fd, 16) != 0) {
        close(listen_fd);
        listen_fd = -1;
        return -1;
    }
    return 0;
}

static void accept_connections()
{
    while (true) {
        struct sockaddr_in peer;
        socklen_t peer_len = sizeof(peer);
        int fd = accept(listen_fd, (struct sockaddr*)&peer, &peer_len);
        if (fd < 0) {
            if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                close(listen_fd);
                listen_fd = -1;
            }
            return;
        }
        int count = 0;
        for (web_connection* connection = transport_connections; connection != NULL;
             connection = connection->next) count++;
        if (count >= 128) {
            close(fd);
            continue;
        }
        web_connection* connection = (web_connection*)calloc(1, sizeof(web_connection));
        if (connection == NULL) {
            close(fd);
            continue;
        }
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
        fcntl(fd, F_SETFD, FD_CLOEXEC);
        connection->fd = fd;
        strcpy(connection->local_ip, "127.0.0.1");
        struct sockaddr_in local;
        socklen_t local_len = sizeof(local);
        if (getsockname(fd, (struct sockaddr*)&local, &local_len) == 0) {
            connection->local_port = (unsigned short)ntohs(local.sin_port);
            if (inet_ntop(AF_INET, &local.sin_addr, connection->local_ip,
                          sizeof(connection->local_ip)) == NULL)
                strcpy(connection->local_ip, "127.0.0.1");
        }
        connection->remote_port = (unsigned short)ntohs(peer.sin_port);
        if (inet_ntop(AF_INET, &peer.sin_addr, connection->remote_ip,
                      sizeof(connection->remote_ip)) == NULL)
            strcpy(connection->remote_ip, "127.0.0.1");
        connection->next = transport_connections;
        transport_connections = connection;
    }
}

void web_transport_poll()
{
    if (listen_fd < 0) return;
    struct pollfd fds[129];
    web_connection* polled[128];
    int count = 0;
    fds[count].fd = listen_fd;
    fds[count].events = POLLIN;
    fds[count].revents = 0;
    count++;
    for (web_connection* connection = transport_connections;
         connection != NULL && count < 129; connection = connection->next) {
        polled[count - 1] = connection;
        fds[count].fd = connection->fd;
        fds[count].events = POLLIN;
        if (web_websocket_pending(connection) != 0) fds[count].events |= POLLOUT;
        fds[count].revents = 0;
        count++;
    }
    if (poll(fds, (nfds_t)count, 0) < 0) return;
    if ((fds[0].revents & POLLIN) != 0) accept_connections();

    for (int i = 1; i < count; i++) {
        web_connection* connection = polled[i - 1];
        short events = fds[i].revents;
        bool alive = true;
        if ((events & POLLIN) != 0) {
            char buffer[16384];
            ssize_t received = recv(connection->fd, buffer, sizeof(buffer), 0);
            if (received > 0) {
                if (!append_input(connection, buffer, (size_t)received)) alive = false;
            }
            else if (received == 0) {
                alive = false;
            }
            else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                alive = false;
            }
        }
        else if ((events & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            alive = false;
        }
        if (alive && !process_input(connection)) alive = false;
        if (alive && connection->is_websocket && !connection->close_after_write &&
            transport_handler != NULL)
            transport_handler(connection, WEB_POLL);
        if (alive && web_websocket_pending(connection) != 0 && !flush_connection(connection))
            alive = false;
        if (alive && connection->close_after_write && web_websocket_pending(connection) == 0)
            alive = false;
        if (!alive) remove_connection(connection, true);
    }
}




void webserver_connection_cleanup(conn_t* c) {
    nbuf_cleanup(&c->c2s);
    nbuf_cleanup(&c->s2c);
}


// The transport delivers HTTP requests and WebSocket frames to ev_handler().
// Receiver output is queued in s2c and flushed by iterate_callback().


// c2s
// client to server
// 1) websocket: {SET, SND, W/F, EXT, ADM, MFG} messages sent from .js via {msg,snd,wf,ext}_send(), received by the web_server() poll task
//		no response returned (unless s2c send_msg*() done)
// 2) HTTP GET: normal browser file downloads, response returned (e.g. .html, .css, .js, images files)
// 3) HTTP GET: AJAX requests, response returned (e.g. "GET /status")
//		eliminating most of these in favor of websocket messages so connection auth can be performed
// 4) HTTP PUT: e.g. kiwi_ajax_send() upload photo file, response returned

int web_to_app(conn_t* c, nbuf_t** nbp, bool internal_connection) {
    nbuf_t* nb;

    *nbp = NULL;
    if (c->stop_data) return 0;
    ndesc_t* ndesc = internal_connection ? &c->s2c : &c->c2s;
    if (ndesc->mc == NULL) return -1;
    nb = nbuf_dequeue(ndesc);
    if (!nb) return 0;
    assert(!nb->done && !nb->expecting_done && nb->buf && nb->len);
    nb->expecting_done = TRUE;
    *nbp = nb;

    if (cmd_debug) {
        char* cmd = nb->buf;
        cmd[nb->len] = '\0'; // okay to do this -- see nbuf.c:nbuf_allocq()
        cmd_debug_print(c, cmd, nb->len, false);
    }

    return nb->len;
}

void web_to_app_done(conn_t* c, nbuf_t* nb) {
    assert(nb->expecting_done && !nb->done);
    nb->expecting_done = FALSE;
    nb->done = TRUE;
}


// s2c
// server to client
// 1) websocket: {SND, W/F} data streams, sent by app_to_web(), received by .js via (ws).onmessage()
// 2) websocket: {MSG, ADM, MFG, EXT, DAT} messages sent by send_msg*()/web_websocket_write(), received via open_websocket() msg_cb/recv_cb routines
// 3)

void app_to_web(conn_t* c, char* s, int sl) {
    if (c->stop_data) return;
    if (c->internal_connection) {
        if (!((c->type == STREAM_SOUND && c->internal_want_snd) || (c->type == STREAM_WATERFALL && c->internal_want_wf))) {
            // printf("SKIP app_to_webinternal_connection %s sl=%d\n", rx_conn_type(c), sl);
            return;
        }
    }
    // printf("app_to_webinternal_connection %s sl=%d\n", rx_conn_type(c), sl);
    bool ovfl = nbuf_allocq(&c->s2c, s, sl);
    if (ovfl && (c->type == STREAM_SOUND || c->type == STREAM_MONITOR)) {
        cprintf(c, "S2C overflow, closing %s connection\n", rx_conn_type(c));
        c->stop_data = TRUE;
        c->kick = TRUE;
        if (c->mc != NULL) rx_server_websocket(WS_MODE_CLOSE, c->mc);
    }
    // NextTask("s2c");
}

#define WEB_SEND_HIGH_WAT (32 * 1024)


// event requests _from_ web server:
// (prompted by data coming into web server)
static int iterate_callback(struct web_connection* mc, enum web_event evt);

static int ev_handler(struct web_connection* mc, enum web_event evt) {

    // printf("ev_handler %d:%d len %d\n", mc->local_port, mc->remote_port, (int) mc->content_len);
    // printf("WEB_REQUEST: ip:%s URI:%s query:%s\n", mc->remote_ip, mc->uri, mc->query_string);

    switch (evt) {
    case WEB_REQUEST:
    case WEB_CACHE_INFO:
    case WEB_CACHE_RESULT:
    case WEB_WS_HANDSHAKE:
        return web_request(mc, evt);
    case WEB_CLOSE:
        // printf("WEB_CLOSE\n");
        rx_server_websocket(WS_MODE_CLOSE, mc);
        mc->connection_param = NULL;
        return WEB_TRUE;
    case WEB_AUTH:
        // printf("WEB_AUTH\n");
        return WEB_TRUE;
    case WEB_POLL:
        return iterate_callback(mc, evt);
    default:
        // printf("WEB_OTHER evt=%d\n", evt);
        return WEB_FALSE;
    }
}

// polled send of data _to_ web server
static int iterate_callback(struct web_connection* mc, enum web_event evt) {
    int ret;
    nbuf_t* nb;

    if (evt == WEB_POLL && mc->is_websocket) {
        conn_t* c = rx_server_websocket(WS_MODE_LOOKUP, mc);
        if (c == NULL) return WEB_FALSE;
        bool audio_stream = (c->type == STREAM_SOUND || c->type == STREAM_MONITOR);

        evWS(EC_EVENT, EV_WS, 0, "WEB_SERVER", "iterate_callback..");
        while (TRUE) {
            if (c->stop_data) break;
            if (audio_stream && web_websocket_pending(mc) > WEB_SEND_HIGH_WAT) break;
            nb = nbuf_dequeue(&c->s2c);
            // printf("s2c CHK port %d nb %p\n", mc->remote_port, nb);

            if (nb) {
                assert(!nb->done && nb->buf && nb->len);

#ifdef SND_TIMING_CK
                // check timing of audio output (assumes non-IQ mode always selected)
                snd_pkt_real_t* out = (snd_pkt_real_t*)nb->buf;
                if (c->type == STREAM_SOUND && strncmp(out->h.id, "SND", 3) == 0) {
                    u4_t now = timer_ms();
                    if (!c->audio_check) {
                        c->audio_epoch = now;
                        c->audio_sequence = c->audio_pkts_sent = c->audio_last_time = c->sum2 = 0;
                        c->audio_check = true;
                    }
                    double audio_rate = ext_update_get_sample_rateHz(c->rx_channel);
                    u4_t expected1 = c->audio_epoch + (u4_t)((1.0 / audio_rate * SND_PKT_SAMPS * c->audio_pkts_sent) * 1000.0);
                    s4_t diff1 = (s4_t)(now - expected1);
                    u4_t expected2 = (u4_t)((1.0 / audio_rate * SND_PKT_SAMPS) * 1000.0);
                    s4_t diff2 = c->audio_last_time ? (s4_t)((now - c->audio_last_time) - expected2) : 0;
                    c->audio_last_time = now;
#define DIFF1 30
#define DIFF2 1
                    if (diff1 < -DIFF1 || diff1 > DIFF1 || diff2 < -DIFF2 || diff2 > DIFF2) {
                        printf("SND%d %4d Q%d d1=%6.3f d2=%6.3f/%6.3f %.6f %f\n",
                               c->rx_channel, c->audio_sequence, nbuf_queued(&c->s2c) + 1,
                               (float)diff1 / 1e4, (float)diff2 / 1e4, (float)c->sum2 / 1e4,
                               adc_clock_system() / 1e6, audio_rate);
                    }
                    c->sum2 += diff2;
                    if (out->h.seq != c->audio_sequence) {
                        printf("SND%d SEQ expecting %d got %d, %s -------------------------\n",
                               c->rx_channel, c->audio_sequence, out->h.seq, c->ident_user);
                        c->audio_sequence = out->h.seq;
                    }
                    c->audio_sequence++;
                    c->audio_pkts_sent++;
                }
#endif

                // printf("s2c %d WEBSOCKET: %d %p\n", mc->remote_port, nb->len, nb->buf);
                ret = web_websocket_write(mc, WEBSOCKET_OPCODE_BINARY, nb->buf, nb->len);
                if (ret <= 0) printf("$$$$$$$$ socket write ret %d\n", ret);
                nb->done = TRUE;
            }
            else {
                break;
            }
        }
        evWS(EC_EVENT, EV_WS, 0, "WEB_SERVER", "..iterate_callback");
    }
    else {
        if (evt != WEB_POLL) printf("$$$$$$$$ s2c %d OTHER: %d len %d\n", mc->remote_port, (int)evt, (int)mc->content_len);
    }

    // NextTask("web callback");

    return WEB_TRUE;
}

#define WEB_SERVER_POLL_US (1000000 / 50 / 2)

void web_server(void* param) {
    (void)param;

    while (1) {
        web_transport_poll();

//#define MEAS_WEB_SERVER
#ifdef MEAS_WEB_SERVER
        u4_t quanta = FROM_VOID_PARAM(TaskSleepUsec(WEB_SERVER_POLL_US));
        static u4_t last, cps, max_quanta, sum_quanta;
        u4_t now = timer_sec();
        if (last != now) {
            for (; last < now; last++) {
                if (last < (now - 1))
                    real_printf("w- ");
                else
                    real_printf("w%d|%d/%d ", cps, sum_quanta / (cps ? cps : 1), max_quanta);
                fflush(stdout);
            }
            max_quanta = sum_quanta = 0;
            cps = 0;
        }
        else {
            if (quanta > max_quanta) max_quanta = quanta;
            sum_quanta += quanta;
            cps++;
        }
#else
        TaskSleepUsec(WEB_SERVER_POLL_US);
#endif
    }
}

char* web_server_hdr;

static bool write_proxy_handoff()
{
    char* temporary = NULL;
    char* destination = NULL;
    if (asprintf(&temporary, "%s/web888-proxy.tmp", DIR_DATA) < 0 ||
        asprintf(&destination, "%s/web888-proxy", DIR_DATA) < 0) {
        kiwi_asfree(temporary);
        kiwi_asfree(destination);
        return false;
    }
    FILE* file = fopen(temporary, "w");
    bool ok = file != NULL;
    if (ok) {
        ok = fprintf(file, "port=%d\nbackend=%d\n", net.port, net.port_backend) >= 0;
        if (fclose(file) != 0) ok = false;
    }
    if (ok && rename(temporary, destination) == 0) {
        kiwi_asfree(temporary);
        kiwi_asfree(destination);
        return true;
    }
    unlink(temporary);
    kiwi_asfree(temporary);
    kiwi_asfree(destination);
    return false;
}

void web_server_init(ws_init_t type) {
    static bool init;

    if (!init) {
        nbuf_init();

        // add the new "port_ext" config param if needed
        // done here because web_server_init(WS_INIT_CREATE) called earlier than rx_server_init() in main.c
        bool update_admcfg = false;
        net.port = admcfg_int("port", NULL, CFG_REQUIRED);
        net.port_ext = admcfg_default_int("port_ext", net.port, &update_admcfg);

#ifdef NATIVE_HARNESS
        const char* harness_port = getenv("WEBSDR_HARNESS_PORT");
        if (harness_port != NULL) {
            int port = atoi(harness_port);
            if (port <= 0 || port > 65535)
                panic("invalid WEBSDR_HARNESS_PORT");
            net.port = net.port_ext = port;
        }
#endif
#ifdef NATIVE_HARNESS
        net.port_backend = net.port;
        const char* backend_port = getenv("WEBSDR_BACKEND_PORT");
        if (backend_port != NULL) {
            int port = atoi(backend_port);
            if (port <= 0 || port > 65535 || port == net.port)
                panic("invalid WEBSDR_BACKEND_PORT");
            net.port_backend = port;
        }
#else
        net.port_backend = net.port == 8073 ? 8074 : net.port + 1;
#endif

        if (update_admcfg) admcfg_save_json(cfg_adm.json); // during init doesn't conflict with admin cfg

        asprintf(&web_server_hdr, "ZynqSDR-Web888/%d.%d", version_maj, version_min);
        init = TRUE;
    }

    if (type == WS_INIT_CREATE) {
        lprintf("webserver: public port %d/%d; HTTP backend port %d\n",
                net.port, net.port_ext, net.port_backend);
    }
    else if (type == WS_INIT_START) {
        reload_index_params();
        services_start();
    }

    if (type == WS_INIT_CREATE) {
        if (web_transport_listen(net.port_backend, ev_handler) != 0) {
            lprintf("network backend port %d in use\n", net.port_backend);
            lprintf("app already running in background?\ntry \"/etc/init.d/sdrd stop\"first\n");
            kiwi_exit(-1);
        }
        if (!write_proxy_handoff()) {
            lprintf("webserver: could not write %s/web888-proxy\n", DIR_DATA);
            kiwi_exit(-1);
        }
    }
    else { // WS_INIT_START
        bool err;
        bool test_webserver_prio = cfg_bool("test_webserver_prio", &err, CFG_OPTIONAL);
        printf("test_webserver_prio=%d err=%d\n", test_webserver_prio, err);
        if (err) test_webserver_prio = false;
        CreateTask(web_server, NULL, test_webserver_prio ? SND_PRIORITY : WEBSERVER_PRIORITY);
    }
}
