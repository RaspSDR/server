#include "web/transport.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

static int hex_value(unsigned char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

size_t web_url_encode(const char* source, size_t source_len, char* destination, size_t destination_len)
{
    static const char* dont_escape = "._-$,;~()";
    static const char* hex = "0123456789abcdef";
    size_t i = 0, j = 0;

    if (destination_len == 0) return 0;
    while (i < source_len && j + 2 < destination_len - 1) {
        unsigned char c = (unsigned char)source[i];
        if (isalnum(c) || strchr(dont_escape, c) != NULL) {
            destination[j++] = (char)c;
        }
        else if (j + 3 < destination_len) {
            destination[j] = '%';
            destination[j + 1] = hex[c >> 4];
            destination[j + 2] = hex[c & 0xf];
            j += 3;
        }
        else {
            break;
        }
        i++;
    }
    destination[j] = '\0';
    return j;
}

int web_url_decode(const char* source, size_t source_len, char* destination,
                   size_t destination_len, int is_form_url_encoded)
{
    size_t i = 0, j = 0;
    if (destination_len == 0) return -1;

    while (i < source_len && j + 1 < destination_len) {
        unsigned char c = (unsigned char)source[i];
        if (c == '%' && i + 2 < source_len) {
            int high = hex_value((unsigned char)source[i + 1]);
            int low = hex_value((unsigned char)source[i + 2]);
            if (high >= 0 && low >= 0) {
                destination[j++] = (char)((high << 4) | low);
                i += 3;
                continue;
            }
        }
        destination[j++] = (is_form_url_encoded && c == '+') ? ' ' : (char)c;
        i++;
    }
    destination[j] = '\0';
    return i == source_len ? (int)j : -1;
}

void web_bin2str(char* destination, const unsigned char* source, size_t len)
{
    static const char* hex = "0123456789abcdef";
    for (size_t i = 0; i < len; i++) {
        destination[i * 2] = hex[source[i] >> 4];
        destination[i * 2 + 1] = hex[source[i] & 0xf];
    }
    destination[len * 2] = '\0';
}

void web_remove_double_dots_and_double_slashes(char* path)
{
    if (path == NULL) return;
    char* read = path;
    char* write = path;
    while (*read != '\0') {
        *write++ = *read++;
        if (write[-1] == '/' || write[-1] == '\\') {
            while (*read != '\0') {
                if (*read == '/' || *read == '\\') {
                    read++;
                }
                else if (read[0] == '.' && (read[1] == '/' || read[1] == '\\')) {
                    read += 2;
                }
                else if (read[0] == '.' && read[1] == '.' && read[2] == '\0') {
                    read += 2;
                }
                else if (read[0] == '.' && read[1] == '.' &&
                         (read[2] == '/' || read[2] == '\\')) {
                    read += 3;
                }
                else {
                    break;
                }
            }
        }
    }
    *write = '\0';
}

const char* web_get_mime_type(const char* path, const char* default_mime_type)
{
    static const struct { const char* extension; const char* type; } types[] = {
        { ".html", "text/html" }, { ".htm", "text/html" },
        { ".css", "text/css" }, { ".js", "application/javascript" },
        { ".json", "application/json" }, { ".cjson", "application/json" },
        { ".txt", "text/plain" }, { ".xml", "application/xml" },
        { ".png", "image/png" }, { ".jpg", "image/jpeg" },
        { ".jpeg", "image/jpeg" }, { ".gif", "image/gif" },
        { ".webp", "image/webp" }, { ".ico", "image/x-icon" },
        { ".svg", "image/svg+xml" }, { ".ttf", "font/ttf" },
        { ".woff", "font/woff" }, { ".eot", "application/vnd.ms-fontobject" },
        { ".pdf", "application/pdf" }, { ".zip", "application/zip" },
        { NULL, NULL }
    };
    if (path == NULL) return default_mime_type;
    const char* suffix = strrchr(path, '.');
    if (suffix != NULL) {
        for (size_t i = 0; types[i].extension != NULL; i++) {
            if (strcasecmp(suffix, types[i].extension) == 0) return types[i].type;
        }
    }
    return default_mime_type;
}

static int header_line_length(const char* buffer, int buffer_len, int offset)
{
    int i = offset;
    while (i < buffer_len && buffer[i] != '\n') i++;
    return i < buffer_len ? i - offset + 1 : -1;
}

static const char* find_parameter(const char* line, int line_len, const char* parameter)
{
    size_t parameter_len = strlen(parameter);
    for (int i = 0; i + (int)parameter_len <= line_len; i++) {
        if (strncasecmp(line + i, parameter, parameter_len) == 0) return line + i;
    }
    return NULL;
}

static void copy_parameter(const char* line, int line_len, const char* parameter,
                           char* output, int output_len)
{
    if (output_len <= 0) return;
    output[0] = '\0';
    const char* found = find_parameter(line, line_len, parameter);
    if (found == NULL || found >= line + line_len) return;
    const char* equals = (const char*)memchr(found, '=', line + line_len - found);
    if (equals == NULL) return;
    const char* value = equals + 1;
    while (value < line + line_len && isspace((unsigned char)*value)) value++;
    if (value >= line + line_len) return;
    char quote = (*value == '"' || *value == '\'') ? *value++ : '\0';
    const char* end = line + line_len;
    if (quote != '\0') {
        const char* close = (const char*)memchr(value, quote, end - value);
        if (close != NULL) end = close;
    }
    else {
        while (end > value && (end[-1] == '\r' || end[-1] == '\n' || end[-1] == ';')) end--;
    }
    size_t length = (size_t)(end - value);
    if (length >= (size_t)output_len) length = (size_t)output_len - 1;
    memcpy(output, value, length);
    output[length] = '\0';
}

int web_parse_multipart(const char* buffer, int buffer_len,
                        char* var_name, int var_name_len,
                        char* file_name, int file_name_len,
                        const char** data, int* data_len)
{
    if (var_name != NULL && var_name_len > 0) var_name[0] = '\0';
    if (file_name != NULL && file_name_len > 0) file_name[0] = '\0';
    if (buffer == NULL || buffer_len <= 4 || buffer[0] != '-' || buffer[1] != '-') return 0;

    int first_line = header_line_length(buffer, buffer_len, 0);
    if (first_line <= 2) return 0;
    if (first_line <= 4 || buffer[first_line - 2] != '\r' || buffer[first_line - 1] != '\n') return 0;
    int boundary_start = 2;
    int boundary_length = first_line - 4;
    if (boundary_length <= 0) return 0;

    int headers_end = -1;
    for (int i = first_line; i + 3 < buffer_len; i++) {
        if (buffer[i] == '\r' && buffer[i + 1] == '\n' &&
            buffer[i + 2] == '\r' && buffer[i + 3] == '\n') {
            headers_end = i;
            break;
        }
    }
    if (headers_end < 0) return 0;
    int content_start = headers_end + 4;

    int offset = first_line;
    while (offset < headers_end) {
        int line_len = header_line_length(buffer, headers_end, offset);
        if (line_len <= 0) break;
        const char* line = buffer + offset;
        if ((size_t)line_len >= 24 && strncasecmp(line, "Content-Disposition:", 20) == 0) {
            copy_parameter(line, line_len, "name", var_name, var_name_len);
            copy_parameter(line, line_len, "filename", file_name, file_name_len);
        }
        offset += line_len;
    }

    char delimiter[256];
    int delimiter_len = boundary_length + 4;
    if (delimiter_len > (int)sizeof(delimiter)) return 0;
    delimiter[0] = '\r'; delimiter[1] = '\n'; delimiter[2] = '-'; delimiter[3] = '-';
    memcpy(delimiter + 4, buffer + boundary_start, boundary_length);
    for (int i = content_start; i + delimiter_len <= buffer_len; i++) {
        if (memcmp(buffer + i, delimiter, delimiter_len) != 0) continue;
        int after = i + delimiter_len;
        if (after + 1 < buffer_len && buffer[after] == '-' && buffer[after + 1] == '-') {
            if (data != NULL) *data = buffer + content_start;
            if (data_len != NULL) *data_len = i - content_start;
            return 1;
        }
        if (after + 1 < buffer_len && buffer[after] == '\r' && buffer[after + 1] == '\n') {
            if (data != NULL) *data = buffer + content_start;
            if (data_len != NULL) *data_len = i - content_start;
            return 1;
        }
    }
    return 0;
}
