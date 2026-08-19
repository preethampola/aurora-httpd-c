#include "aurora/thread_pool.h"

#include <pthread.h>
#include <stdlib.h>

typedef struct {
    aurora_task_function function;
    aurora_task_cleanup cleanup;
    void *context;
} aurora_task;

struct aurora_thread_pool {
    pthread_t *threads;
    size_t worker_count;
    aurora_task *tasks;
    size_t capacity;
    size_t head;
    size_t tail;
    size_t count;
    bool stopping;
    pthread_mutex_t mutex;
    pthread_cond_t work_available;
};

static void *worker_main(void *context) {
    aurora_thread_pool *pool = context;
    for (;;) {
        aurora_task task = {0};
        (void)pthread_mutex_lock(&pool->mutex);
        while (!pool->stopping && pool->count == 0U) {
            (void)pthread_cond_wait(&pool->work_available, &pool->mutex);
        }
        if (pool->stopping && pool->count == 0U) {
            (void)pthread_mutex_unlock(&pool->mutex);
            return NULL;
        }
        task = pool->tasks[pool->head];
        pool->head = (pool->head + 1U) % pool->capacity;
        pool->count--;
        (void)pthread_mutex_unlock(&pool->mutex);

        task.function(task.context);
        if (task.cleanup != NULL) {
            task.cleanup(task.context);
        }
    }
}

aurora_thread_pool *aurora_thread_pool_create(
    size_t worker_count,
    size_t queue_capacity
) {
    if (worker_count == 0U || queue_capacity == 0U) {
        return NULL;
    }
    aurora_thread_pool *pool = calloc(1U, sizeof(*pool));
    if (pool == NULL) {
        return NULL;
    }
    pool->threads = calloc(worker_count, sizeof(*pool->threads));
    pool->tasks = calloc(queue_capacity, sizeof(*pool->tasks));
    if (pool->threads == NULL || pool->tasks == NULL) {
        free(pool->tasks);
        free(pool->threads);
        free(pool);
        return NULL;
    }
    if (pthread_mutex_init(&pool->mutex, NULL) != 0) {
        free(pool->tasks);
        free(pool->threads);
        free(pool);
        return NULL;
    }
    if (pthread_cond_init(&pool->work_available, NULL) != 0) {
        (void)pthread_mutex_destroy(&pool->mutex);
        free(pool->tasks);
        free(pool->threads);
        free(pool);
        return NULL;
    }
    pool->worker_count = worker_count;
    pool->capacity = queue_capacity;

    size_t started = 0U;
    for (; started < worker_count; ++started) {
        if (pthread_create(&pool->threads[started], NULL, worker_main, pool) != 0) {
            break;
        }
    }
    if (started != worker_count) {
        (void)pthread_mutex_lock(&pool->mutex);
        pool->stopping = true;
        (void)pthread_mutex_unlock(&pool->mutex);
        (void)pthread_cond_broadcast(&pool->work_available);
        for (size_t index = 0U; index < started; ++index) {
            (void)pthread_join(pool->threads[index], NULL);
        }
        (void)pthread_cond_destroy(&pool->work_available);
        (void)pthread_mutex_destroy(&pool->mutex);
        free(pool->tasks);
        free(pool->threads);
        free(pool);
        return NULL;
    }
    return pool;
}

bool aurora_thread_pool_submit(
    aurora_thread_pool *pool,
    aurora_task_function function,
    aurora_task_cleanup cleanup,
    void *context
) {
    if (pool == NULL || function == NULL) {
        return false;
    }
    (void)pthread_mutex_lock(&pool->mutex);
    if (pool->stopping || pool->count == pool->capacity) {
        (void)pthread_mutex_unlock(&pool->mutex);
        return false;
    }
    pool->tasks[pool->tail] = (aurora_task){function, cleanup, context};
    pool->tail = (pool->tail + 1U) % pool->capacity;
    pool->count++;
    (void)pthread_mutex_unlock(&pool->mutex);
    (void)pthread_cond_signal(&pool->work_available);
    return true;
}

void aurora_thread_pool_destroy(aurora_thread_pool *pool) {
    if (pool == NULL) {
        return;
    }
    (void)pthread_mutex_lock(&pool->mutex);
    pool->stopping = true;
    (void)pthread_mutex_unlock(&pool->mutex);
    (void)pthread_cond_broadcast(&pool->work_available);
    for (size_t index = 0U; index < pool->worker_count; ++index) {
        (void)pthread_join(pool->threads[index], NULL);
    }
    for (size_t index = 0U; index < pool->count; ++index) {
        const size_t position = (pool->head + index) % pool->capacity;
        if (pool->tasks[position].cleanup != NULL) {
            pool->tasks[position].cleanup(pool->tasks[position].context);
        }
    }
    (void)pthread_cond_destroy(&pool->work_available);
    (void)pthread_mutex_destroy(&pool->mutex);
    free(pool->tasks);
    free(pool->threads);
    free(pool);
}
