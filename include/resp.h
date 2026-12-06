#ifndef RESP_H
#define RESP_H

#include "buffer.h"

#include <stddef.h>

/*
 * RESP, the Redis serialization protocol (version 2). Clients send commands
 * as arrays of bulk strings:
 *
 *   *3\r\n$3\r\nSET\r\n$3\r\nkey\r\n$5\r\nvalue\r\n
 *
 * or, typed by hand, as one "inline" line: SET key value\r\n
 */

#define RESP_MAX_ARGS 1024
#define RESP_MAX_BULK (8 * 1024 * 1024) /* largest single argument */
#define RESP_MAX_INLINE (64 * 1024)     /* longest inline command line */

typedef struct {
    const char *ptr; /* points into the caller's buffer; not NUL-terminated */
    size_t len;
} resp_arg_t;

typedef struct {
    size_t argc;
    resp_arg_t argv[RESP_MAX_ARGS];
    size_t consumed;   /* bytes used, so the caller can drop them */
    const char *error; /* protocol error message when RESP_ERROR */
} resp_command_t;

typedef enum {
    RESP_INCOMPLETE, /* need more bytes */
    RESP_OK,         /* one command parsed (argc may be 0 for an empty line) */
    RESP_ERROR       /* malformed; the connection should be closed */
} resp_status_t;

/* Parses one command from the start of buf. Binary-safe: bulk strings may
 * contain any bytes, including CR, LF, and NUL. */
resp_status_t resp_parse_command(const char *buf, size_t len, resp_command_t *cmd);

/* Reply writers. Each returns false if memory ran out. */
bool resp_simple(buffer_t *out, const char *s);             /* +OK      */
bool resp_error(buffer_t *out, const char *message);        /* -ERR ... */
bool resp_integer(buffer_t *out, long long n);              /* :42      */
bool resp_bulk(buffer_t *out, const char *ptr, size_t len); /* $5 hello */
bool resp_null(buffer_t *out);                              /* $-1      */

/* Encodes a command as a RESP array (used to write the append-only log). */
bool resp_command(buffer_t *out, size_t argc, const resp_arg_t *argv);

#endif /* RESP_H */
