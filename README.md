# Key-Value Store in C

An in-memory key-value server built from scratch on Linux `epoll`: it speaks the Redis protocol (RESP2), stores keys in its own hash table, and writes every change to an append-only log so the data survives restarts and crashes. It continues where [tcp-server-c](https://github.com/implement-from-scratch/tcp-server-c) stops. It is an educational implementation, not meant for production use.

## Architecture Overview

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

- **`src/resp.c`**: parses one command from a byte buffer (RESP arrays or inline text). Pure function: returns incomplete, a command, or a protocol error. Binary-safe, with limits on argument count and size.
- **`src/hashtable.c`**: chained hash table with FNV-1a hashing, power-of-two buckets, and doubling at load factor 1.
- **`src/commands.c`**: `PING`, `ECHO`, `SET`, `GET`, `DEL`, `EXISTS`, `INCR`, `DBSIZE`, `FLUSHALL`, `COMPACT`, `QUIT`. Every write is logged before it is applied and replied to.
- **`src/aof.c`**: the append-only file, three fsync policies, replay at startup (cutting off a command torn by a crash), and compaction through a temporary file and an atomic `rename`.
- **`src/server.c`**: one thread, non-blocking sockets, edge-triggered `epoll`; pipelining and output backpressure.
- **`src/main.c`**: options, replay, signals.

## Memory Layout

The store is one hash table. Each entry is a single allocation holding the struct and the key bytes, with the value in a second allocation so that `SET` can replace it:

```text
table_t
+-----------+
| buckets   | ---> entry_t *[nbuckets]   (nbuckets a power of two)
| nbuckets  |      +-----+
| count     |      | [0] | ---> NULL
+-----------+      | [1] | ---> entry_t ------------------------> entry_t ---> NULL
                   | [2] | ---> NULL      +--------------------+
                   | ... |                | next               |  8 bytes
                   +-----+                | hash   (cached)    |  8
                                          | key_len            |  8
                                          | value_len          |  8
                                          | value  ----------------> "hello\0"  (value_len
                                          | key[]  "greeting"  |      bytes + 1 for INCR)
                                          +--------------------+
                                           one malloc: 40 + key_len bytes
```

Each client owns two growable buffers. Parsed arguments are pointers into the input buffer, not copies, so commands run before their bytes are consumed:

```text
client_t
+----------+
| fd       |
| in       | ---> [ SET a 1 | GET a | *2\r\n$3\r\nGE ]      at most ~8 MiB
|          |        ^ argv[i].ptr points here   ^ incomplete, waits
| out      | ---> [ +OK\r\n $1\r\n1\r\n | :5\r\n ]          parsing stops past 1 MiB
| out_pos  | -----------------------^  sent up to here
| quit     |
+----------+
```

## How it Works

1. **Start**: replay the append-only file into the table. Cut off an incomplete last command; refuse to start on a damaged file.
2. **Accept**: new connections are made non-blocking and registered with `epoll` (edge-triggered).
3. **Read**: read until `EAGAIN` into the client's input buffer.
4. **Parse and run**: run every complete command in order (pipelining), until a megabyte of replies is waiting (backpressure).
5. **Log**: each write is appended to the log before the table changes and before the reply.
6. **Write**: send replies; on a full socket, wait for `EPOLLOUT` and resume.
7. **Tick**: at least once a second, `fsync` the log under the `everysec` policy.

## Building and Testing

Linux only (`epoll`). Requires a C11 compiler, `make`, and Python 3 for the integration test.

```bash
make build                     # ./kv_server
./kv_server -p 6379 -f data.aof -s everysec
redis-cli -p 6379 SET greeting hello    # or: nc localhost 6379
make test                      # unit tests (buffer, hash table, RESP, log, commands)
make test-one T=aof            # one unit test
make integration-test          # the real server, across restarts on one log
make check                     # format-check, cppcheck, unit and integration tests
make sanitize                  # everything under ASan and UBSan
make valgrind                  # everything, with the server under valgrind
make docker-check              # check and sanitize inside the Dockerfile's image
```

Formatting uses clang-format 18.1.8 (`pipx install clang-format==18.1.8`), the version CI pins.

## Documentation

The guide in [docs/](docs/README.md) explains the code chapter by chapter:

1. [What We Are Building](docs/01_what_we_are_building.md)
2. [Byte Buffers](docs/02_byte_buffers.md)
3. [The Hash Table](docs/03_the_hash_table.md)
4. [The RESP Protocol](docs/04_the_resp_protocol.md)
5. [Commands](docs/05_commands.md)
6. [The Event Loop](docs/06_the_event_loop.md)
7. [The Append-Only File](docs/07_the_append_only_file.md)
8. [Replay and Recovery](docs/08_replay_and_recovery.md)
9. [Compaction](docs/09_compaction.md)
10. [Testing the Store](docs/10_testing_the_store.md)

## Limitations

Strings only: no lists, hashes, or expiry. No replication, transactions, or authentication. FNV-1a is not resistant to deliberately colliding keys. Table growth and `COMPACT` run on the event loop thread and pause other clients while they work.

## License

MIT. See [LICENSE](LICENSE).
