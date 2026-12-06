# Source Code

`main.c` holds `main`; every other file here is linked into the unit tests as well.

| File | What it does |
| :--- | :--- |
| `buffer.c` | growable byte buffer (append at the end, consume from the front) |
| `hashtable.c` | chained hash table from byte strings to byte strings, FNV-1a |
| `resp.c` | RESP2 command parser (arrays and inline) and reply writers |
| `commands.c` | the command table; logs each write before replying |
| `aof.c` | append-only file: append, fsync policies, replay, compaction |
| `server.c` | epoll event loop: pipelining, backpressure, closing |
| `socket_ops.c` | listening socket and non-blocking mode |
| `main.c` | options, replay at startup, signals |
