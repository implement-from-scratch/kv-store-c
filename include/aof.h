#ifndef AOF_H
#define AOF_H

#include "hashtable.h"
#include "resp.h"

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

/*
 * The append-only file: every command that changes data is appended, in
 * RESP, before the client is told it succeeded. Replaying the file from the
 * start rebuilds the data after a restart.
 */

typedef enum {
    FSYNC_ALWAYS,   /* fsync after every write: survives a power cut, slowest */
    FSYNC_EVERYSEC, /* fsync once a second: loses at most a second of writes */
    FSYNC_NO        /* leave it to the kernel: survives a crash of this process only */
} fsync_policy_t;

typedef struct {
    int fd;
    char path[4096];
    fsync_policy_t policy;
    bool dirty; /* written since the last fsync */
    time_t last_fsync;
} aof_t;

/* Called for each command found while replaying. Returns false to stop. */
typedef bool (*aof_apply_fn)(const resp_command_t *cmd, void *arg);

typedef struct {
    size_t commands;        /* commands replayed */
    size_t truncated_bytes; /* bytes of an incomplete last command, removed */
} aof_replay_stats_t;

/*
 * Replays path, calling apply for each command. A missing file is an empty
 * log. An incomplete command at the very end (a write cut short by a crash)
 * is cut off the file and reported in stats. Returns 0, or -1 if the file
 * cannot be read or is corrupt before its end.
 */
int aof_replay(const char *path, aof_apply_fn apply, void *arg, aof_replay_stats_t *stats);

/* Opens path for appending, creating it if needed. Returns 0 or -1. */
int aof_open(aof_t *aof, const char *path, fsync_policy_t policy);

/* Appends one command. With FSYNC_ALWAYS, it is on disk when this returns.
 * Returns false if the write failed. */
bool aof_append(aof_t *aof, size_t argc, const resp_arg_t *argv);

/* Called about once a second: fsyncs if the policy is FSYNC_EVERYSEC. */
void aof_tick(aof_t *aof, time_t now);

/*
 * Compacts the log: writes one SET per key in table to a temporary file,
 * fsyncs it, and renames it over the log, so a crash at any moment leaves
 * either the old log or the new one, never a mix. Returns 0 or -1.
 */
int aof_rewrite(aof_t *aof, const table_t *table);

/* Flushes to disk and closes. */
void aof_close(aof_t *aof);

#endif /* AOF_H */
