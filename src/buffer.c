#include "aurora/buffer.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

void aurora_buffer_init(aurora_buffer *buffer) {
    if (buffer == NULL) {
        return;
    }
    buffer->data = NULL;
    buffer->length = 0U;
    buffer->capacity = 0U;
}

void aurora_buffer_destroy(aurora_buffer *buffer) {
    if (buffer == NULL) {
        return;
    }
    free(buffer->data);
    aurora_buffer_init(buffer);
}

bool aurora_buffer_reserve(aurora_buffer *buffer, size_t required_capacity) {
    if (buffer == NULL) {
        return false;
    }
    if (required_capacity <= buffer->capacity) {
        return true;
    }
    if (required_capacity > SIZE_MAX / 2U) {
        return false;
    }

    size_t capacity = buffer->capacity == 0U ? 4096U : buffer->capacity;
    while (capacity < required_capacity) {
        if (capacity > SIZE_MAX / 2U) {
            capacity = required_capacity;
            break;
        }
        capacity *= 2U;
    }

    char *resized = realloc(buffer->data, capacity);
    if (resized == NULL) {
        return false;
    }
    buffer->data = resized;
    buffer->capacity = capacity;
    return true;
}

bool aurora_buffer_append(aurora_buffer *buffer, const void *data, size_t length) {
    if (buffer == NULL || (length > 0U && data == NULL) ||
        length > SIZE_MAX - buffer->length) {
        return false;
    }
    const size_t new_length = buffer->length + length;
    if (new_length == SIZE_MAX) {
        return false;
    }
    if (!aurora_buffer_reserve(buffer, new_length + 1U)) {
        return false;
    }
    if (length > 0U) {
        memcpy(buffer->data + buffer->length, data, length);
    }
    buffer->length = new_length;
    buffer->data[new_length] = '\0';
    return true;
}

void aurora_buffer_consume(aurora_buffer *buffer, size_t length) {
    if (buffer == NULL || length == 0U) {
        return;
    }
    if (length >= buffer->length) {
        aurora_buffer_clear(buffer);
        return;
    }
    memmove(buffer->data, buffer->data + length, buffer->length - length);
    buffer->length -= length;
    buffer->data[buffer->length] = '\0';
}

void aurora_buffer_clear(aurora_buffer *buffer) {
    if (buffer == NULL) {
        return;
    }
    buffer->length = 0U;
    if (buffer->data != NULL) {
        buffer->data[0] = '\0';
    }
}
