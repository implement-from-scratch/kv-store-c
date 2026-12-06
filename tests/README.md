# Tests

- `test_*.c`: unit tests. Each file is a standalone program linked against
  everything in `src/` except `main.c`. They use `CHECK` from `check.h`, which
  evaluates its condition even when `NDEBUG` is set.
  - `test_buffer.c`: the growable byte buffer.
  - `test_hashtable.c`: insert, replace, delete, binary keys, growth to 100,000
    keys, and the FNV-1a test vectors.
  - `test_resp.c`: RESP arrays and inline commands, every incomplete prefix,
    binary bulk strings, malformed input, and the reply writers.
  - `test_aof.c`: append and replay, a torn last command, a damaged file, and
    compaction.
  - `test_commands.c`: every command's reply, which commands reach the log,
    and replaying the log into a fresh store.
- `integration.sh` and `integration.py`: run the real server several times on
  one append-only file. The Python script talks RESP over raw sockets:
  pipelining, single-byte writes, a 3 MiB value, backpressure with 26 MB of
  pipelined replies, concurrent clients, protocol errors, `COMPACT`, and then
  restarts that must find the data again, including after a half-written
  command is appended to the file. The shell script takes the server path and,
  optionally, a command to run it under (for example valgrind, which
  `make valgrind` passes).

```bash
make test                 # all unit tests
make test-one T=aof       # only tests/test_aof.c
make integration-test     # tests/integration.sh
```
