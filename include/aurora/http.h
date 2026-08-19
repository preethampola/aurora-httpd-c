#ifndef AURORA_HTTP_H
#define AURORA_HTTP_H

#include <stdbool.h>
#include <stddef.h>

#define AURORA_HTTP_METHOD_MAX 16U
#define AURORA_HTTP_TARGET_MAX 2048U
#define AURORA_HTTP_MAX_HEADER_BYTES 8192U
#define AURORA_HTTP_MAX_BODY_BYTES (1024U * 1024U)

typedef struct {
    char method[AURORA_HTTP_METHOD_MAX];
    char target[AURORA_HTTP_TARGET_MAX];
    size_t content_length;
    bool close_after_response;
    bool has_transfer_encoding;
} aurora_http_request;

typedef struct {
    char *data;
    size_t data_length;
    bool close_after_response;
    int file_fd;
    size_t file_size;
    int status;
} aurora_http_response;

typedef enum {
    AURORA_HTTP_PARSE_OK = 0,
    AURORA_HTTP_PARSE_INVALID,
    AURORA_HTTP_PARSE_TOO_LARGE
} aurora_http_parse_result;

aurora_http_parse_result aurora_http_parse_headers(
    const char *headers,
    size_t headers_length,
    aurora_http_request *request
);

bool aurora_http_make_memory_response(
    aurora_http_response *response,
    int status,
    const char *reason,
    const char *content_type,
    const void *body,
    size_t body_length,
    bool close_connection,
    bool include_body
);

bool aurora_http_handle_request(
    const aurora_http_request *request,
    const char *body,
    size_t body_length,
    const char *document_root,
    aurora_http_response *response
);

void aurora_http_response_destroy(aurora_http_response *response);

#endif
