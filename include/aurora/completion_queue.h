#ifndef AURORA_COMPLETION_QUEUE_H
#define AURORA_COMPLETION_QUEUE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct aurora_completion {
    uint64_t connection_id;
    int client_fd;
    char *response;
    size_t response_length;
    bool close_after_response;
    int file_fd;
    size_t file_size;
    int status;
    struct aurora_completion *next;
} aurora_completion;

typedef struct aurora_completion_queue aurora_completion_queue;

aurora_completion_queue *aurora_completion_queue_create(void);
int aurora_completion_queue_fd(const aurora_completion_queue *queue);
bool aurora_completion_queue_push(
    aurora_completion_queue *queue,
    aurora_completion *completion
);
aurora_completion *aurora_completion_queue_drain(aurora_completion_queue *queue);
void aurora_completion_list_destroy(aurora_completion *completion);
void aurora_completion_queue_destroy(aurora_completion_queue *queue);

#endif
