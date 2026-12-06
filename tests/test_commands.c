/* Unit tests for src/commands.c: replies, logging, and replay. */
#include "check.h"
#include "commands.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

static resp_command_t g_cmd; /* large: keep it off the stack */
static buffer_t g_reply;

/* Runs a command given as space-separated words and returns the reply.
 * Words are split on spaces, so arguments here cannot contain one. */
static const char *run(store_t *store, const char *line, bool *keep_open)
{
    buffer_t encoded;
    buffer_init(&encoded);
    resp_arg_t argv[16];
    size_t argc = 0;
    const char *p = line;
    while (*p) {
        const char *end = strchr(p, ' ');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        argv[argc].ptr = p;
        argv[argc].len = len;
        argc++;
        p += len + (end != NULL);
    }
    CHECK(resp_command(&encoded, argc, argv));
    CHECK(resp_parse_command(encoded.data, encoded.len, &g_cmd) == RESP_OK);
    g_reply.len = 0;
    bool open = command_execute(store, &g_cmd, &g_reply);
    if (keep_open) {
        *keep_open = open;
    }
    buffer_free(&encoded); /* g_cmd points into it, but is not used again */
    CHECK(buffer_append(&g_reply, "", 1));
    return g_reply.data;
}

#define EXPECT(store, line, reply) CHECK(strcmp(run((store), (line), NULL), (reply)) == 0)

static void test_replies(void)
{
    store_t s = {.aof = NULL};
    CHECK(table_init(&s.table));
    EXPECT(&s, "PING", "+PONG\r\n");
    EXPECT(&s, "ping hi", "$2\r\nhi\r\n");
    EXPECT(&s, "ECHO abc", "$3\r\nabc\r\n");
    EXPECT(&s, "GET k", "$-1\r\n");
    EXPECT(&s, "SET k v", "+OK\r\n");
    EXPECT(&s, "get k", "$1\r\nv\r\n");
    EXPECT(&s, "EXISTS k k missing", ":2\r\n");
    EXPECT(&s, "DBSIZE", ":1\r\n");
    EXPECT(&s, "DEL k missing", ":1\r\n");
    EXPECT(&s, "DEL k", ":0\r\n");
    EXPECT(&s, "INCR n", ":1\r\n");
    EXPECT(&s, "INCR n", ":2\r\n");
    EXPECT(&s, "SET n -5", "+OK\r\n");
    EXPECT(&s, "INCR n", ":-4\r\n");
    EXPECT(&s, "SET n 9223372036854775807", "+OK\r\n");
    EXPECT(&s, "INCR n", "-ERR increment or decrement would overflow\r\n");
    EXPECT(&s, "SET n abc", "+OK\r\n");
    EXPECT(&s, "INCR n", "-ERR value is not an integer or out of range\r\n");
    EXPECT(&s, "SET n +1", "+OK\r\n");
    EXPECT(&s, "INCR n", "-ERR value is not an integer or out of range\r\n");
    EXPECT(&s, "FLUSHALL", "+OK\r\n");
    EXPECT(&s, "DBSIZE", ":0\r\n");
    EXPECT(&s, "COMPACT", "-ERR persistence is off\r\n");
    EXPECT(&s, "NOPE x", "-ERR unknown command 'NOPE'\r\n");
    EXPECT(&s, "GET", "-ERR wrong number of arguments for 'GET' command\r\n");
    EXPECT(&s, "SET a b c", "-ERR wrong number of arguments for 'SET' command\r\n");
    bool keep_open = true;
    CHECK(strcmp(run(&s, "QUIT", &keep_open), "+OK\r\n") == 0);
    CHECK(!keep_open);
    table_free(&s.table);
}

/* Replays path into a fresh store and returns how many commands it read. */
static size_t replay_into(store_t *s, const char *path)
{
    CHECK(table_init(&s->table));
    s->aof = NULL;
    aof_replay_stats_t stats;
    CHECK(aof_replay(path, command_replay, s, &stats) == 0);
    return stats.commands;
}

static void test_log_and_replay(void)
{
    char dir[] = "/tmp/kv-cmd-test-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    char path[64];
    snprintf(path, sizeof(path), "%s/log.aof", dir);

    store_t live = {.aof = NULL};
    CHECK(table_init(&live.table));
    aof_t aof;
    CHECK(aof_open(&aof, path, FSYNC_NO) == 0);
    live.aof = &aof;

    EXPECT(&live, "SET a 1", "+OK\r\n");
    EXPECT(&live, "SET b 2", "+OK\r\n");
    EXPECT(&live, "INCR a", ":2\r\n");
    EXPECT(&live, "SET s text", "+OK\r\n");
    EXPECT(&live, "INCR s", "-ERR value is not an integer or out of range\r\n"); /* not logged */
    EXPECT(&live, "DEL b", ":1\r\n");
    EXPECT(&live, "DEL never", ":0\r\n");  /* not logged */
    EXPECT(&live, "GET a", "$1\r\n2\r\n"); /* reads are never logged */
    EXPECT(&live, "FLUSHALL", "+OK\r\n");
    EXPECT(&live, "SET c 3", "+OK\r\n");
    EXPECT(&live, "INCR counter", ":1\r\n");
    aof_close(&aof);

    /* The log holds exactly the 8 commands that changed data. */
    store_t replayed;
    CHECK(replay_into(&replayed, path) == 8);
    CHECK(replayed.table.count == 2);
    EXPECT(&replayed, "GET c", "$1\r\n3\r\n");
    EXPECT(&replayed, "GET counter", "$1\r\n1\r\n");
    EXPECT(&replayed, "GET a", "$-1\r\n");
    table_free(&replayed.table);

    /* COMPACT leaves a log that replays to the same data. */
    CHECK(aof_open(&aof, path, FSYNC_NO) == 0);
    live.aof = &aof;
    EXPECT(&live, "COMPACT", "+OK\r\n");
    EXPECT(&live, "INCR counter", ":2\r\n");
    aof_close(&aof);
    CHECK(replay_into(&replayed, path) == 3); /* two SETs and the INCR */
    CHECK(replayed.table.count == 2);
    EXPECT(&replayed, "GET counter", "$1\r\n2\r\n");
    table_free(&replayed.table);

    table_free(&live.table);
    unlink(path);
    CHECK(rmdir(dir) == 0);
}

int main(void)
{
    buffer_init(&g_reply);
    test_replies();
    test_log_and_replay();
    buffer_free(&g_reply);
    printf("commands tests passed\n");
    return 0;
}
