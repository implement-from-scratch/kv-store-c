# Chapter 09: Compaction

A log only grows. Set one counter a million times and the log holds a million commands, though the data is one key. Startup replays all of them. `COMPACT` replaces the log with the shortest log that produces the same data: one `SET` per key.

```text
before (1,000,301 commands)          after (2 commands)
SET hot 0                            SET hot 999999
SET hot 1                            SET name ada
...
SET hot 999999
SET name ada
SET tmp x
DEL tmp
```

Redis calls this `BGREWRITEAOF` and runs it automatically when the log has grown past a size. Here it is a command, so you can watch it happen.

## The danger: replacing a file

The obvious method is to truncate the log and write the new contents into it. A crash in the middle of that leaves a log with half the keys, and the server would load it without complaint. The old log is gone and the new one is not finished.

The fix is a pattern used by editors, package managers, and databases alike: write a new file beside the old one, make sure it is on disk, then swap it in with `rename`.

```c
int aof_rewrite(aof_t *aof, const table_t *table)
{
    char tmp[4096 + 8];
    snprintf(tmp, sizeof(tmp), "%s.tmp", aof->path);
    rewrite_state_t state = {.fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644), .ok = true};
    ...
    table_foreach(table, write_set, &state);
    ...
    /* The new log must be on disk before it replaces the old one. */
    if (!state.ok || fsync(state.fd) != 0) {
        close(state.fd);
        unlink(tmp);
        return -1;
    }
    close(state.fd);

    /* rename() replaces the old file atomically: anyone opening the path
     * sees either the old log or the new one. */
    if (rename(tmp, aof->path) != 0) {
        unlink(tmp);
        return -1;
    }
    fsync_dir_of(aof->path);
    ...
}
```

Step by step, and what a crash at each point leaves behind:

| Step | A crash here leaves |
| :--- | :--- |
| 1. Write `data.aof.tmp`, one `SET` per key | the old log, intact (plus a stray `.tmp`) |
| 2. `fsync` the temporary file | the old log |
| 3. `rename` it over `data.aof` | the old log or the new one, whole |
| 4. `fsync` the directory | the new log, whole |

**`rename` is atomic.** POSIX requires that anyone opening the path after a `rename` gets the new file, and before it the old one, never a mix. So at no moment does `data.aof` name a half-written file.

**Step 2 must come before step 3.** Without the `fsync`, the file system may record the rename before it writes the new file's data. After a power cut, `data.aof` could then name the new file with nothing in it. The `fsync` forces the data to disk first.

**Step 4 makes the rename itself durable.** A rename changes the directory, and the directory is a file of its own on disk. Until the directory is synced, a power cut can undo the rename and bring the old log back. That is safe (it is still a complete log), but syncing the directory means a successful `COMPACT` stays done.

## Writing it quickly

`write_set` turns each entry into a `SET` with `resp_command` and collects them in a buffer, writing in pieces of about a megabyte. One `write` call per key would mean a million system calls for a million keys.

## After the rename

The server's descriptor still points at the old file. `rename` removed its name, but an open file lives on until its last descriptor is closed. Appending to it would write into a file no one can reach. So `aof_rewrite` closes the descriptor and opens the path again, which is now the new log:

```c
close(aof->fd);
aof->fd = open(aof->path, O_WRONLY | O_APPEND, 0644);
```

The test writes after `COMPACT` and restarts, which would catch writes going to the old file.

## What this simple version gives up

The rewrite runs inside the event loop, so the server answers no one until it finishes. Writing a million keys takes a noticeable fraction of a second. Redis rewrites in a child process created with `fork`. The child gets a copy-on-write snapshot of memory, writes the new log from it, and the parent keeps serving clients and buffers the writes that happen meanwhile, then appends them to the new log before the swap. That is the natural next step once the blocking version is understood.

## A stray temporary file

If the server crashes during step 1 or 2, `data.aof.tmp` is left behind. It is never read, and the next `COMPACT` truncates it with `O_TRUNC` before writing. The log itself is never at risk.
