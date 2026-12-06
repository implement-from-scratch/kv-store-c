/* Unit tests for src/resp.c. */
#include "check.h"
#include "resp.h"

#include <stdlib.h>
#include <string.h>

static resp_command_t cmd; /* large: keep it off the stack */

static bool arg_is(size_t i, const char *expected, size_t len)
{
    return cmd.argv[i].len == len && memcmp(cmd.argv[i].ptr, expected, len) == 0;
}

static void test_array(void)
{
    const char *text = "*3\r\n$3\r\nSET\r\n$3\r\nkey\r\n$5\r\nvalue\r\n";
    CHECK(resp_parse_command(text, strlen(text), &cmd) == RESP_OK);
    CHECK(cmd.argc == 3 && cmd.consumed == strlen(text));
    CHECK(arg_is(0, "SET", 3) && arg_is(1, "key", 3) && arg_is(2, "value", 5));
}

static void test_every_prefix_is_incomplete(void)
{
    const char *text = "*2\r\n$4\r\nECHO\r\n$11\r\nhello world\r\n";
    size_t len = strlen(text);
    for (size_t i = 0; i < len; i++) {
        CHECK(resp_parse_command(text, i, &cmd) == RESP_INCOMPLETE);
    }
    CHECK(resp_parse_command(text, len, &cmd) == RESP_OK);
}

static void test_binary_bulk(void)
{
    /* The length decides where the bytes end, so CR, LF, and NUL inside a
     * bulk string are just data. */
    const char text[] = "*2\r\n$3\r\nGET\r\n$5\r\na\r\n\0b\r\n";
    CHECK(resp_parse_command(text, sizeof(text) - 1, &cmd) == RESP_OK);
    CHECK(arg_is(1, "a\r\n\0b", 5));
}

static void test_two_commands_back_to_back(void)
{
    const char *text = "*1\r\n$4\r\nPING\r\n*1\r\n$6\r\nDBSIZE\r\n";
    CHECK(resp_parse_command(text, strlen(text), &cmd) == RESP_OK);
    CHECK(arg_is(0, "PING", 4));
    size_t used = cmd.consumed;
    CHECK(resp_parse_command(text + used, strlen(text) - used, &cmd) == RESP_OK);
    CHECK(arg_is(0, "DBSIZE", 6));
}

static void test_inline(void)
{
    const char *text = "SET  greeting   hello\r\n";
    CHECK(resp_parse_command(text, strlen(text), &cmd) == RESP_OK);
    CHECK(cmd.argc == 3 && arg_is(1, "greeting", 8) && arg_is(2, "hello", 5));
    CHECK(resp_parse_command("PING\n", 5, &cmd) == RESP_OK && cmd.argc == 1);
    CHECK(resp_parse_command("\r\n", 2, &cmd) == RESP_OK && cmd.argc == 0 && cmd.consumed == 2);
    CHECK(resp_parse_command("PING", 4, &cmd) == RESP_INCOMPLETE);
}

static void test_errors(void)
{
    CHECK(resp_parse_command("*x\r\n", 4, &cmd) == RESP_ERROR);
    CHECK(resp_parse_command("*2000\r\n", 7, &cmd) == RESP_ERROR);        /* too many arguments */
    CHECK(resp_parse_command("*1\r\n+PING\r\n", 11, &cmd) == RESP_ERROR); /* not a bulk */
    CHECK(resp_parse_command("*1\r\n$-5\r\n", 9, &cmd) == RESP_ERROR);
    CHECK(resp_parse_command("*1\r\n$999999999\r\n", 16, &cmd) == RESP_ERROR); /* over 8 MiB */
    CHECK(resp_parse_command("*1\r\n$4\r\nPINGxx", 14, &cmd) == RESP_ERROR);   /* no CRLF after */
    CHECK(cmd.error != NULL);

    /* An inline line with no end, longer than the limit. */
    size_t n = RESP_MAX_INLINE + 10;
    char *big = malloc(n);
    CHECK(big != NULL);
    memset(big, 'a', n);
    CHECK(resp_parse_command(big, n, &cmd) == RESP_ERROR);
    free(big);
}

static void test_writers(void)
{
    buffer_t out;
    buffer_init(&out);
    CHECK(resp_simple(&out, "OK"));
    CHECK(resp_error(&out, "ERR no"));
    CHECK(resp_integer(&out, -42));
    CHECK(resp_bulk(&out, "a\0b", 3));
    CHECK(resp_null(&out));
    const char expected[] = "+OK\r\n-ERR no\r\n:-42\r\n$3\r\na\0b\r\n$-1\r\n";
    CHECK(out.len == sizeof(expected) - 1 && memcmp(out.data, expected, out.len) == 0);

    /* What resp_command writes, the parser reads back. */
    out.len = 0;
    resp_arg_t argv[2] = {{"DEL", 3}, {"k\r\n", 3}};
    CHECK(resp_command(&out, 2, argv));
    CHECK(resp_parse_command(out.data, out.len, &cmd) == RESP_OK);
    CHECK(cmd.argc == 2 && arg_is(1, "k\r\n", 3) && cmd.consumed == out.len);
    buffer_free(&out);
}

int main(void)
{
    test_array();
    test_every_prefix_is_incomplete();
    test_binary_bulk();
    test_two_commands_back_to_back();
    test_inline();
    test_errors();
    test_writers();
    printf("resp tests passed\n");
    return 0;
}
