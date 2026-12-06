# Chapter 10: Testing the Store

The tests come in two layers. Unit tests drive the parts that have no sockets (buffers, hash table, parser, log, commands) directly. One integration test runs the real server and talks to it over TCP, across several restarts on the same log file.

```bash
make test                 # every tests/test_*.c
make test-one T=resp      # one of them
make integration-test     # the real server
make sanitize             # all of it under AddressSanitizer and UBSan
make valgrind             # all of it, the server included, under valgrind
```

## Unit tests

Each `tests/test_*.c` is its own program, linked against everything in `src/` except `main.c`. They use `CHECK` from `tests/check.h` instead of `assert`, because `assert` disappears when `NDEBUG` is defined, and with it any call inside it, such as `CHECK(table_set(...))`.

| Test | What it pins down |
| :--- | :--- |
| `test_buffer.c` | growth keeps every byte, consume from the front, the overflow check |
| `test_hashtable.c` | replace and delete, keys that differ only after a NUL, growth to 100,000 keys, FNV-1a test vectors |
| `test_resp.c` | arrays, inline commands, every prefix of a command is incomplete, binary bulk strings, each kind of malformed input, the reply writers, and that what `resp_command` writes the parser reads back |
| `test_aof.c` | append then replay, reopening appends instead of truncating, a torn tail is cut off and reported, damage in the middle is an error and the file is left alone, compaction shrinks the log and later appends reach the new file |
| `test_commands.c` | every command's reply and error, which commands reach the log (8 of the 11 sent), and that replaying the log into an empty store gives the same data, before and after `COMPACT` |

The "every prefix" test in `test_resp.c` is worth singling out, because it covers both the network and recovery at once:

```c
for (size_t i = 0; i < len; i++) {
    CHECK(resp_parse_command(text, i, &cmd) == RESP_INCOMPLETE);
}
CHECK(resp_parse_command(text, len, &cmd) == RESP_OK);
```

Any prefix of a command is what a socket can deliver in one `read`, and it is also what a crash can leave at the end of the log. If the parser ever called a prefix `RESP_ERROR`, a client sending slowly would be disconnected, and a torn log would stop the server from starting.

## The integration test

`tests/integration.sh` starts the server on a fresh port with a temporary log file and runs `tests/integration.py` against it, five times in a row on the same file:

```text
live       protocol, commands, pipelining, backpressure, concurrency, COMPACT
restart    every key written in "live" is back, with the right value
torn       a half-written SET appended to the file is cut off and reported
final      a write made after the cut survived another restart
damage     a file that is not RESP stops the server from starting
```

The Python script speaks RESP over raw sockets rather than through a client library, so it can send exactly the bytes it wants: a command one byte at a time, a 3 MiB value in slow pieces, a half-finished command followed by another client's `PING`, a bulk length of 999,999,999, and pipelines too large to answer at once.

Each phase ends by sending `SIGINT` and requiring the server to print `Shutting down` and exit with status 0. That checks the signal handler and that `aof_close` runs.

Under `make valgrind`, the script runs the server under valgrind, so the whole protocol, every restart, and the recovery path are checked for memory errors and leaks too. CI runs all of it with gcc and clang, under the sanitizers, under valgrind, and inside the repository's Docker image.

## What the tests do not cover

The tests simulate a torn write by appending bytes. They do not cut the power, so they cannot show that `fsync` really reached the disk; that depends on the disk and file system telling the truth. Testing that layer takes tools such as the kernel's [dm-flakey](https://docs.kernel.org/admin-guide/device-mapper/dm-flakey.html) target, which is beyond this guide.
