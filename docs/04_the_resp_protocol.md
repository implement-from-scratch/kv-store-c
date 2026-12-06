# Chapter 04: The RESP Protocol

Clients and the server exchange **RESP** (the REdis Serialization Protocol, version 2). Using it means every Redis client library and `redis-cli` can talk to this server without changes. `src/resp.c` turns bytes into commands and replies into bytes.

## Commands: arrays of bulk strings

A client sends each command as an array of **bulk strings**: the number of elements, then each element as its length followed by its bytes.

```text
*3\r\n           an array of 3 elements
$3\r\nSET\r\n    a bulk string of 3 bytes: SET
$3\r\nkey\r\n    3 bytes: key
$5\r\nvalue\r\n  5 bytes: value
```

The length prefix is what makes RESP **binary-safe**. The parser never looks inside the five bytes of `value`; it counts them. A value can contain `\r\n`, a NUL, or anything else, and it cannot be confused with the end of the command.

For people typing into `nc` or `telnet`, the server also accepts an **inline** command: one line, arguments separated by spaces. `SET key value\r\n` means the same as the array above. A line starting with `*` is an array; anything else is inline.

## Replies

The first byte of a reply says what it is:

| Reply | Bytes | Used for |
| :--- | :--- | :--- |
| simple string | `+OK\r\n` | short status text |
| error | `-ERR unknown command 'X'\r\n` | any failure |
| integer | `:42\r\n` | counts, `INCR` |
| bulk string | `$5\r\nhello\r\n` | values |
| null | `$-1\r\n` | `GET` of a missing key |

The writers are one-liners over the byte buffer from chapter 2, for example:

```c
bool resp_bulk(buffer_t *out, const char *ptr, size_t len)
{
    char head[32];
    int hlen = snprintf(head, sizeof(head), "$%zu\r\n", len);
    return buffer_append(out, head, (size_t)hlen) && buffer_append(out, ptr, len) &&
           buffer_append(out, "\r\n", 2);
}
```

## A parser that may be handed half a command

TCP delivers a stream of bytes, not messages. One `read()` may return half a command, or three commands and a piece of a fourth. So the parser is a function of the bytes received so far, with three possible answers:

```c
typedef enum {
    RESP_INCOMPLETE, /* need more bytes */
    RESP_OK,         /* one command parsed (argc may be 0 for an empty line) */
    RESP_ERROR       /* malformed; the connection should be closed */
} resp_status_t;
...
resp_status_t resp_parse_command(const char *buf, size_t len, resp_command_t *cmd);
```

On `RESP_OK`, `cmd->consumed` says how many bytes the command used, so the caller can parse the next one from `buf + consumed`. On `RESP_INCOMPLETE`, the caller keeps the bytes and tries again after the next read. The parser keeps no state between calls; it re-parses from the start of the command each time. That costs a little repeated work for commands that arrive in many pieces, and it buys a parser with no hidden state to get wrong. The unit test feeds every prefix of a command and requires `RESP_INCOMPLETE` for each one and `RESP_OK` only for the whole.

## Arguments point into the input

```c
typedef struct {
    const char *ptr; /* points into the caller's buffer; not NUL-terminated */
    size_t len;
} resp_arg_t;
```

Parsed arguments are not copied. Each is a pointer and a length into the input buffer. That saves a copy of every value on every `SET`, but it ties the arguments to the buffer: once the server consumes those bytes (or the buffer grows and `realloc` moves it), the pointers are dangling. The event loop therefore runs each command right after parsing it, before touching the buffer, and consumes the bytes only after the batch of commands is done (chapter 6).

## The bulk string loop

```c
eol = find_crlf(buf, pos + 1, len);
if (eol == 0) {
    return len - pos > 32 ? fail(cmd, "Protocol error: invalid bulk length")
                          : RESP_INCOMPLETE;
}
long long blen = 0;
if (!parse_number(buf, pos + 1, eol, &blen) || blen < 0 || blen > RESP_MAX_BULK) {
    return fail(cmd, "Protocol error: invalid bulk length");
}
size_t data = eol + 2;
if (data > len || len - data < (size_t)blen + 2) {
    return RESP_INCOMPLETE;
}
/* The length says where the bytes end; the CRLF after them must be
 * there, but nothing inside them is interpreted. */
if (buf[data + (size_t)blen] != '\r' || buf[data + (size_t)blen + 1] != '\n') {
    return fail(cmd, "Protocol error: bad bulk string terminator");
}
```

Each check is there for a reason:

- **No CRLF yet, but 32 bytes have arrived.** A length is at most a few digits. A client that sends 32 bytes without a line end is not sending a length, and waiting for more would let it fill memory.
- **Length limits.** `RESP_MAX_BULK` (8 MiB) caps one argument and `RESP_MAX_ARGS` (1024) caps the argument count. Without them, a client could send `$999999999999` and make the server wait for, and buffer, a terabyte.
- **The completeness test is written to avoid overflow.** `data + blen + 2 > len` could wrap for a huge `blen`. Subtracting on the side that cannot go negative (`len - data`, after checking `data <= len`) cannot.
- **The terminator must be there.** If the bytes after the counted data are not `\r\n`, the client and server disagree about where things are, and nothing after this point can be trusted.

## Errors close the connection

A protocol error is different from a command error. `GET` with no key is a well-formed command that gets an error reply, and the connection carries on. A malformed array means the server no longer knows where the next command starts, so it cannot find its way back into the stream. The server replies with `-ERR Protocol error: ...` and closes the connection, as Redis does.

## Inline limits

An inline command ends at a newline. Without a limit, a client could send bytes forever with no newline, so a line longer than `RESP_MAX_INLINE` (64 KiB) without one is a protocol error.

## Encoding commands

The log (chapter 7) stores commands in the same array format clients use, so the server needs to write that format too:

```c
bool resp_command(buffer_t *out, size_t argc, const resp_arg_t *argv);
```

Using the client format for the log means one parser reads both: the replay in chapter 8 is the same `resp_parse_command` the event loop uses.
