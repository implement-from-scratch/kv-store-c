# Chapter 05: Commands

`src/commands.c` decides what each command does. It sits between the parser and the hash table and is the one place that knows the order in which a write must happen.

```c
bool command_execute(store_t *store, const resp_command_t *cmd, buffer_t *out);
```

It takes a parsed command, changes the store, and appends the reply to `out`. It returns `false` only for `QUIT`, to tell the event loop to close the connection after sending the reply.

## A table of commands

```c
static const spec_t SPECS[] = {
    {"PING", 1, 2},
    {"ECHO", 2, 2},
    {"SET", 3, 3},
    {"GET", 2, 2},
    {"DEL", 2, -1},
    {"EXISTS", 2, -1},
    {"INCR", 2, 2},
    {"DBSIZE", 1, 1},
    {"FLUSHALL", 1, 1},
    {"COMPACT", 1, 1},
    {"QUIT", 1, 1},
};
```

Each entry gives the smallest and largest argument count, counting the command name (`-1` means no limit). `command_execute` looks the name up, compares it case-insensitively (`set` and `SET` are the same command), and checks the count before calling the command. So each command's code can index `argv[1]` and `argv[2]` without checking that they exist. A wrong count gets the same error Redis gives:

```text
-ERR wrong number of arguments for 'GET' command
```

## Log, then change, then reply

Every command that changes data follows the same order:

```c
static void cmd_set(store_t *store, const resp_command_t *cmd, buffer_t *out)
{
    if (!log_command(store, cmd, out)) {
        return;
    }
    if (!table_set(&store->table,
                   cmd->argv[1].ptr,
                   cmd->argv[1].len,
                   cmd->argv[2].ptr,
                   cmd->argv[2].len)) {
        error_reply(out, "ERR out of memory");
        return;
    }
    if (out) {
        resp_simple(out, "OK");
    }
}
```

1. **Log.** Append the command to the append-only file. If that fails (the disk is full), reply with an error and change nothing.
2. **Change** the hash table.
3. **Reply.**

The order is the point. Once a client has read `+OK`, it may tell someone else the write happened. If the server replied first and crashed before logging, the write would be gone after the restart, even though the client was told it succeeded. Logging first means the worst a crash can do is lose a write the client was never told about. (How durable "logged" is depends on the fsync policy; see chapter 7.)

## Only real changes reach the log

The log should contain exactly what is needed to rebuild the data, so three kinds of command stay out of it:

- **Reads.** `GET`, `EXISTS`, `DBSIZE`, `PING`, and `ECHO` change nothing and are never logged.
- **Failed writes.** `INCR` on a value that is not an integer must fail without leaving a trace. So `cmd_incr` checks the value before logging:

  ```c
  if (e && !parse_int64(e->value, e->value_len, &value)) {
      error_reply(out, "ERR value is not an integer or out of range");
      return;
  }
  if (value == LLONG_MAX) {
      error_reply(out, "ERR increment or decrement would overflow");
      return;
  }
  if (!log_command(store, cmd, out)) {
      return;
  }
  ```

  If it logged first, the replay would find an `INCR` it cannot apply.
- **Writes with no effect.** A `DEL` of keys that do not exist is a no-op. `cmd_del` counts the keys that are present first and logs only if there is at least one.

`parse_int64` is strict on purpose. It accepts what Redis accepts (an optional `-`, digits, nothing else, and a value that fits in 64 bits) and refuses `" 5"`, `"+5"`, and `"5x"`, which `strtoll` alone would accept or partly accept.

## The same code replays the log

Replaying the log (chapter 8) has to produce exactly the state the live commands produced. The simplest way to guarantee that is to run the same code. During replay, `command_execute` is called with `out == NULL`:

```c
bool command_replay(const resp_command_t *cmd, void *store)
{
    store_t *s = store;
    aof_t *aof = s->aof;
    s->aof = NULL; /* replayed commands must not be appended to the log again */
    command_execute(s, cmd, NULL);
    s->aof = aof;
    return true;
}
```

`aof == NULL` makes `log_command` do nothing, and `out == NULL` makes each command skip its reply. Read-only commands never appear in the log, so replay skips them before they would need `out`.

## COMPACT and QUIT

`COMPACT` asks the log to rewrite itself (chapter 9). `QUIT` replies `+OK` and returns `false`; the event loop sends the reply and then closes the connection.
