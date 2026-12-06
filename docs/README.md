# kv-store-c Documentation

This guide builds an in-memory key-value server that speaks the Redis protocol and keeps its data across restarts with an append-only log. It reuses the event loop from [tcp-server-c](https://github.com/implement-from-scratch/tcp-server-c). Read the chapters in order; each one explains one part of the code and names the file it lives in.

## Part 1: Holding the Data

1. [What We Are Building](./01_what_we_are_building.md): the commands, how the code is laid out, and what is left out.
2. [Byte Buffers](./02_byte_buffers.md): growable buffers, doubling, and checked size arithmetic (`src/buffer.c`).
3. [The Hash Table](./03_the_hash_table.md): FNV-1a, chaining, power-of-two buckets, and growing (`src/hashtable.c`).

## Part 2: Talking to Clients

4. [The RESP Protocol](./04_the_resp_protocol.md): bulk strings, a parser that may get half a command, and limits (`src/resp.c`).
5. [Commands](./05_commands.md): the command table, and why a write is logged before the reply (`src/commands.c`).
6. [The Event Loop](./06_the_event_loop.md): pipelining, backpressure, and closing connections (`src/server.c`).

## Part 3: Surviving a Crash

7. [The Append-Only File](./07_the_append_only_file.md): appending commands, and the three fsync policies (`src/aof.c`).
8. [Replay and Recovery](./08_replay_and_recovery.md): rebuilding the data at startup, cutting off a torn write, and refusing a damaged file (`src/aof.c`, `src/main.c`).
9. [Compaction](./09_compaction.md): rewriting the log safely with a temporary file, `fsync`, and `rename` (`src/aof.c`).

## Part 4: Proving It Works

10. [Testing the Store](./10_testing_the_store.md): unit tests and a multi-restart integration test (`tests/`).
