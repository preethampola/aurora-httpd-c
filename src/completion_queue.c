#include "aurora/completion_queue.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/eventfd.h>
#include <unistd.h>

struct aurora_completion_queue {
    int event_fd;
    pthread_mutex_t mutex;
    aurora_completion *head;
    aurora_completion *tail;
    bool stopping;
};

aurora_completion_queue *aurora_completion_queue_create(void) {
    aurora_completion_queue *queue = calloc(1U, sizeof(*queue));
    if (queue == NULL) {
        return NULL;
    }
    queue->event_fd = eventfd(0U, EFD_NONBLOCK | EFD_CLOEXEC);
    if (queue->event_fd < 0 || pthread_mutex_init(&queue->mutex, NULL) != 0) {
        if (queue->event_fd >= 0) {
            (void)close(queue->event_fd);
        }
        free(queue);
        return NULL;
    }
    return queue;
}

int aurora_completion_queue_fd(const aurora_completion_queue *queue) {
    return queue == NULL ? -1 : queue->event_fd;
}

bool aurora_completion_queue_push(
    aurora_completion_queue *queue,
    aurora_completion *completion
) {
    if (queue == NULL || completion == NULL) {
        return false;
    }
    completion->next = NULL;
    (void)pthread_mutex_lock(&queue->mutex);
    if (queue->stopping) {
        (void)pthread_mutex_unlock(&queue->mutex);
        return false;
    }
    if (queue->tail == NULL) {
        queue->head = completion;
    } else {
        queue->tail->next = completion;
    }
    queue->tail = completion;
    (void)pthread_mutex_unlock(&queue->mutex);

    const uint64_t notification = 1U;
    ssize_t result;
    do {
        result = write(queue->event_fd, &notification, sizeof(notification));
    } while (result < 0 && errno == EINTR);
    return true;
}

aurora_completion *aurora_completion_queue_drain(aurora_completion_queue *queue) {
    if (queue == NULL) {
        return NULL;
    }
    uint64_t count;
    for (;;) {
        const ssize_t result = read(queue->event_fd, &count, sizeof(count));
        if (result == (ssize_t)sizeof(count)) {
            continue;
        }
        if (result < 0 && errno == EINTR) {
            continue;
        }
        break;
    }

    (void)pthread_mutex_lock(&queue->mutex);
    aurora_completion *head = queue->head;
    queue->head = NULL;
    queue->tail = NULL;
    (void)pthread_mutex_unlock(&queue->mutex);
    return head;
}

void aurora_completion_list_destroy(aurora_completion *completion) {
    while (completion != NULL) {
        aurora_completion *next = completion->next;
        free(completion->response);
        if (completion->file_fd >= 0) {
            (void)close(completion->file_fd);
        }
        free(completion);
        completion = next;
    }
}

void aurora_completion_queue_destroy(aurora_completion_queue *queue) {
    if (queue == NULL) {
        return;
    }
    (void)pthread_mutex_lock(&queue->mutex);
    queue->stopping = true;
    aurora_completion *pending = queue->head;
    queue->head = NULL;
    queue->tail = NULL;
    (void)pthread_mutex_unlock(&queue->mutex);
    aurora_completion_list_destroy(pending);
    (void)close(queue->event_fd);
    (void)pthread_mutex_destroy(&queue->mutex);
    free(queue);
}
