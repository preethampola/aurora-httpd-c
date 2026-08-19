#include "aurora/http.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    const char *data;
    size_t length;
} text_view;

static const char *find_bytes(
    const char *data,
    size_t length,
    const char *needle,
    size_t needle_length
) {
    if (needle_length == 0U || length < needle_length) {
        return NULL;
    }
    for (size_t index = 0U; index <= length - needle_length; ++index) {
        if (memcmp(data + index, needle, needle_length) == 0) {
            return data + index;
        }
    }
    return NULL;
}

static text_view trim(text_view value) {
    while (value.length > 0U && isspace((unsigned char)value.data[0]) != 0) {
        value.data++;
        value.length--;
    }
    while (value.length > 0U &&
           isspace((unsigned char)value.data[value.length - 1U]) != 0) {
        value.length--;
    }
    return value;
}

static bool view_equals_case_insensitive(text_view value, const char *literal) {
    const size_t length = strlen(literal);
    return value.length == length && strncasecmp(value.data, literal, length) == 0;
}

static bool view_contains_case_insensitive(text_view value, const char *needle) {
    const size_t needle_length = strlen(needle);
    if (needle_length == 0U || value.length < needle_length) {
        return false;
    }
    for (size_t index = 0U; index <= value.length - needle_length; ++index) {
        if (strncasecmp(value.data + index, needle, needle_length) == 0) {
            return true;
        }
    }
    return false;
}

static bool copy_view(char *destination, size_t capacity, text_view source) {
    if (source.length + 1U > capacity) {
        return false;
    }
    memcpy(destination, source.data, source.length);
    destination[source.length] = '\0';
    return true;
}

static bool parse_decimal_size(text_view value, size_t *result) {
    value = trim(value);
    if (value.length == 0U) {
        return false;
    }
    size_t parsed = 0U;
    for (size_t index = 0U; index < value.length; ++index) {
        const unsigned char character = (unsigned char)value.data[index];
        if (!isdigit(character)) {
            return false;
        }
        const size_t digit = (size_t)(character - (unsigned char)'0');
        if (parsed > (SIZE_MAX - digit) / 10U) {
            return false;
        }
        parsed = parsed * 10U + digit;
    }
    *result = parsed;
    return true;
}

static bool valid_header_name(text_view name) {
    if (name.length == 0U) {
        return false;
    }
    for (size_t index = 0U; index < name.length; ++index) {
        const unsigned char character = (unsigned char)name.data[index];
        if (!(isalnum(character) != 0 || strchr("!#$%&'*+-.^_`|~", character) != NULL)) {
            return false;
        }
    }
    return true;
}

aurora_http_parse_result aurora_http_parse_headers(
    const char *headers,
    size_t headers_length,
    aurora_http_request *request
) {
    if (headers == NULL || request == NULL || headers_length == 0U ||
        headers_length > AURORA_HTTP_MAX_HEADER_BYTES) {
        return headers_length > AURORA_HTTP_MAX_HEADER_BYTES
            ? AURORA_HTTP_PARSE_TOO_LARGE
            : AURORA_HTTP_PARSE_INVALID;
    }
    if (memchr(headers, '\0', headers_length) != NULL) {
        return AURORA_HTTP_PARSE_INVALID;
    }
    memset(request, 0, sizeof(*request));

    const char *request_line_end = find_bytes(headers, headers_length, "\r\n", 2U);
    if (request_line_end == NULL) {
        return AURORA_HTTP_PARSE_INVALID;
    }
    const size_t request_line_length = (size_t)(request_line_end - headers);
    const char *first_space = memchr(headers, ' ', request_line_length);
    if (first_space == NULL || first_space == headers) {
        return AURORA_HTTP_PARSE_INVALID;
    }
    const size_t remaining_after_method = request_line_length -
        (size_t)(first_space + 1 - headers);
    const char *second_space = memchr(first_space + 1, ' ', remaining_after_method);
    if (second_space == NULL || second_space == first_space + 1) {
        return AURORA_HTTP_PARSE_INVALID;
    }
    const text_view method = {headers, (size_t)(first_space - headers)};
    const text_view target = {
        first_space + 1,
        (size_t)(second_space - (first_space + 1))
    };
    const text_view version = {
        second_space + 1,
        request_line_length - (size_t)(second_space + 1 - headers)
    };
    if (version.length != 8U || memcmp(version.data, "HTTP/1.1", 8U) != 0 ||
        !valid_header_name(method) ||
        !copy_view(request->method, sizeof(request->method), method) ||
        !copy_view(request->target, sizeof(request->target), target)) {
        return AURORA_HTTP_PARSE_INVALID;
    }

    bool content_length_seen = false;
    size_t position = request_line_length + 2U;
    while (position < headers_length) {
        const char *line_end = find_bytes(
            headers + position,
            headers_length - position,
            "\r\n",
            2U
        );
        const size_t line_length = line_end == NULL
            ? headers_length - position
            : (size_t)(line_end - (headers + position));
        if (line_length == 0U) {
            return AURORA_HTTP_PARSE_INVALID;
        }
        const char *colon = memchr(headers + position, ':', line_length);
        if (colon == NULL) {
            return AURORA_HTTP_PARSE_INVALID;
        }
        const text_view name = (text_view){
            headers + position,
            (size_t)(colon - (headers + position))
        };
        const text_view value = trim((text_view){
            colon + 1,
            line_length - (size_t)(colon + 1 - (headers + position))
        });
        if (!valid_header_name(name)) {
            return AURORA_HTTP_PARSE_INVALID;
        }
        if (view_equals_case_insensitive(name, "connection") &&
            view_contains_case_insensitive(value, "close")) {
            request->close_after_response = true;
        } else if (view_equals_case_insensitive(name, "transfer-encoding") &&
                   value.length > 0U) {
            request->has_transfer_encoding = true;
        } else if (view_equals_case_insensitive(name, "content-length")) {
            if (content_length_seen || !parse_decimal_size(value, &request->content_length)) {
                return AURORA_HTTP_PARSE_INVALID;
            }
            content_length_seen = true;
        }
        if (line_end == NULL) {
            break;
        }
        position += line_length + 2U;
    }
    return AURORA_HTTP_PARSE_OK;
}

static bool allocate_response(
    aurora_http_response *response,
    int status,
    const char *reason,
    const char *content_type,
    const void *body,
    size_t body_length,
    bool close_connection,
    bool include_body
) {
    const char *connection = close_connection ? "close" : "keep-alive";
    const int header_length = snprintf(
        NULL,
        0,
        "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
        "Connection: %s\r\n\r\n",
        status,
        reason,
        content_type,
        body_length,
        connection
    );
    if (header_length < 0) {
        return false;
    }
    const size_t header_size = (size_t)header_length;
    const size_t transmitted_body = include_body ? body_length : 0U;
    if (header_size > SIZE_MAX - transmitted_body - 1U) {
        return false;
    }
    char *data = malloc(header_size + transmitted_body + 1U);
    if (data == NULL) {
        return false;
    }
    const int written = snprintf(
        data,
        header_size + 1U,
        "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
        "Connection: %s\r\n\r\n",
        status,
        reason,
        content_type,
        body_length,
        connection
    );
    if (written != header_length) {
        free(data);
        return false;
    }
    if (transmitted_body > 0U) {
        memcpy(data + header_size, body, transmitted_body);
    }
    data[header_size + transmitted_body] = '\0';
    *response = (aurora_http_response){
        .data = data,
        .data_length = header_size + transmitted_body,
        .close_after_response = close_connection,
        .file_fd = -1,
        .file_size = 0U,
        .status = status
    };
    return true;
}

bool aurora_http_make_memory_response(
    aurora_http_response *response,
    int status,
    const char *reason,
    const char *content_type,
    const void *body,
    size_t body_length,
    bool close_connection,
    bool include_body
) {
    if (response == NULL || reason == NULL || content_type == NULL ||
        (body_length > 0U && body == NULL)) {
        return false;
    }
    return allocate_response(
        response,
        status,
        reason,
        content_type,
        body,
        body_length,
        close_connection,
        include_body
    );
}

static int hex_value(char character) {
    if (character >= '0' && character <= '9') {
        return character - '0';
    }
    if (character >= 'a' && character <= 'f') {
        return character - 'a' + 10;
    }
    if (character >= 'A' && character <= 'F') {
        return character - 'A' + 10;
    }
    return -1;
}

static bool decode_target_path(
    const char *target,
    char *decoded,
    size_t capacity,
    bool *forbidden
) {
    *forbidden = false;
    const size_t target_length = strcspn(target, "?#");
    if (target_length == 0U || target[0] != '/' || target_length >= capacity) {
        return false;
    }
    size_t output = 0U;
    for (size_t index = 0U; index < target_length; ++index) {
        unsigned char value = (unsigned char)target[index];
        if (value == (unsigned char)'%') {
            if (index + 2U >= target_length) {
                return false;
            }
            const int high = hex_value(target[index + 1U]);
            const int low = hex_value(target[index + 2U]);
            if (high < 0 || low < 0) {
                return false;
            }
            value = (unsigned char)((high << 4) | low);
            index += 2U;
        }
        if (value == 0U || value == (unsigned char)'\\') {
            return false;
        }
        decoded[output++] = (char)value;
    }
    decoded[output] = '\0';

    const char *segment = decoded + 1;
    while (*segment != '\0') {
        const char *slash = strchr(segment, '/');
        const size_t length = slash == NULL
            ? strlen(segment)
            : (size_t)(slash - segment);
        if (length == 2U && segment[0] == '.' && segment[1] == '.') {
            *forbidden = true;
            return true;
        }
        if (slash == NULL) {
            break;
        }
        segment = slash + 1;
    }
    return true;
}

static bool path_is_within_root(const char *path, const char *root) {
    const size_t root_length = strlen(root);
    if (root_length == 1U && root[0] == '/') {
        return true;
    }
    return strncmp(path, root, root_length) == 0 &&
        (path[root_length] == '\0' || path[root_length] == '/');
}

static const char *mime_type_for(const char *path) {
    const char *extension = strrchr(path, '.');
    if (extension == NULL) return "application/octet-stream";
    if (strcasecmp(extension, ".html") == 0 || strcasecmp(extension, ".htm") == 0)
        return "text/html; charset=utf-8";
    if (strcasecmp(extension, ".css") == 0) return "text/css; charset=utf-8";
    if (strcasecmp(extension, ".js") == 0) return "text/javascript; charset=utf-8";
    if (strcasecmp(extension, ".json") == 0) return "application/json; charset=utf-8";
    if (strcasecmp(extension, ".svg") == 0) return "image/svg+xml";
    if (strcasecmp(extension, ".png") == 0) return "image/png";
    if (strcasecmp(extension, ".jpg") == 0 || strcasecmp(extension, ".jpeg") == 0)
        return "image/jpeg";
    if (strcasecmp(extension, ".gif") == 0) return "image/gif";
    if (strcasecmp(extension, ".txt") == 0) return "text/plain; charset=utf-8";
    return "application/octet-stream";
}

static bool error_response(
    aurora_http_response *response,
    int status,
    const char *reason,
    const char *message,
    bool close_connection,
    bool include_body
) {
    return allocate_response(
        response,
        status,
        reason,
        "text/plain; charset=utf-8",
        message,
        strlen(message),
        close_connection,
        include_body
    );
}

static bool serve_static_file(
    const aurora_http_request *request,
    const char *document_root,
    aurora_http_response *response,
    bool include_body
) {
    char decoded[AURORA_HTTP_TARGET_MAX];
    bool forbidden = false;
    if (!decode_target_path(request->target, decoded, sizeof(decoded), &forbidden)) {
        return error_response(response, 400, "Bad Request", "Invalid request target.\n",
                              request->close_after_response, include_body);
    }
    if (forbidden) {
        return error_response(
            response, 403, "Forbidden",
            "Access outside the document root is forbidden.\n",
            request->close_after_response, include_body
        );
    }
    const char *relative = decoded + 1;
    if (*relative == '\0') {
        relative = "index.html";
    }
    char candidate[PATH_MAX];
    const int length = snprintf(candidate, sizeof(candidate), "%s/%s", document_root, relative);
    if (length < 0 || (size_t)length >= sizeof(candidate)) {
        return error_response(response, 414, "URI Too Long", "Request target is too long.\n",
                              true, include_body);
    }

    char resolved[PATH_MAX];
    if (realpath(candidate, resolved) == NULL) {
        if (errno == ENOENT || errno == ENOTDIR) {
            return error_response(response, 404, "Not Found",
                                  "The requested resource was not found.\n",
                                  request->close_after_response, include_body);
        }
        return error_response(response, 500, "Internal Server Error",
                              "The server could not resolve the requested file.\n",
                              true, include_body);
    }
    if (!path_is_within_root(resolved, document_root)) {
        return error_response(response, 403, "Forbidden",
                              "Access outside the document root is forbidden.\n",
                              request->close_after_response, include_body);
    }

    const int file_fd = open(resolved, O_RDONLY | O_CLOEXEC);
    if (file_fd < 0) {
        return error_response(response, 404, "Not Found",
                              "The requested resource was not found.\n",
                              request->close_after_response, include_body);
    }
    struct stat metadata;
    if (fstat(file_fd, &metadata) != 0 || !S_ISREG(metadata.st_mode) || metadata.st_size < 0) {
        (void)close(file_fd);
        return error_response(response, 404, "Not Found",
                              "The requested resource was not found.\n",
                              request->close_after_response, include_body);
    }
    const uintmax_t raw_size = (uintmax_t)metadata.st_size;
    if (raw_size > SIZE_MAX) {
        (void)close(file_fd);
        return error_response(response, 500, "Internal Server Error",
                              "The requested file is too large.\n", true, include_body);
    }
    const size_t file_size = (size_t)raw_size;
    if (!allocate_response(response, 200, "OK", mime_type_for(resolved), NULL,
                           file_size, request->close_after_response, false)) {
        (void)close(file_fd);
        return false;
    }
    if (include_body) {
        response->file_fd = file_fd;
        response->file_size = file_size;
    } else {
        (void)close(file_fd);
    }
    return true;
}

bool aurora_http_handle_request(
    const aurora_http_request *request,
    const char *body,
    size_t body_length,
    const char *document_root,
    aurora_http_response *response
) {
    if (request == NULL || document_root == NULL || response == NULL ||
        (body_length > 0U && body == NULL)) {
        return false;
    }
    *response = (aurora_http_response){.file_fd = -1};
    const bool is_head = strcmp(request->method, "HEAD") == 0;
    if (request->has_transfer_encoding) {
        return error_response(response, 501, "Not Implemented",
                              "Transfer-Encoding is not supported.\n", true, !is_head);
    }
    if (strcmp(request->method, "GET") == 0 || is_head) {
        return serve_static_file(request, document_root, response, !is_head);
    }
    if (strcmp(request->method, "POST") == 0 && strcmp(request->target, "/echo") == 0) {
        return allocate_response(response, 200, "OK", "text/plain; charset=utf-8",
                                 body, body_length, request->close_after_response, true);
    }
    if (strcmp(request->method, "POST") == 0) {
        return error_response(response, 404, "Not Found",
                              "The requested endpoint was not found.\n",
                              request->close_after_response, true);
    }
    return error_response(response, 405, "Method Not Allowed",
                          "Only GET, HEAD, and POST are supported.\n",
                          request->close_after_response, !is_head);
}

void aurora_http_response_destroy(aurora_http_response *response) {
    if (response == NULL) {
        return;
    }
    free(response->data);
    if (response->file_fd >= 0) {
        (void)close(response->file_fd);
    }
    *response = (aurora_http_response){.file_fd = -1};
}
