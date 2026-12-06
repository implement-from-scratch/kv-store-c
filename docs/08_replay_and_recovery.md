# Chapter 08: Replay and Recovery

When the server starts, `main.c` rebuilds the data from the log before it accepts a single client:

```c
aof_replay_stats_t stats;
if (aof_replay(path, command_replay, &store, &stats) != 0) {
    fprintf(stderr, "cannot load %s: the file is unreadable or corrupt\n", path);
    ...
    return EXIT_FAILURE;
}
if (stats.truncated_bytes > 0) {
    printf("Removed an incomplete command (%zu bytes) from the end of %s\n", ...);
}
printf("Loaded %zu commands from %s (%zu keys)\n", stats.commands, path, store.table.count);
```

Only after that does it open the log for appending and start the event loop. A client must never see a half-loaded store.

## Replaying

```c
int aof_replay(const char *path, aof_apply_fn apply, void *arg, aof_replay_stats_t *stats);
```

`aof_replay` reads the whole file into a buffer and runs the RESP parser from chapter 4 over it, calling `apply` for each command. `apply` is `command_replay` from chapter 5, which runs the command with no reply and no logging. Reading the whole file at once is a simplification: a store whose data fits in memory has a log that, after compaction, is about the same size. A production store would read in chunks.

A missing file is not an error. It is an empty log, which is what a first start looks like.

## Three kinds of file

The parser's three answers map onto three states the file can be in.

**Every command parses (`RESP_OK` to the end).** The normal case.

**The last command is incomplete (`RESP_INCOMPLETE`).** The process or machine died during the `write` of the last command, so only its first bytes reached the file:

```text
... *2\r\n$4\r\nINCR\r\n$6\r\nvisits\r\n *3\r\n$3\r\nSET\r\n$4\r\ntorn\r\n$5\r\nhal
                                         ^ the last write, cut short
```

Everything before it is intact, because appends never touch earlier bytes. And the cut-off command was never acknowledged: the reply is sent only after the write returns (chapter 5). So no client was told it succeeded, and dropping it loses nothing anyone was promised. Replay cuts it off the file:

```c
if (status == RESP_INCOMPLETE) {
    /* A crash in the middle of an append leaves a partial command at
     * the end. Everything before it is intact, so cut it off. */
    stats->truncated_bytes = data.len - pos;
    if (ftruncate(fd, (off_t)pos) != 0 || fsync(fd) != 0) {
        result = -1;
    }
    break;
}
```

The cut is necessary, not tidiness. If the partial command stayed, the next append would land right after it, and the parser would read the partial command's missing bytes out of the new command: `hal` followed by `*2\r\n...`. The file would be corrupt from that point on.

**Something before the end does not parse (`RESP_ERROR`), or is not an array.** That is not what a crash looks like. A crash damages only the tail, and the parser would have reported `RESP_INCOMPLETE`. Damage in the middle means a disk error, a bad copy, or someone editing the file. The server refuses to start:

```c
if (status == RESP_ERROR || data.data[pos] != '*') {
    result = -1;
    break;
}
```

Starting anyway would load the data up to the damage and silently drop the rest, and the next `COMPACT` would make that loss permanent. Refusing to start leaves the file untouched for a person to inspect. The server writes only RESP arrays, so an inline command in the file is damage too, even though the parser would accept it from a client.

## Why one parser for both

The log is read by the same `resp_parse_command` that reads client input. That means the parser's tests (every prefix is incomplete, binary data is safe, malformed input is an error) are also tests of recovery. It also means the incomplete-tail rule needs no special detection: an incomplete command at the end of a file is exactly what the parser already reports for an incomplete command at the end of a socket buffer.

## Testing a crash without crashing

The integration test simulates the torn write directly. Between two server runs it appends the first 30 bytes of a `SET`:

```sh
printf '*3\r\n$3\r\nSET\r\n$4\r\ntorn\r\n$5\r\nhal' >> "$AOF"
```

Then it starts the server and checks that the server reported removing 30 bytes, that `torn` does not exist, that every earlier key is still there, and, after one more restart, that writes made after the cut survived too. A last run writes text that is not RESP into the file and checks that the server refuses to start.
