#include "aof.h"

#include "buffer.h"

#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* write() may write less than asked; keep going until everything is out. */
static bool write_all(int fd, const char *data, size_t len)
{
    while (len > 0) {
        ssize_t n = write(fd, data, len);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        data += n;
        len -= (size_t)n;
    }
    return true;
}

int aof_replay(const char *path, aof_apply_fn apply, void *arg, aof_replay_stats_t *stats)
{
    stats->commands = 0;
    stats->truncated_bytes = 0;

    int fd = open(path, O_RDWR);
    if (fd < 0) {
        return errno == ENOENT ? 0 : -1; /* no log yet: nothing to replay */
    }

    /* Read the whole file. A teaching store keeps it simple: the log of a
     * store that fits in memory fits in memory too. */
    buffer_t data;
    buffer_init(&data);
    char chunk[65536];
    for (;;) {
        ssize_t n = read(fd, chunk, sizeof(chunk));
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 || (n > 0 && !buffer_append(&data, chunk, (size_t)n))) {
            buffer_free(&data);
            close(fd);
            return -1;
        }
        if (n == 0) {
            break;
        }
    }

    /* The command struct is large; keep it off the stack. */
    resp_command_t *cmd = malloc(sizeof(*cmd));
    if (cmd == NULL) {
        buffer_free(&data);
        close(fd);
        return -1;
    }
    int result = 0;
    size_t pos = 0;
    while (pos < data.len) {
        resp_status_t status = resp_parse_command(data.data + pos, data.len - pos, cmd);
        if (status == RESP_INCOMPLETE) {
            /* A crash in the middle of an append leaves a partial command at
             * the end. Everything before it is intact, so cut it off. */
            stats->truncated_bytes = data.len - pos;
            if (ftruncate(fd, (off_t)pos) != 0 || fsync(fd) != 0) {
                result = -1;
            }
            break;
        }
        /* The log only ever contains RESP arrays; anything else, or an error
         * before the end of the file, means the file is damaged. */
        if (status == RESP_ERROR || data.data[pos] != '*') {
            result = -1;
            break;
        }
        if (cmd->argc > 0) {
            if (!apply(cmd, arg)) {
                result = -1;
                break;
            }
            stats->commands++;
        }
        pos += cmd->consumed;
    }

    free(cmd);
    buffer_free(&data);
    close(fd);
    return result;
}

int aof_open(aof_t *aof, const char *path, fsync_policy_t policy)
{
    if (snprintf(aof->path, sizeof(aof->path), "%s", path) >= (int)sizeof(aof->path)) {
        return -1;
    }
    aof->fd = open(path, O_WRONLY | O_APPEND | O_CREAT, 0644);
    aof->policy = policy;
    aof->dirty = false;
    aof->last_fsync = time(NULL);
    return aof->fd < 0 ? -1 : 0;
}

bool aof_append(aof_t *aof, size_t argc, const resp_arg_t *argv)
{
    buffer_t line;
    buffer_init(&line);
    /* One write() per command, with O_APPEND, so a command is never split
     * across two writes unless the disk fills up mid-write. */
    bool ok = resp_command(&line, argc, argv) && write_all(aof->fd, line.data, line.len);
    buffer_free(&line);
    if (!ok) {
        return false;
    }
    aof->dirty = true;
    if (aof->policy == FSYNC_ALWAYS) {
        if (fsync(aof->fd) != 0) {
            return false;
        }
        aof->dirty = false;
    }
    return true;
}

void aof_tick(aof_t *aof, time_t now)
{
    if (aof->policy == FSYNC_EVERYSEC && aof->dirty && now != aof->last_fsync) {
        if (fsync(aof->fd) == 0) {
            aof->dirty = false;
        }
        aof->last_fsync = now;
    }
}

typedef struct {
    int fd;
    buffer_t pending;
    bool ok;
} rewrite_state_t;

static bool write_set(const entry_t *e, void *arg)
{
    rewrite_state_t *state = arg;
    resp_arg_t argv[3] = {
        {"SET", 3},
        {e->key, e->key_len},
        {e->value, e->value_len},
    };
    /* Batch commands in memory and write them in large pieces. */
    if (!resp_command(&state->pending, 3, argv)) {
        state->ok = false;
        return false;
    }
    if (state->pending.len >= 1 << 20) {
        state->ok = write_all(state->fd, state->pending.data, state->pending.len);
        state->pending.len = 0;
    }
    return state->ok;
}

/* fsync the directory, so that a rename inside it is durable too. */
static int fsync_dir_of(const char *path)
{
    char copy[4096];
    snprintf(copy, sizeof(copy), "%s", path);
    int dfd = open(dirname(copy), O_RDONLY);
    if (dfd < 0) {
        return -1;
    }
    int r = fsync(dfd);
    close(dfd);
    return r;
}

int aof_rewrite(aof_t *aof, const table_t *table)
{
    char tmp[4096 + 8];
    snprintf(tmp, sizeof(tmp), "%s.tmp", aof->path);
    rewrite_state_t state = {.fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644), .ok = true};
    if (state.fd < 0) {
        return -1;
    }
    buffer_init(&state.pending);
    table_foreach(table, write_set, &state);
    if (state.ok && state.pending.len > 0) {
        state.ok = write_all(state.fd, state.pending.data, state.pending.len);
    }
    buffer_free(&state.pending);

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

    /* Our descriptor still points at the old, now unlinked, file. */
    close(aof->fd);
    aof->fd = open(aof->path, O_WRONLY | O_APPEND, 0644);
    aof->dirty = false;
    return aof->fd < 0 ? -1 : 0;
}

void aof_close(aof_t *aof)
{
    if (aof->fd >= 0) {
        fsync(aof->fd);
        close(aof->fd);
        aof->fd = -1;
    }
}
