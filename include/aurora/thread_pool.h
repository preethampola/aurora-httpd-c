#ifndef AURORA_THREAD_POOL_H
#define AURORA_THREAD_POOL_H

#include <stdbool.h>
#include <stddef.h>

typedef void (*aurora_task_function)(void *context);
typedef void (*aurora_task_cleanup)(void *context);

typedef struct aurora_thread_pool aurora_thread_pool;

aurora_thread_pool *aurora_thread_pool_create(
    size_t worker_count,
    size_t queue_capacity
);
bool aurora_thread_pool_submit(
    aurora_thread_pool *pool,
    aurora_task_function function,
    aurora_task_cleanup cleanup,
    void *context
);
void aurora_thread_pool_destroy(aurora_thread_pool *pool);

#endif
