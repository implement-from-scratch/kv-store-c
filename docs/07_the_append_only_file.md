# Chapter 07: The Append-Only File

Everything so far lives in memory and is gone when the process exits. The **append-only file** (AOF) fixes that with the simplest durable structure there is: a log. Each command that changes data is appended to the end of a file, in the same RESP format clients send. Nothing in the file is ever changed in place.

```text
data.aof
*3\r\n$3\r\nSET\r\n$8\r\ngreeting\r\n$5\r\nhello\r\n
*2\r\n$4\r\nINCR\r\n$6\r\nvisits\r\n
*2\r\n$4\r\nINCR\r\n$6\r\nvisits\r\n
*2\r\n$3\r\nDEL\r\n$8\r\ngreeting\r\n
```

To get the data back, start from an empty table and run the file from the top (chapter 8). After these four commands, `visits` is `2` and `greeting` is gone.

A log only ever appends, which disks and file systems do quickly and safely: a crash can damage only the last few bytes, never data written earlier. A file that holds the current value of every key would have to be rewritten in place on every change, and a crash in the middle of an overwrite could leave a mix of old and new bytes.

## Appending

```c
bool aof_append(aof_t *aof, size_t argc, const resp_arg_t *argv)
{
    buffer_t line;
    buffer_init(&line);
    /* One write() per command, with O_APPEND, so a command is never split
     * across two writes unless the disk fills up mid-write. */
    bool ok = resp_command(&line, argc, argv) && write_all(aof->fd, line.data, line.len);
    buffer_free(&line);
    ...
}
```

The whole command is built in memory and written with one `write` call on a file opened with `O_APPEND`. So the command arrives in the file whole, or (if the disk fills or the machine dies partway) as a prefix of itself at the very end. A command is never interleaved with another. Chapter 8 shows how replay deals with that prefix.

`write_all` loops because `write` may write fewer bytes than asked and return early on a signal (`EINTR`).

## Where "written" really is

When `write` returns, the bytes are in the kernel's page cache, not on the disk. If the server process crashes, the kernel still writes them out, so they are safe. If the machine loses power, whatever the kernel had not yet written is lost.

`fsync(fd)` waits until the file's data has reached the disk. It is also slow: a few milliseconds on many disks, which is far longer than everything else a `SET` costs. So the server lets you choose how often to pay for it:

```c
typedef enum {
    FSYNC_ALWAYS,   /* fsync after every write: survives a power cut, slowest */
    FSYNC_EVERYSEC, /* fsync once a second: loses at most a second of writes */
    FSYNC_NO        /* leave it to the kernel: survives a crash of this process only */
} fsync_policy_t;
```

| `-s` | A process crash loses | A power cut loses | Cost per write |
| :--- | :--- | :--- | :--- |
| `always` | nothing | nothing | one `fsync` |
| `everysec` (default) | nothing | up to about one second of writes | none (one `fsync` a second) |
| `no` | nothing | whatever the kernel had not flushed, often up to 30 seconds | none |

These are the same three choices Redis offers, with the same default. `always` is the only one where `+OK` means "on disk". The others trade a bounded window of loss for speed.

## The everysec timer

```c
void aof_tick(aof_t *aof, time_t now)
{
    if (aof->policy == FSYNC_EVERYSEC && aof->dirty && now != aof->last_fsync) {
        if (fsync(aof->fd) == 0) {
            aof->dirty = false;
        }
        aof->last_fsync = now;
    }
}
```

The event loop calls this after every wakeup, and at least once a second (chapter 6). `dirty` records whether anything was written since the last `fsync`, so an idle server does not call it at all.

Redis runs this `fsync` on a background thread, so a slow disk never pauses the event loop. Here it runs on the loop's thread. That is simpler, and with a fast disk the pause is short, but under a slow disk every client waits for the `fsync` once a second.

## When the write fails

If `aof_append` fails (disk full, I/O error), `log_command` replies with an error and the command does not change the table (chapter 5). The data in memory and the data in the log stay the same. A store that kept accepting writes it could not log would lose them silently at the next restart.

## Shutdown

`aof_close` calls `fsync` once more before closing, so a clean shutdown with Ctrl-C loses nothing under any policy.
