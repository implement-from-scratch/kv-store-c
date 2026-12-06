#include "commands.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static bool is(const resp_arg_t *arg, const char *name)
{
    return arg->len == strlen(name) && strncasecmp(arg->ptr, name, arg->len) == 0;
}

/* Error replies are best effort: if memory is so short that even they fail,
 * the client sees a dropped reply and the connection carries on. */
static void error_reply(buffer_t *out, const char *message)
{
    if (out) {
        resp_error(out, message);
    }
}

static void arity_error(buffer_t *out, const resp_arg_t *name)
{
    if (out) {
        char message[128];
        snprintf(message,
                 sizeof(message),
                 "ERR wrong number of arguments for '%.*s' command",
                 (int)(name->len < 32 ? name->len : 32),
                 name->ptr);
        resp_error(out, message);
    }
}

/* Writes the command to the log. Returns false (after replying with an
 * error) if it could not be written: the change must then not be made. */
static bool log_command(store_t *store, const resp_command_t *cmd, buffer_t *out)
{
    if (store->aof == NULL) {
        return true;
    }
    if (!aof_append(store->aof, cmd->argc, cmd->argv)) {
        error_reply(out, "ERR could not write to the append-only file");
        return false;
    }
    return true;
}

/* Parses a whole stored value as a signed 64-bit integer, as INCR needs. */
static bool parse_int64(const char *s, size_t len, long long *out)
{
    if (len == 0 || len > 20) {
        return false;
    }
    char text[24];
    memcpy(text, s, len);
    text[len] = '\0';
    char *end = NULL;
    errno = 0;
    long long v = strtoll(text, &end, 10);
    if (errno != 0 || *end != '\0' || text[0] == ' ' || text[0] == '+') {
        return false;
    }
    *out = v;
    return true;
}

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

static void cmd_get(store_t *store, const resp_command_t *cmd, buffer_t *out)
{
    const entry_t *e = table_get(&store->table, cmd->argv[1].ptr, cmd->argv[1].len);
    if (e) {
        resp_bulk(out, e->value, e->value_len);
    } else {
        resp_null(out);
    }
}

static void cmd_del(store_t *store, const resp_command_t *cmd, buffer_t *out)
{
    /* Count first: a DEL that removes nothing changes nothing and is not logged. */
    long long present = 0;
    for (size_t i = 1; i < cmd->argc; i++) {
        present += table_get(&store->table, cmd->argv[i].ptr, cmd->argv[i].len) != NULL;
    }
    if (present > 0 && !log_command(store, cmd, out)) {
        return;
    }
    long long removed = 0;
    for (size_t i = 1; i < cmd->argc; i++) {
        removed += table_del(&store->table, cmd->argv[i].ptr, cmd->argv[i].len);
    }
    if (out) {
        resp_integer(out, removed);
    }
}

static void cmd_exists(store_t *store, const resp_command_t *cmd, buffer_t *out)
{
    long long n = 0;
    for (size_t i = 1; i < cmd->argc; i++) {
        n += table_get(&store->table, cmd->argv[i].ptr, cmd->argv[i].len) != NULL;
    }
    resp_integer(out, n);
}

static void cmd_incr(store_t *store, const resp_command_t *cmd, buffer_t *out)
{
    const resp_arg_t *key = &cmd->argv[1];
    const entry_t *e = table_get(&store->table, key->ptr, key->len);
    long long value = 0;
    /* Validate before logging: a failed INCR must not appear in the log. */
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
    value++;
    char text[24];
    int len = snprintf(text, sizeof(text), "%lld", value);
    if (!table_set(&store->table, key->ptr, key->len, text, (size_t)len)) {
        error_reply(out, "ERR out of memory");
        return;
    }
    if (out) {
        resp_integer(out, value);
    }
}

static void cmd_flushall(store_t *store, const resp_command_t *cmd, buffer_t *out)
{
    if (!log_command(store, cmd, out)) {
        return;
    }
    table_clear(&store->table);
    if (out) {
        resp_simple(out, "OK");
    }
}

static void cmd_compact(store_t *store, buffer_t *out)
{
    if (store->aof == NULL) {
        resp_error(out, "ERR persistence is off");
    } else if (aof_rewrite(store->aof, &store->table) != 0) {
        resp_error(out, "ERR could not rewrite the append-only file");
    } else {
        resp_simple(out, "OK");
    }
}

/*
 * One table drives both live commands and replay. out is NULL during replay;
 * commands that only read are never in the log, so they never see NULL.
 */
typedef struct {
    const char *name;
    long min_args; /* including the command name */
    long max_args; /* -1: no limit */
} spec_t;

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

static const spec_t *find_spec(const resp_arg_t *name)
{
    for (size_t i = 0; i < sizeof(SPECS) / sizeof(SPECS[0]); i++) {
        if (is(name, SPECS[i].name)) {
            return &SPECS[i];
        }
    }
    return NULL;
}

bool command_execute(store_t *store, const resp_command_t *cmd, buffer_t *out)
{
    const resp_arg_t *name = &cmd->argv[0];
    const spec_t *spec = find_spec(name);
    if (spec == NULL) {
        if (out) {
            char message[128];
            snprintf(message,
                     sizeof(message),
                     "ERR unknown command '%.*s'",
                     (int)(name->len < 32 ? name->len : 32),
                     name->ptr);
            resp_error(out, message);
        }
        return true;
    }
    long argc = (long)cmd->argc;
    if (argc < spec->min_args || (spec->max_args >= 0 && argc > spec->max_args)) {
        arity_error(out, name);
        return true;
    }

    if (is(name, "SET")) {
        cmd_set(store, cmd, out);
    } else if (is(name, "DEL")) {
        cmd_del(store, cmd, out);
    } else if (is(name, "INCR")) {
        cmd_incr(store, cmd, out);
    } else if (is(name, "FLUSHALL")) {
        cmd_flushall(store, cmd, out);
    } else if (out == NULL) {
        return true; /* read-only commands have no effect during replay */
    } else if (is(name, "PING")) {
        if (argc == 2) {
            resp_bulk(out, cmd->argv[1].ptr, cmd->argv[1].len);
        } else {
            resp_simple(out, "PONG");
        }
    } else if (is(name, "ECHO")) {
        resp_bulk(out, cmd->argv[1].ptr, cmd->argv[1].len);
    } else if (is(name, "GET")) {
        cmd_get(store, cmd, out);
    } else if (is(name, "EXISTS")) {
        cmd_exists(store, cmd, out);
    } else if (is(name, "DBSIZE")) {
        resp_integer(out, (long long)store->table.count);
    } else if (is(name, "COMPACT")) {
        cmd_compact(store, out);
    } else if (is(name, "QUIT")) {
        resp_simple(out, "OK");
        return false;
    }
    return true;
}

bool command_replay(const resp_command_t *cmd, void *store)
{
    store_t *s = store;
    aof_t *aof = s->aof;
    s->aof = NULL; /* replayed commands must not be appended to the log again */
    command_execute(s, cmd, NULL);
    s->aof = aof;
    return true;
}
