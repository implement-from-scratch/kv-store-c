# Chapter 06: The Event Loop

`src/server.c` serves every client from one thread. It uses the same structure as [tcp-server-c](https://github.com/implement-from-scratch/tcp-server-c): non-blocking sockets and edge-triggered `epoll`. This chapter covers what a database adds on top of an echo server: pipelined commands, clients that do not read their replies, and protocol errors.

One thread also gives the store a property for free: commands run one at a time, in the order they arrive. Ten clients running `INCR counter` at once never lose an increment, and the hash table needs no locks. The integration test checks this with ten threads doing 50 increments each.

## A client

```c
typedef struct {
    int fd;
    buffer_t in;    /* bytes read, not yet run as commands */
    buffer_t out;   /* replies not yet sent */
    size_t out_pos; /* how much of out has been sent */
    bool quit;      /* close once the output is sent (QUIT or protocol error) */
    bool peer_closed;
} client_t;
```

```text
in:   [ SET a 1 | GET a | INCR n | *2\r\n$3\r\nGE ]
        complete commands, run in order   an incomplete command waits

out:  [ +OK\r\n $1\r\n1\r\n | :5\r\n ]
        sent already    ^     waiting
                     out_pos
```

## One round for a client

When `epoll` reports a client, `client_handle` reads, runs commands, and writes:

```c
for (;;) {
    if (!c->peer_closed && !c->quit && client_read(c) < 0) {
        client_close(c);
        return;
    }
    bool progressed = client_process(store, c, cmd);
    int flushed = client_flush(c);
    ...
}
```

`client_read` reads until `EAGAIN`, because with edge-triggered `epoll` the server is told about new data once, not again while it sits unread. `client_flush` writes until the output is gone or the socket is full.

## Pipelining

A client does not have to wait for each reply before sending the next command. It can send a thousand `SET`s in one write and read a thousand `+OK`s afterwards. This is **pipelining**, and it is how real clients load data quickly: it turns a thousand network round trips into one.

The server supports it without extra code, because `client_process` runs every complete command in the buffer, in order, before consuming any of them:

```c
size_t used = 0;
bool progressed = false;
while (!c->quit && c->out.len - c->out_pos < OUTPUT_HIGH_WATER) {
    resp_status_t status = resp_parse_command(c->in.data + used, c->in.len - used, cmd);
    if (status == RESP_INCOMPLETE) {
        ...
        break;
    }
    ...
    used += cmd->consumed;
    progressed = true;
    if (cmd->argc > 0 && !command_execute(store, cmd, &c->out)) {
        c->quit = true;
    }
}
buffer_consume(&c->in, used);
```

Each command runs while its arguments still point into `c->in`, before `buffer_consume` moves the bytes, as chapter 4 requires. One `buffer_consume` at the end moves the leftover incomplete command (if any) to the front once, instead of once per command.

## Backpressure

Pipelining has a dangerous side. A client can send `GET bigkey` ten thousand times and never read a reply. Each reply is appended to `c->out`, and if the server kept running commands, a few kilobytes of requests could make it buffer gigabytes of replies.

The loop condition stops that:

```c
#define OUTPUT_HIGH_WATER (1024 * 1024)
...
while (!c->quit && c->out.len - c->out_pos < OUTPUT_HIGH_WATER) {
```

Once a megabyte of replies is waiting, the server stops running this client's commands. They stay in the input buffer. When the socket is full, `client_flush` returns 0 and the server asks `epoll` to report when the socket can take more:

```c
ev.events = EPOLLIN | EPOLLET | (c->out.len > c->out_pos ? EPOLLOUT : 0);
```

When the client reads and `EPOLLOUT` fires, `client_handle` runs again: the output drains, the condition becomes true again, and the held-back commands run. That is **backpressure**: a slow reader slows down only itself, and the server's memory for that client stays bounded. The integration test pipelines 400 reads of a 64 KiB value (26 MB of replies), waits before reading any, and then checks that every reply arrives whole and in order.

After the output is flushed, the loop goes round again if it made progress and input is left, because the held-back commands are already in the buffer and no new `EPOLLIN` will come for them:

```c
if (progressed && c->in.len > 0) {
    continue;
}
```

## Bounding the input

The input buffer needs a limit too. A single command can legitimately be large (an 8 MiB value), but it cannot be larger than `RESP_MAX_BULK` plus some framing. So the server stops reading once a client holds more than that without a complete command:

```c
#define INPUT_LIMIT (RESP_MAX_BULK + 64 * 1024)
```

and `client_process` turns that into a protocol error. Together with the parser's own limits from chapter 4, no client can make the server hold more than about 9 MiB of input and 1 MiB of output, plus one reply's worth of overshoot.

## Closing

Three things close a connection:

- **`QUIT` or a protocol error** sets `c->quit`. The server stops running commands, sends what is in the output buffer (the `+OK` or the error), and closes once it is all sent.
- **The client closes its end.** `read` returns 0 and sets `peer_closed`. Commands that arrived before the close still run and their replies are sent. Whatever is left in the buffer is an incomplete command that can never finish, so the connection is closed.
- **A socket error.** The connection is closed at once.

`SIGPIPE` is ignored in `main.c`, so writing to a client that has gone away returns an error instead of killing the server.

## The once-a-second tick

```c
int n = epoll_wait(g_epoll_fd, events, MAX_EVENTS, 1000);
...
if (config->store->aof) {
    aof_tick(config->store->aof, time(NULL));
}
```

`epoll_wait` waits at most one second, so the loop wakes up at least once a second even when no client is active. That gives the log its chance to `fsync` under the `everysec` policy, which chapter 7 explains.
