#include "aurora/http.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

static void expect(bool condition, const char *description) {
    if (!condition) {
        fprintf(stderr, "FAILED: %s\n", description);
        failures++;
    }
}

static aurora_http_parse_result parse(
    const char *headers,
    aurora_http_request *request
) {
    return aurora_http_parse_headers(headers, strlen(headers), request);
}

int main(void) {
    aurora_http_request request;
    expect(parse("GET /about.html HTTP/1.1\r\nHost: localhost", &request) ==
               AURORA_HTTP_PARSE_OK,
           "valid GET parses");
    expect(strcmp(request.method, "GET") == 0, "method is GET");
    expect(strcmp(request.target, "/about.html") == 0, "target is preserved");
    expect(request.content_length == 0U, "missing Content-Length means zero");
    expect(!request.close_after_response, "HTTP/1.1 defaults to keep-alive");

    expect(parse("POST /echo HTTP/1.1\r\nContent-Length: 12\r\nConnection: close",
                 &request) == AURORA_HTTP_PARSE_OK,
           "valid POST parses");
    expect(request.content_length == 12U, "Content-Length parses");
    expect(request.close_after_response, "Connection close parses");

    expect(parse("INVALID\r\nHost: localhost", &request) == AURORA_HTTP_PARSE_INVALID,
           "malformed request line is rejected");
    expect(parse("GET / HTTP/1.0\r\nHost: localhost", &request) ==
               AURORA_HTTP_PARSE_INVALID,
           "HTTP/1.0 is rejected");
    expect(parse("GET / http/1.1\r\nHost: localhost", &request) ==
               AURORA_HTTP_PARSE_INVALID,
           "protocol version is case-sensitive");
    expect(parse("G(ET / HTTP/1.1\r\nHost: localhost", &request) ==
               AURORA_HTTP_PARSE_INVALID,
           "invalid method token is rejected");
    expect(parse("POST /echo HTTP/1.1\r\nContent-Length: 1\r\nContent-Length: 2",
                 &request) == AURORA_HTTP_PARSE_INVALID,
           "duplicate Content-Length is rejected");
    expect(parse("POST /echo HTTP/1.1\r\nContent-Length: twelve", &request) ==
               AURORA_HTTP_PARSE_INVALID,
           "non-numeric Content-Length is rejected");
    expect(parse("POST /echo HTTP/1.1\r\nContent-Length: 184467440737095516160",
                 &request) == AURORA_HTTP_PARSE_INVALID,
           "overflowing Content-Length is rejected");
    expect(parse("GET / HTTP/1.1\r\nBad Header: value", &request) ==
               AURORA_HTTP_PARSE_INVALID,
           "invalid header name is rejected");
    expect(parse("GET / HTTP/1.1\r\nHost : localhost", &request) ==
               AURORA_HTTP_PARSE_INVALID,
           "whitespace before header colon is rejected");
    const char nul_request[] = "GET /\0hidden HTTP/1.1\r\nHost: localhost";
    expect(aurora_http_parse_headers(nul_request, sizeof(nul_request) - 1U, &request) ==
               AURORA_HTTP_PARSE_INVALID,
           "embedded NUL is rejected");
    expect(parse("POST /echo HTTP/1.1\r\nTransfer-Encoding: chunked", &request) ==
               AURORA_HTTP_PARSE_OK && request.has_transfer_encoding,
           "Transfer-Encoding is detected");

    static const char body[] = "hello";
    aurora_http_response response = {.file_fd = -1};
    expect(aurora_http_make_memory_response(
               &response, 200, "OK", "text/plain", body, sizeof(body) - 1U,
               false, true),
           "memory response allocation succeeds");
    expect(strstr(response.data, "HTTP/1.1 200 OK\r\n") == response.data,
           "response status line is correct");
    expect(strstr(response.data, "Content-Length: 5\r\n") != NULL,
           "response content length is correct");
    expect(response.data_length >= 5U &&
               memcmp(response.data + response.data_length - 5U, "hello", 5U) == 0,
           "response contains body");
    aurora_http_response_destroy(&response);

    if (failures != 0) {
        fprintf(stderr, "%d test(s) failed\n", failures);
        return EXIT_FAILURE;
    }
    puts("All Aurora-C HTTP unit tests passed");
    return EXIT_SUCCESS;
}
