# Chapter 01: What We Are Building

`kv_server` is a key-value store you talk to over TCP. It keeps every key in memory, speaks the same wire protocol as Redis, and writes every change to a file so that the data is still there after a restart or a crash.

```bash
make build
./kv_server -p 6379 -f data.aof
```

In another terminal, any Redis client works, and so does plain `nc`, because the server also accepts commands typed as text:

```text
$ nc localhost 6379
SET greeting hello
+OK
GET greeting
$5
hello
INCR visits
:1
```

Stop the server with Ctrl-C, start it again, and `GET greeting` still answers `hello`. The server read `data.aof` when it started and replayed every write in it.

## The commands

| Command | Effect | Reply |
| :--- | :--- | :--- |
| `PING [message]` | nothing | `PONG`, or the message |
| `ECHO message` | nothing | the message |
| `SET key value` | stores the value | `OK` |
| `GET key` | nothing | the value, or null |
| `DEL key [key ...]` | removes keys | how many were removed |
| `EXISTS key [key ...]` | nothing | how many exist |
| `INCR key` | adds 1 to an integer value (a missing key counts as 0) | the new value |
| `DBSIZE` | nothing | the number of keys |
| `FLUSHALL` | removes every key | `OK` |
| `COMPACT` | rewrites the log to hold only the current data | `OK` |
| `QUIT` | closes the connection after the reply | `OK` |

Keys and values are byte strings. They may contain spaces, newlines, or NUL bytes. Nothing in the server treats them as C strings.

## The three questions the guide answers

1. **How is the data held in memory?** A hash table maps keys to values (chapters 2 and 3).
2. **How do clients talk to it?** The RESP protocol, a command table, and one event loop that serves every client (chapters 4 to 6).
3. **How does the data survive a crash?** An append-only file: each change is written to disk before the client hears that it succeeded, replayed at startup, and compacted when it grows (chapters 7 to 9).

Chapter 10 covers the tests.

## How the code is laid out

Only `server.c` touches sockets. Everything else works on bytes in memory, so the unit tests can drive it directly.

```text
              +------------------+
  clients --> | server.c         |  epoll loop: read, parse, run, write
              +------------------+
                |            |
                v            v
     +-------------+   +----------------+     +-----------------+
     | resp.c      |   | commands.c     | --> | hashtable.c     |
     | bytes to    |   | one function   |     | keys to values  |
     | commands    |   | per command    |     +-----------------+
     +-------------+   +----------------+
                               |
                               v
                       +----------------+
                       | aof.c          | --> data.aof on disk
                       | log, replay,   |
                       | compaction     |
                       +----------------+
```

| File | Responsibility | Chapter |
| :--- | :--- | :--- |
| `src/buffer.c` | growable byte buffers for input, output, and the log | 2 |
| `src/hashtable.c` | the hash table | 3 |
| `src/resp.c` | parsing commands and writing replies | 4 |
| `src/commands.c` | what each command does | 5 |
| `src/server.c` | connections, pipelining, backpressure | 6 |
| `src/aof.c` | the append-only file | 7 to 9 |
| `src/socket_ops.c` | the listening socket (from [tcp-server-c](https://github.com/implement-from-scratch/tcp-server-c)) | 6 |
| `src/main.c` | options, startup replay, signals | 8 |

## Options

```text
./kv_server [-p port] [-f file] [-s always|everysec|no] [-n]
  -p  port to listen on (default 6379)
  -f  append-only file (default appendonly.aof)
  -s  when to fsync the file (default everysec)
  -n  no persistence: keep data in memory only
```

The `-s` choice is a trade between speed and how much a power cut can lose. Chapter 7 explains it.

## What it leaves out

There is one data type (strings), no expiry, no replication, no transactions, and no authentication. The server runs on one thread. Those are the parts of a real store that are large but not hard to understand once the core is clear, and the core is what this guide is about.
