/* Unit tests for src/aof.c: append, replay, a torn last command, a damaged
 * file, and compaction. */
#include "aof.h"
#include "check.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char g_dir[] = "/tmp/kv-aof-test-XXXXXX";
static char g_path[256];

/* Collects replayed commands as "ARG ARG ARG\n" lines. */
static bool collect(const resp_command_t *cmd, void *arg)
{
    buffer_t *seen = arg;
    for (size_t i = 0; i < cmd->argc; i++) {
        if (i > 0) {
            buffer_append(seen, " ", 1);
        }
        buffer_append(seen, cmd->argv[i].ptr, cmd->argv[i].len);
    }
    return buffer_append(seen, "\n", 1);
}

static bool stop_at_once(const resp_command_t *cmd, void *arg)
{
    (void)cmd;
    (void)arg;
    return false;
}

/* True if the bytes of needle (a literal) appear in b. */
#define CONTAINS(b, needle) contains((b), (needle), sizeof(needle) - 1)
static bool contains(const buffer_t *b, const char *needle, size_t n)
{
    for (size_t i = 0; i + n <= b->len; i++) {
        if (memcmp(b->data + i, needle, n) == 0) {
            return true;
        }
    }
    return false;
}

static off_t file_size(const char *path)
{
    struct stat st;
    CHECK(stat(path, &st) == 0);
    return st.st_size;
}

static void write_file(const char *path, const char *bytes, size_t len)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    CHECK(fd >= 0);
    CHECK(write(fd, bytes, len) == (ssize_t)len);
    close(fd);
}

static void append_file(const char *path, const char *bytes, size_t len)
{
    int fd = open(path, O_WRONLY | O_APPEND);
    CHECK(fd >= 0);
    CHECK(write(fd, bytes, len) == (ssize_t)len);
    close(fd);
}

static void replay_expect(const char *expected, size_t commands)
{
    buffer_t seen;
    buffer_init(&seen);
    aof_replay_stats_t stats;
    CHECK(aof_replay(g_path, collect, &seen, &stats) == 0);
    CHECK(stats.commands == commands);
    CHECK(seen.len == strlen(expected) && memcmp(seen.data, expected, seen.len) == 0);
    buffer_free(&seen);
}

static void test_missing_file_is_empty(void)
{
    unlink(g_path);
    aof_replay_stats_t stats;
    CHECK(aof_replay(g_path, collect, NULL, &stats) == 0);
    CHECK(stats.commands == 0 && stats.truncated_bytes == 0);
}

static void test_append_then_replay(void)
{
    unlink(g_path);
    aof_t aof;
    CHECK(aof_open(&aof, g_path, FSYNC_ALWAYS) == 0);
    resp_arg_t set[3] = {{"SET", 3}, {"k", 1}, {"v1", 2}};
    resp_arg_t del[2] = {{"DEL", 3}, {"k", 1}};
    CHECK(aof_append(&aof, 3, set));
    CHECK(aof_append(&aof, 2, del));
    CHECK(!aof.dirty); /* FSYNC_ALWAYS synced already */
    aof_close(&aof);
    replay_expect("SET k v1\nDEL k\n", 2);

    /* Opening again appends; it does not truncate. */
    CHECK(aof_open(&aof, g_path, FSYNC_EVERYSEC) == 0);
    CHECK(aof_append(&aof, 3, set));
    CHECK(aof.dirty);
    aof_tick(&aof, aof.last_fsync + 1);
    CHECK(!aof.dirty);
    aof_close(&aof);
    replay_expect("SET k v1\nDEL k\nSET k v1\n", 3);
}

static void test_torn_tail_is_cut(void)
{
    const char good[] = "*3\r\n$3\r\nSET\r\n$1\r\na\r\n$1\r\n1\r\n";
    const char torn[] = "*3\r\n$3\r\nSET\r\n$1\r\nb\r\n$5\r\nhel";
    write_file(g_path, good, sizeof(good) - 1);
    append_file(g_path, torn, sizeof(torn) - 1);

    buffer_t seen;
    buffer_init(&seen);
    aof_replay_stats_t stats;
    CHECK(aof_replay(g_path, collect, &seen, &stats) == 0);
    CHECK(stats.commands == 1 && stats.truncated_bytes == sizeof(torn) - 1);
    CHECK(file_size(g_path) == (off_t)(sizeof(good) - 1)); /* cut off the file */
    buffer_free(&seen);

    /* A second replay finds nothing to cut. */
    replay_expect("SET a 1\n", 1);
}

static void test_damage_is_an_error(void)
{
    aof_replay_stats_t stats;
    /* Not RESP at all. */
    write_file(g_path, "hello\r\n", 7);
    CHECK(aof_replay(g_path, collect, NULL, &stats) == -1);
    CHECK(file_size(g_path) == 7); /* a damaged file is left alone */

    /* Damage in the middle, followed by a valid command. */
    const char bad[] = "*1\r\n$4\r\nPINGxx*1\r\n$4\r\nPING\r\n";
    write_file(g_path, bad, sizeof(bad) - 1);
    CHECK(aof_replay(g_path, collect, NULL, &stats) == -1);

    /* The apply function refusing a command stops the replay. */
    const char ok[] = "*1\r\n$4\r\nPING\r\n";
    write_file(g_path, ok, sizeof(ok) - 1);
    CHECK(aof_replay(g_path, stop_at_once, NULL, &stats) == -1);
}

static void test_rewrite(void)
{
    unlink(g_path);
    aof_t aof;
    CHECK(aof_open(&aof, g_path, FSYNC_NO) == 0);
    table_t t;
    CHECK(table_init(&t));
    /* Overwrite one key many times: the log grows, the table does not. */
    char value[16];
    for (int i = 0; i < 1000; i++) {
        int n = snprintf(value, sizeof(value), "%d", i);
        resp_arg_t set[3] = {{"SET", 3}, {"x", 1}, {value, (size_t)n}};
        CHECK(aof_append(&aof, 3, set));
        CHECK(table_set(&t, "x", 1, value, (size_t)n));
    }
    CHECK(table_set(&t, "bin\0key", 7, "a\r\nb", 4));
    off_t before = file_size(g_path);

    CHECK(aof_rewrite(&aof, &t) == 0);
    CHECK(file_size(g_path) < before / 10);
    char tmp[300];
    snprintf(tmp, sizeof(tmp), "%s.tmp", g_path);
    CHECK(access(tmp, F_OK) != 0); /* the temporary file was renamed away */

    /* Appends after the rewrite go to the new file. */
    resp_arg_t del[2] = {{"DEL", 3}, {"x", 1}};
    CHECK(aof_append(&aof, 2, del));
    aof_close(&aof);

    buffer_t seen;
    buffer_init(&seen);
    aof_replay_stats_t stats;
    CHECK(aof_replay(g_path, collect, &seen, &stats) == 0);
    CHECK(stats.commands == 3);
    /* The SETs come in table order; both must be there, then the DEL. */
    CHECK(CONTAINS(&seen, "SET x 999\n"));
    CHECK(CONTAINS(&seen, "SET bin\0key a\r\nb\n"));
    CHECK(seen.len >= 6 && memcmp(seen.data + seen.len - 6, "DEL x\n", 6) == 0);
    buffer_free(&seen);
    table_free(&t);
}

int main(void)
{
    CHECK(mkdtemp(g_dir) != NULL);
    snprintf(g_path, sizeof(g_path), "%s/test.aof", g_dir);

    test_missing_file_is_empty();
    test_append_then_replay();
    test_torn_tail_is_cut();
    test_damage_is_an_error();
    test_rewrite();

    unlink(g_path);
    CHECK(rmdir(g_dir) == 0);
    printf("aof tests passed\n");
    return 0;
}
