#ifndef AURORA_BUFFER_H
#define AURORA_BUFFER_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    char *data;
    size_t length;
    size_t capacity;
} aurora_buffer;

void aurora_buffer_init(aurora_buffer *buffer);
void aurora_buffer_destroy(aurora_buffer *buffer);
bool aurora_buffer_reserve(aurora_buffer *buffer, size_t required_capacity);
bool aurora_buffer_append(aurora_buffer *buffer, const void *data, size_t length);
void aurora_buffer_consume(aurora_buffer *buffer, size_t length);
void aurora_buffer_clear(aurora_buffer *buffer);

#endif
