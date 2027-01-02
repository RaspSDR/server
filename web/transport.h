#pragma once

#include <stddef.h>
#include <sys/stat.h>
#include <time.h>

#define WEB_ADDRSTRLEN 64
#define WEB_MAX_HEADERS 30
#define WEB_ETAG_LEN 64

struct web_header {
    const char* name;
    const char* value;
};

struct web_cache_info {
    struct stat st;
    int cached;
    bool if_none_match;
    bool etag_match;
    char etag_server[WEB_ETAG_LEN], etag_client[WEB_ETAG_LEN];
    bool if_mod_since;
    bool not_mod_since;
    time_t server_mtime, client_mtime;
};

// The receiver keeps this structure for both network and internal connections.
// The fields after connection_param are private to the small transport in
// web_server.cpp; internal connections leave them zero.
struct web_connection {
    const char* request_method;
    const char* uri;
    const char* http_version;
    const char* query_string;

    char remote_ip[WEB_ADDRSTRLEN];
    char local_ip[WEB_ADDRSTRLEN];
    unsigned short remote_port;
    unsigned short local_port;

    int num_headers;
    struct web_header http_headers[WEB_MAX_HEADERS];

    char* content;
    size_t content_len;

    int is_websocket;
    int status_code;
    int wsbits;
    void* server_param;
    struct web_cache_info cache_info;
    void* connection_param;
    void* callback_param;

    int fd;
    struct web_connection* next;
    char* request_storage;
    char* decoded_uri;
    char* read_buffer;
    size_t read_length, read_capacity;
    char* write_buffer;
    size_t write_length, write_capacity, write_offset;
    char* response_header;
    size_t response_header_length, response_header_capacity;
    char* response_body;
    size_t response_body_length;
    bool response_ready;
    bool close_after_write;
    char* fragment_buffer;
    size_t fragment_length, fragment_capacity;
    int fragment_opcode;
};

enum web_result { WEB_FALSE, WEB_TRUE, WEB_MORE };
enum web_event {
    WEB_POLL = 100,
    WEB_CONNECT,
    WEB_AUTH,
    WEB_REQUEST,
    WEB_REPLY,
    WEB_RECV,
    WEB_CLOSE,
    WEB_WS_HANDSHAKE,
    WEB_WS_CONNECT,
    WEB_CACHE_INFO,
    WEB_CACHE_RESULT,
    WEB_OTHER
};

enum {
    WEBSOCKET_OPCODE_CONTINUATION = 0x0,
    WEBSOCKET_OPCODE_TEXT = 0x1,
    WEBSOCKET_OPCODE_BINARY = 0x2,
    WEBSOCKET_OPCODE_CONNECTION_CLOSE = 0x8,
    WEBSOCKET_OPCODE_PING = 0x9,
    WEBSOCKET_OPCODE_PONG = 0xa
};

typedef int (*web_handler_t)(struct web_connection*, enum web_event);

int web_transport_listen(int port, web_handler_t handler);
void web_transport_poll();

void web_send_status(struct web_connection* connection, int status_code);
void web_send_header(struct web_connection* connection, const char* name, const char* value);
void web_send_standard_headers(struct web_connection* connection, const char* path,
                               struct stat* st, const char* message, char* range,
                               const char* extra_headers);
size_t web_send_data(struct web_connection* connection, const void* data, int data_len);
size_t web_websocket_write(struct web_connection* connection, int opcode,
                           const char* data, size_t data_len);
size_t web_websocket_pending(const struct web_connection* connection);
const char* web_get_header(const struct web_connection* connection, const char* name);
const char* web_get_mime_type(const char* path, const char* default_mime_type);
int web_parse_multipart(const char* buffer, int buffer_len,
                        char* var_name, int var_name_len,
                        char* file_name, int file_name_len,
                        const char** data, int* data_len);

size_t web_url_encode(const char* source, size_t source_len, char* destination, size_t destination_len);
int web_url_decode(const char* source, size_t source_len, char* destination,
                   size_t destination_len, int is_form_url_encoded);
void web_bin2str(char* destination, const unsigned char* source, size_t len);
void web_remove_double_dots_and_double_slashes(char* path);

struct web_connection* web_udp_connect(const char* url);
size_t web_udp_write(struct web_connection* connection, const void* data, size_t len);
void web_udp_close(struct web_connection* connection);
