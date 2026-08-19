#include "aurora/buffer.h"
#include "aurora/completion_queue.h"
#include "aurora/http.h"
#include "aurora/thread_pool.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/sendfile.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define AURORA_MAX_EVENTS 128
#define AURORA_WORK_QUEUE_CAPACITY 1024U
#define AURORA_DEFAULT_MAX_CONNECTIONS 10000U
#define AURORA_MAX_TRACKED_FD 1048576

typedef struct {
    int port;
    char document_root[PATH_MAX];
    size_t worker_count;
    uint64_t idle_timeout_ms;
    size_t max_connections;
    bool access_log;
} server_config;

typedef struct {
    uint64_t id;
    aurora_buffer input;
    char *output;
    size_t output_length;
    size_t bytes_written;
    bool close_after_response;
    bool request_in_flight;
    bool peer_closed;
    char request_method[AURORA_HTTP_METHOD_MAX];
    char request_target[AURORA_HTTP_TARGET_MAX];
    uint64_t request_started_us;
    uint64_t last_activity_ms;
    int file_fd;
    off_t file_offset;
    size_t file_size;
} connection;

typedef struct {
    aurora_http_request request;
    char *body;
    size_t body_length;
    const char *document_root;
    uint64_t connection_id;
    int client_fd;
    aurora_completion_queue *completions;
} request_task;

typedef struct {
    int listener;
    int epoll_fd;
    aurora_thread_pool *workers;
    aurora_completion_queue *completions;
    connection **connections;
    size_t connection_capacity;
    size_t connection_count;
    uint64_t next_connection_id;
    server_config config;
} server;

typedef enum {
    READ_READY,
    READ_CLOSED,
    READ_ERROR,
    READ_TOO_LARGE,
    READ_OUT_OF_MEMORY
} read_result;

static volatile sig_atomic_t shutdown_requested = 0;

static void request_shutdown(int signal_number) {
    (void)signal_number;
    shutdown_requested = 1;
}

static uint64_t monotonic_time(uint64_t units_per_second) {
    struct timespec value;
    if (clock_gettime(CLOCK_MONOTONIC, &value) != 0) {
        return 0U;
    }
    return (uint64_t)value.tv_sec * units_per_second +
        (uint64_t)value.tv_nsec / (1000000000U / units_per_second);
}

static uint64_t now_ms(void) {
    return monotonic_time(1000U);
}

static uint64_t now_us(void) {
    return monotonic_time(1000000U);
}

static bool parse_size_option(const char *text, size_t *value) {
    if (text == NULL || *text == '\0' || *text == '-') {
        return false;
    }
    errno = 0;
    char *end = NULL;
    const unsigned long long parsed = strtoull(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || parsed > SIZE_MAX) {
        return false;
    }
    *value = (size_t)parsed;
    return true;
}

static void usage(FILE *stream) {
    fprintf(
        stream,
        "Usage: aurora_httpd_c [--port PORT] [--root DIRECTORY] "
        "[--workers COUNT] [--idle-timeout SECONDS] "
        "[--max-connections COUNT] [--quiet]\n"
    );
}

static bool parse_arguments(int argc, char **argv, server_config *config) {
    *config = (server_config){
        .port = 8080,
        .worker_count = 4U,
        .idle_timeout_ms = 30000U,
        .max_connections = AURORA_DEFAULT_MAX_CONNECTIONS,
        .access_log = true
    };
    const char *configured_root = "public";
    for (int index = 1; index < argc; ++index) {
        const char *option = argv[index];
        if (strcmp(option, "--help") == 0) {
            usage(stdout);
            exit(EXIT_SUCCESS);
        }
        if (strcmp(option, "--quiet") == 0) {
            config->access_log = false;
            continue;
        }
        if (index + 1 >= argc) {
            fprintf(stderr, "%s requires a value\n", option);
            return false;
        }
        const char *value = argv[++index];
        size_t parsed = 0U;
        if (strcmp(option, "--port") == 0) {
            if (!parse_size_option(value, &parsed) || parsed == 0U || parsed > 65535U) {
                fprintf(stderr, "--port must be between 1 and 65535\n");
                return false;
            }
            config->port = (int)parsed;
        } else if (strcmp(option, "--root") == 0) {
            configured_root = value;
        } else if (strcmp(option, "--workers") == 0) {
            if (!parse_size_option(value, &parsed) || parsed == 0U || parsed > 1024U) {
                fprintf(stderr, "--workers must be between 1 and 1024\n");
                return false;
            }
            config->worker_count = parsed;
        } else if (strcmp(option, "--idle-timeout") == 0) {
            if (!parse_size_option(value, &parsed) || parsed == 0U ||
                parsed > UINT64_MAX / 1000U) {
                fprintf(stderr, "--idle-timeout must be a positive integer\n");
                return false;
            }
            config->idle_timeout_ms = (uint64_t)parsed * 1000U;
        } else if (strcmp(option, "--max-connections") == 0) {
            if (!parse_size_option(value, &parsed) || parsed == 0U) {
                fprintf(stderr, "--max-connections must be a positive integer\n");
                return false;
            }
            config->max_connections = parsed;
        } else {
            fprintf(stderr, "unknown option: %s\n", option);
            return false;
        }
    }

    if (realpath(configured_root, config->document_root) == NULL) {
        fprintf(stderr, "cannot resolve document root '%s': %s\n",
                configured_root, strerror(errno));
        return false;
    }
    struct stat metadata;
    if (stat(config->document_root, &metadata) != 0 || !S_ISDIR(metadata.st_mode)) {
        fprintf(stderr, "document root is not a directory: %s\n", config->document_root);
        return false;
    }
    return true;
}

static int create_listener(int port) {
    const int listener = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (listener < 0) {
        return -1;
    }
    const int enabled = 1;
    if (setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &enabled, sizeof(enabled)) != 0) {
        (void)close(listener);
        return -1;
    }
    const struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_port = htons((uint16_t)port),
        .sin_addr.s_addr = htonl(INADDR_ANY)
    };
    if (bind(listener, (const struct sockaddr *)&address, sizeof(address)) != 0 ||
        listen(listener, SOMAXCONN) != 0) {
        (void)close(listener);
        return -1;
    }
    return listener;
}

static bool update_interest(const server *instance, int fd, uint32_t events) {
    struct epoll_event event = {.events = events, .data.fd = fd};
    return epoll_ctl(instance->epoll_fd, EPOLL_CTL_MOD, fd, &event) == 0;
}

static void close_file_transfer(connection *client) {
    if (client->file_fd >= 0) {
        (void)close(client->file_fd);
        client->file_fd = -1;
    }
    client->file_offset = 0;
    client->file_size = 0U;
}

static void connection_destroy(connection *client) {
    if (client == NULL) {
        return;
    }
    close_file_transfer(client);
    aurora_buffer_destroy(&client->input);
    free(client->output);
    free(client);
}

static bool ensure_connection_capacity(server *instance, int fd) {
    if (fd < 0 || fd >= AURORA_MAX_TRACKED_FD) {
        return false;
    }
    const size_t required = (size_t)fd + 1U;
    if (required <= instance->connection_capacity) {
        return true;
    }
    size_t capacity = instance->connection_capacity == 0U
        ? 1024U
        : instance->connection_capacity;
    while (capacity < required) {
        if (capacity > (size_t)AURORA_MAX_TRACKED_FD / 2U) {
            capacity = (size_t)AURORA_MAX_TRACKED_FD;
            break;
        }
        capacity *= 2U;
    }
    connection **resized = realloc(instance->connections, capacity * sizeof(*resized));
    if (resized == NULL) {
        return false;
    }
    memset(resized + instance->connection_capacity, 0,
           (capacity - instance->connection_capacity) * sizeof(*resized));
    instance->connections = resized;
    instance->connection_capacity = capacity;
    return true;
}

static connection *find_connection(const server *instance, int fd) {
    if (fd < 0 || (size_t)fd >= instance->connection_capacity) {
        return NULL;
    }
    return instance->connections[fd];
}

static void close_connection(server *instance, int fd) {
    connection *client = find_connection(instance, fd);
    (void)epoll_ctl(instance->epoll_fd, EPOLL_CTL_DEL, fd, NULL);
    (void)close(fd);
    if (client != NULL) {
        instance->connections[fd] = NULL;
        if (instance->connection_count > 0U) {
            instance->connection_count--;
        }
        connection_destroy(client);
    }
}

static read_result read_available(int fd, aurora_buffer *input) {
    char chunk[8192];
    const size_t maximum = AURORA_HTTP_MAX_HEADER_BYTES + AURORA_HTTP_MAX_BODY_BYTES;
    for (;;) {
        const ssize_t received = recv(fd, chunk, sizeof(chunk), 0);
        if (received > 0) {
            const size_t count = (size_t)received;
            if (count > maximum - input->length) {
                return READ_TOO_LARGE;
            }
            if (!aurora_buffer_append(input, chunk, count)) {
                return READ_OUT_OF_MEMORY;
            }
            continue;
        }
        if (received == 0) {
            return READ_CLOSED;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return READ_READY;
        }
        if (errno == EINTR) {
            continue;
        }
        return READ_ERROR;
    }
}

static size_t header_end_offset(const aurora_buffer *input) {
    if (input->length < 4U) {
        return SIZE_MAX;
    }
    for (size_t index = 0U; index <= input->length - 4U; ++index) {
        if (memcmp(input->data + index, "\r\n\r\n", 4U) == 0) {
            return index;
        }
    }
    return SIZE_MAX;
}

static void request_task_destroy(void *context) {
    request_task *task = context;
    if (task != NULL) {
        free(task->body);
        free(task);
    }
}

static void process_request(void *context) {
    request_task *task = context;
    aurora_http_response response = {.file_fd = -1};
    if (!aurora_http_handle_request(
            &task->request,
            task->body,
            task->body_length,
            task->document_root,
            &response)) {
        static const char message[] = "The server could not allocate a response.\n";
        if (!aurora_http_make_memory_response(
                &response, 500, "Internal Server Error", "text/plain; charset=utf-8",
                message, sizeof(message) - 1U, true, true)) {
            return;
        }
    }

    aurora_completion *completion = calloc(1U, sizeof(*completion));
    if (completion == NULL) {
        aurora_http_response_destroy(&response);
        return;
    }
    *completion = (aurora_completion){
        .connection_id = task->connection_id,
        .client_fd = task->client_fd,
        .response = response.data,
        .response_length = response.data_length,
        .close_after_response = response.close_after_response,
        .file_fd = response.file_fd,
        .file_size = response.file_size,
        .status = response.status,
        .next = NULL
    };
    response.data = NULL;
    response.file_fd = -1;
    if (!aurora_completion_queue_push(task->completions, completion)) {
        aurora_completion_list_destroy(completion);
    }
}

static bool assign_memory_response(
    connection *client,
    int status,
    const char *reason,
    const char *message
) {
    aurora_http_response response = {.file_fd = -1};
    if (!aurora_http_make_memory_response(
            &response,
            status,
            reason,
            "text/plain; charset=utf-8",
            message,
            strlen(message),
            true,
            true)) {
        return false;
    }
    free(client->output);
    client->output = response.data;
    client->output_length = response.data_length;
    client->bytes_written = 0U;
    client->close_after_response = true;
    response.data = NULL;
    aurora_http_response_destroy(&response);
    return true;
}

static bool queue_complete_request(server *instance, int fd, connection *client) {
    const size_t header_end = header_end_offset(&client->input);
    if (header_end == SIZE_MAX) {
        return false;
    }
    aurora_http_request request;
    const aurora_http_parse_result parsed = aurora_http_parse_headers(
        client->input.data,
        header_end,
        &request
    );
    if (parsed != AURORA_HTTP_PARSE_OK) {
        aurora_buffer_clear(&client->input);
        return assign_memory_response(
            client,
            parsed == AURORA_HTTP_PARSE_TOO_LARGE ? 431 : 400,
            parsed == AURORA_HTTP_PARSE_TOO_LARGE
                ? "Request Header Fields Too Large"
                : "Bad Request",
            parsed == AURORA_HTTP_PARSE_TOO_LARGE
                ? "Request headers are too large.\n"
                : "Malformed HTTP request headers.\n"
        );
    }
    if (client->peer_closed) {
        request.close_after_response = true;
    }
    if (request.content_length > AURORA_HTTP_MAX_BODY_BYTES) {
        aurora_buffer_clear(&client->input);
        return assign_memory_response(client, 413, "Payload Too Large",
                                      "Request body is too large.\n");
    }
    if (request.content_length > SIZE_MAX - header_end - 4U) {
        return assign_memory_response(client, 413, "Payload Too Large",
                                      "Request body is too large.\n");
    }
    const size_t request_size = header_end + 4U + request.content_length;
    if (client->input.length < request_size) {
        return false;
    }

    request_task *task = calloc(1U, sizeof(*task));
    if (task == NULL) {
        return assign_memory_response(client, 503, "Service Unavailable",
                                      "The server is temporarily overloaded.\n");
    }
    task->body = malloc(request.content_length + 1U);
    if (task->body == NULL) {
        free(task);
        return assign_memory_response(client, 503, "Service Unavailable",
                                      "The server is temporarily overloaded.\n");
    }
    if (request.content_length > 0U) {
        memcpy(task->body, client->input.data + header_end + 4U,
               request.content_length);
    }
    task->body[request.content_length] = '\0';
    task->request = request;
    task->body_length = request.content_length;
    task->document_root = instance->config.document_root;
    task->connection_id = client->id;
    task->client_fd = fd;
    task->completions = instance->completions;
    aurora_buffer_consume(&client->input, request_size);

    client->request_in_flight = true;
    (void)snprintf(client->request_method, sizeof(client->request_method), "%s",
                   request.method);
    (void)snprintf(client->request_target, sizeof(client->request_target), "%s",
                   request.target);
    client->request_started_us = now_us();
    if (!aurora_thread_pool_submit(
            instance->workers,
            process_request,
            request_task_destroy,
            task)) {
        request_task_destroy(task);
        client->request_in_flight = false;
        return assign_memory_response(client, 503, "Service Unavailable",
                                      "The server is temporarily overloaded.\n");
    }
    return true;
}

static bool write_available(int fd, connection *client) {
    while (client->bytes_written < client->output_length) {
        const ssize_t sent = send(
            fd,
            client->output + client->bytes_written,
            client->output_length - client->bytes_written,
            MSG_NOSIGNAL
        );
        if (sent > 0) {
            client->bytes_written += (size_t)sent;
            continue;
        }
        if (sent < 0 && errno == EINTR) {
            continue;
        }
        if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return true;
        }
        return false;
    }

    while (client->file_fd >= 0 && (size_t)client->file_offset < client->file_size) {
        const size_t remaining = client->file_size - (size_t)client->file_offset;
        const ssize_t sent = sendfile(fd, client->file_fd, &client->file_offset, remaining);
        if (sent > 0) {
            continue;
        }
        if (sent < 0 && errno == EINTR) {
            continue;
        }
        if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return true;
        }
        return false;
    }
    if (client->file_fd >= 0 && (size_t)client->file_offset == client->file_size) {
        close_file_transfer(client);
    }
    return true;
}

static void handle_completions(server *instance) {
    aurora_completion *completion = aurora_completion_queue_drain(instance->completions);
    while (completion != NULL) {
        aurora_completion *next = completion->next;
        completion->next = NULL;
        connection *client = find_connection(instance, completion->client_fd);
        if (client == NULL || client->id != completion->connection_id) {
            aurora_completion_list_destroy(completion);
            completion = next;
            continue;
        }
        if (instance->config.access_log) {
            const uint64_t elapsed = now_us() - client->request_started_us;
            printf("request method=%s target=%s status=%d bytes=%zu duration_us=%llu\n",
                   client->request_method,
                   client->request_target,
                   completion->status,
                   completion->response_length + completion->file_size,
                   (unsigned long long)elapsed);
        }
        client->request_in_flight = false;
        client->close_after_response = completion->close_after_response;
        free(client->output);
        client->output = completion->response;
        client->output_length = completion->response_length;
        client->bytes_written = 0U;
        client->file_fd = completion->file_fd;
        client->file_offset = 0;
        client->file_size = completion->file_size;
        const int client_fd = completion->client_fd;
        completion->response = NULL;
        completion->file_fd = -1;
        aurora_completion_list_destroy(completion);
        if (!update_interest(instance, client_fd, EPOLLOUT | EPOLLRDHUP)) {
            close_connection(instance, client_fd);
        }
        completion = next;
    }
}

static void accept_connections(server *instance) {
    for (;;) {
        const int fd = accept4(instance->listener, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return;
            }
            if (errno == EINTR) {
                continue;
            }
            fprintf(stderr, "accept4 failed: %s\n", strerror(errno));
            return;
        }
        if (instance->connection_count >= instance->config.max_connections ||
            !ensure_connection_capacity(instance, fd)) {
            (void)close(fd);
            continue;
        }
        const int enabled = 1;
        if (setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &enabled, sizeof(enabled)) != 0) {
            (void)close(fd);
            continue;
        }
        connection *client = calloc(1U, sizeof(*client));
        if (client == NULL) {
            (void)close(fd);
            continue;
        }
        client->id = instance->next_connection_id++;
        client->last_activity_ms = now_ms();
        client->file_fd = -1;
        aurora_buffer_init(&client->input);
        struct epoll_event event = {
            .events = EPOLLIN | EPOLLRDHUP,
            .data.fd = fd
        };
        if (epoll_ctl(instance->epoll_fd, EPOLL_CTL_ADD, fd, &event) != 0) {
            connection_destroy(client);
            (void)close(fd);
            continue;
        }
        instance->connections[fd] = client;
        instance->connection_count++;
    }
}

static void expire_idle_connections(server *instance) {
    const uint64_t current = now_ms();
    for (size_t index = 0U; index < instance->connection_capacity; ++index) {
        connection *client = instance->connections[index];
        if (client == NULL || client->request_in_flight || client->output != NULL ||
            client->file_fd >= 0) {
            continue;
        }
        if (current - client->last_activity_ms > instance->config.idle_timeout_ms) {
            printf("connection fd=%zu closed=idle-timeout\n", index);
            close_connection(instance, (int)index);
        }
    }
}

static void handle_client_event(server *instance, const struct epoll_event *event) {
    const int fd = event->data.fd;
    connection *client = find_connection(instance, fd);
    if (client == NULL) {
        return;
    }
    if ((event->events & EPOLLERR) != 0U) {
        close_connection(instance, fd);
        return;
    }
    const bool peer_hangup = (event->events & (EPOLLHUP | EPOLLRDHUP)) != 0U;
    if (((event->events & EPOLLIN) != 0U || peer_hangup) && client->output == NULL &&
        !client->request_in_flight) {
        const read_result result = read_available(fd, &client->input);
        client->last_activity_ms = now_ms();
        if (result == READ_ERROR ||
            (result == READ_CLOSED && client->input.length == 0U)) {
            close_connection(instance, fd);
            return;
        }
        if (result == READ_CLOSED || peer_hangup) {
            client->peer_closed = true;
        }
        if (result == READ_TOO_LARGE) {
            if (!assign_memory_response(client, 413, "Payload Too Large",
                                        "Request is too large.\n")) {
                close_connection(instance, fd);
                return;
            }
        } else if (result == READ_OUT_OF_MEMORY) {
            if (!assign_memory_response(client, 503, "Service Unavailable",
                                        "The server is temporarily overloaded.\n")) {
                close_connection(instance, fd);
                return;
            }
        } else if (header_end_offset(&client->input) == SIZE_MAX &&
                   client->input.length > AURORA_HTTP_MAX_HEADER_BYTES) {
            if (!assign_memory_response(client, 431, "Request Header Fields Too Large",
                                        "Request headers are too large.\n")) {
                close_connection(instance, fd);
                return;
            }
        } else {
            const bool queued = queue_complete_request(instance, fd, client);
            if (!queued && client->peer_closed) {
                if (!assign_memory_response(client, 400, "Bad Request",
                                            "Incomplete HTTP request.\n")) {
                    close_connection(instance, fd);
                    return;
                }
            }
        }
        if (client->output != NULL &&
            !update_interest(instance, fd, EPOLLOUT | EPOLLRDHUP)) {
            close_connection(instance, fd);
            return;
        }
    }

    client = find_connection(instance, fd);
    if (client == NULL) {
        return;
    }
    if ((event->events & EPOLLOUT) != 0U &&
        (client->output != NULL || client->file_fd >= 0)) {
        if (!write_available(fd, client)) {
            close_connection(instance, fd);
            return;
        }
        client->last_activity_ms = now_ms();
        if (client->bytes_written == client->output_length && client->file_fd < 0) {
            free(client->output);
            client->output = NULL;
            client->output_length = 0U;
            client->bytes_written = 0U;
            if (client->close_after_response) {
                close_connection(instance, fd);
                return;
            }
            if (queue_complete_request(instance, fd, client)) {
                const uint32_t interest = client->output == NULL
                    ? EPOLLIN | EPOLLRDHUP
                    : EPOLLOUT | EPOLLRDHUP;
                if (!update_interest(instance, fd, interest)) {
                    close_connection(instance, fd);
                }
            } else if (!update_interest(instance, fd, EPOLLIN | EPOLLRDHUP)) {
                close_connection(instance, fd);
            }
        }
    }
}

static void server_cleanup(server *instance) {
    if (instance->connections != NULL) {
        for (size_t index = 0U; index < instance->connection_capacity; ++index) {
            if (instance->connections[index] != NULL) {
                close_connection(instance, (int)index);
            }
        }
    }
    if (instance->listener >= 0) {
        (void)close(instance->listener);
    }
    if (instance->epoll_fd >= 0) {
        (void)close(instance->epoll_fd);
    }
    aurora_thread_pool_destroy(instance->workers);
    aurora_completion_queue_destroy(instance->completions);
    free(instance->connections);
}

int main(int argc, char **argv) {
    (void)setvbuf(stdout, NULL, _IOLBF, 0U);
    server instance = {
        .listener = -1,
        .epoll_fd = -1,
        .next_connection_id = 1U
    };
    if (!parse_arguments(argc, argv, &instance.config)) {
        usage(stderr);
        return EXIT_FAILURE;
    }

    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = request_shutdown;
    (void)sigemptyset(&action.sa_mask);
    if (sigaction(SIGINT, &action, NULL) != 0 || sigaction(SIGTERM, &action, NULL) != 0) {
        fprintf(stderr, "failed to install signal handlers: %s\n", strerror(errno));
        return EXIT_FAILURE;
    }

    instance.listener = create_listener(instance.config.port);
    instance.epoll_fd = epoll_create1(EPOLL_CLOEXEC);
    instance.completions = aurora_completion_queue_create();
    instance.workers = aurora_thread_pool_create(
        instance.config.worker_count,
        AURORA_WORK_QUEUE_CAPACITY
    );
    if (instance.listener < 0 || instance.epoll_fd < 0 ||
        instance.completions == NULL || instance.workers == NULL) {
        fprintf(stderr, "failed to initialize server: %s\n", strerror(errno));
        server_cleanup(&instance);
        return EXIT_FAILURE;
    }

    struct epoll_event listener_event = {.events = EPOLLIN, .data.fd = instance.listener};
    struct epoll_event completion_event = {
        .events = EPOLLIN,
        .data.fd = aurora_completion_queue_fd(instance.completions)
    };
    if (epoll_ctl(instance.epoll_fd, EPOLL_CTL_ADD, instance.listener,
                  &listener_event) != 0 ||
        epoll_ctl(instance.epoll_fd, EPOLL_CTL_ADD,
                  aurora_completion_queue_fd(instance.completions),
                  &completion_event) != 0) {
        fprintf(stderr, "failed to register epoll sources: %s\n", strerror(errno));
        server_cleanup(&instance);
        return EXIT_FAILURE;
    }

    printf("Aurora-C listening on http://127.0.0.1:%d root=%s workers=%zu\n",
           instance.config.port, instance.config.document_root,
           instance.config.worker_count);
    struct epoll_event events[AURORA_MAX_EVENTS];
    while (!shutdown_requested) {
        const int ready = epoll_wait(instance.epoll_fd, events, AURORA_MAX_EVENTS, 250);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            fprintf(stderr, "epoll_wait failed: %s\n", strerror(errno));
            break;
        }
        expire_idle_connections(&instance);
        for (int index = 0; index < ready; ++index) {
            const int fd = events[index].data.fd;
            if (fd == instance.listener) {
                accept_connections(&instance);
            } else if (fd == aurora_completion_queue_fd(instance.completions)) {
                handle_completions(&instance);
            } else {
                handle_client_event(&instance, &events[index]);
            }
        }
    }

    printf("Shutdown requested; closing active connections.\n");
    server_cleanup(&instance);
    return EXIT_SUCCESS;
}
