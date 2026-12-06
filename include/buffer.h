#ifndef BUFFER_H
#define BUFFER_H

#include <stdbool.h>
#include <stddef.h>

/* A growable byte buffer. Bytes are appended at the end and consumed from
 * the front. */
typedef struct {
    char *data;
    size_t len; /* bytes in use */
    size_t cap; /* bytes allocated */
} buffer_t;

void buffer_init(buffer_t *b);
void buffer_free(buffer_t *b);

/* Appends n bytes. Returns false if memory could not be allocated. */
bool buffer_append(buffer_t *b, const void *bytes, size_t n);
bool buffer_append_str(buffer_t *b, const char *s);

/* Makes room for at least n more bytes after len. */
bool buffer_reserve(buffer_t *b, size_t n);

/* Removes n bytes from the front. */
void buffer_consume(buffer_t *b, size_t n);

#endif /* BUFFER_H */
