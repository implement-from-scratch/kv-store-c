#include "buffer.h"

#include <stdlib.h>
#include <string.h>

void buffer_init(buffer_t *b)
{
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void buffer_free(buffer_t *b)
{
    free(b->data);
    buffer_init(b);
}

bool buffer_reserve(buffer_t *b, size_t n)
{
    if (n <= b->cap - b->len) {
        return true;
    }
    size_t need = b->len + n;
    if (need < b->len) {
        return false; /* overflow */
    }
    /* Grow geometrically so that appending one byte at a time is still
     * linear overall. */
    size_t cap = b->cap ? b->cap : 256;
    while (cap < need) {
        if (cap > (size_t)-1 / 2) {
            cap = need;
            break;
        }
        cap *= 2;
    }
    char *data = realloc(b->data, cap);
    if (data == NULL) {
        return false;
    }
    b->data = data;
    b->cap = cap;
    return true;
}

bool buffer_append(buffer_t *b, const void *bytes, size_t n)
{
    if (n == 0) {
        return true;
    }
    if (!buffer_reserve(b, n)) {
        return false;
    }
    memcpy(b->data + b->len, bytes, n);
    b->len += n;
    return true;
}

bool buffer_append_str(buffer_t *b, const char *s)
{
    return buffer_append(b, s, strlen(s));
}

void buffer_consume(buffer_t *b, size_t n)
{
    if (n >= b->len) {
        b->len = 0;
        return;
    }
    memmove(b->data, b->data + n, b->len - n);
    b->len -= n;
}
