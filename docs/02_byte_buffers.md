# Chapter 02: Byte Buffers

Three parts of the server need a piece of memory that grows as bytes arrive: each client's input (commands that have been read but not run), each client's output (replies that have been produced but not sent), and the log, which builds each command in memory before writing it. `src/buffer.c` provides one type for all three.

```c
typedef struct {
    char *data;
    size_t len; /* bytes in use */
    size_t cap; /* bytes allocated */
} buffer_t;
```

Bytes are added at the end and removed from the front:

```text
data -->  [ used bytes ............ | free space ...... ]
          0                       len                 cap
```

## Growing

`buffer_reserve(b, n)` makes sure there is room for `n` more bytes:

```c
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
    ...
}
```

Two details matter here.

**The capacity doubles.** If each append grew the buffer by exactly the bytes it needed, appending one byte at a time would copy the whole buffer on every append: quadratic work. Doubling means each byte is copied a constant number of times on average, so filling a buffer of `n` bytes costs time proportional to `n`.

**The size arithmetic is checked.** `len + n` can wrap around to a small number if `n` is huge. The test `need < b->len` catches that wrap. The comparison at the top is written as `n <= cap - len` rather than `len + n <= cap` for the same reason: `cap - len` cannot wrap, because `len` never exceeds `cap`.

`realloc` may move the data. Nothing in the server keeps a pointer into a buffer across a call that might grow it, and chapter 4 shows why that rule matters for parsed commands.

## Consuming from the front

When the server has run a command, those bytes are no longer needed:

```c
void buffer_consume(buffer_t *b, size_t n)
{
    if (n >= b->len) {
        b->len = 0;
        return;
    }
    memmove(b->data, b->data + n, b->len - n);
    b->len -= n;
}
```

Removing bytes means moving the rest down with `memmove`, which copies them. That is cheap here because the event loop consumes everything it has parsed in one call, after running all complete commands (chapter 6). Usually nothing is left, and the call only resets `len`. A ring buffer would avoid the copy entirely, at the cost of commands that wrap around the end of the memory, which the parser would then have to handle. A flat buffer keeps the parser simple.

## Tests

`tests/test_buffer.c` appends 100,000 single bytes and checks that every one survived the reallocations, consumes more than the buffer holds, and checks that the overflow test refuses a size that would wrap.
