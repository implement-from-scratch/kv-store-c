#include "resp.h"

#include <stdio.h>
#include <string.h>

/* Finds "\r\n" in buf[from, len). Returns its offset, or 0 if absent
 * (0 can never be a valid answer, since every line has a prefix byte). */
static size_t find_crlf(const char *buf, size_t from, size_t len)
{
    for (size_t i = from; i + 1 < len; i++) {
        if (buf[i] == '\r' && buf[i + 1] == '\n') {
            return i;
        }
    }
    return 0;
}

/* Parses the decimal number in buf[start, end). Accepts one leading '-'.
 * Returns false on anything else, or if it would overflow. */
static bool parse_number(const char *buf, size_t start, size_t end, long long *out)
{
    bool negative = false;
    if (start < end && buf[start] == '-') {
        negative = true;
        start++;
    }
    if (start == end || end - start > 18) {
        return false; /* empty, or too many digits to be a sane length */
    }
    long long n = 0;
    for (size_t i = start; i < end; i++) {
        if (buf[i] < '0' || buf[i] > '9') {
            return false;
        }
        n = n * 10 + (buf[i] - '0');
    }
    *out = negative ? -n : n;
    return true;
}

static resp_status_t fail(resp_command_t *cmd, const char *message)
{
    cmd->error = message;
    return RESP_ERROR;
}

/* "SET key value\r\n": arguments separated by spaces or tabs. */
static resp_status_t parse_inline(const char *buf, size_t len, resp_command_t *cmd)
{
    const char *nl = memchr(buf, '\n', len);
    if (nl == NULL) {
        return len > RESP_MAX_INLINE ? fail(cmd, "Protocol error: too big inline request")
                                     : RESP_INCOMPLETE;
    }
    size_t line_len = (size_t)(nl - buf);
    cmd->consumed = line_len + 1;
    if (line_len > 0 && buf[line_len - 1] == '\r') {
        line_len--; /* accept both "\r\n" and a bare "\n", as Redis does */
    }
    size_t i = 0;
    while (i < line_len) {
        while (i < line_len && (buf[i] == ' ' || buf[i] == '\t')) {
            i++;
        }
        if (i == line_len) {
            break;
        }
        size_t start = i;
        while (i < line_len && buf[i] != ' ' && buf[i] != '\t') {
            i++;
        }
        if (cmd->argc == RESP_MAX_ARGS) {
            return fail(cmd, "Protocol error: too many arguments");
        }
        cmd->argv[cmd->argc].ptr = buf + start;
        cmd->argv[cmd->argc].len = i - start;
        cmd->argc++;
    }
    return RESP_OK;
}

resp_status_t resp_parse_command(const char *buf, size_t len, resp_command_t *cmd)
{
    cmd->argc = 0;
    cmd->consumed = 0;
    cmd->error = NULL;
    if (len == 0) {
        return RESP_INCOMPLETE;
    }
    if (buf[0] != '*') {
        return parse_inline(buf, len, cmd);
    }

    /* *<count>\r\n */
    size_t eol = find_crlf(buf, 1, len);
    if (eol == 0) {
        return len > 32 ? fail(cmd, "Protocol error: invalid multibulk length") : RESP_INCOMPLETE;
    }
    long long count = 0;
    if (!parse_number(buf, 1, eol, &count) || count > RESP_MAX_ARGS) {
        return fail(cmd, "Protocol error: invalid multibulk length");
    }
    size_t pos = eol + 2;
    if (count <= 0) {
        cmd->consumed = pos; /* "*0" or "*-1": an empty command */
        return RESP_OK;
    }

    for (long long i = 0; i < count; i++) {
        /* $<length>\r\n<bytes>\r\n */
        if (pos >= len) {
            return RESP_INCOMPLETE;
        }
        if (buf[pos] != '$') {
            return fail(cmd, "Protocol error: expected '$'");
        }
        eol = find_crlf(buf, pos + 1, len);
        if (eol == 0) {
            return len - pos > 32 ? fail(cmd, "Protocol error: invalid bulk length")
                                  : RESP_INCOMPLETE;
        }
        long long blen = 0;
        if (!parse_number(buf, pos + 1, eol, &blen) || blen < 0 || blen > RESP_MAX_BULK) {
            return fail(cmd, "Protocol error: invalid bulk length");
        }
        size_t data = eol + 2;
        if (data > len || len - data < (size_t)blen + 2) {
            return RESP_INCOMPLETE;
        }
        /* The length says where the bytes end; the CRLF after them must be
         * there, but nothing inside them is interpreted. */
        if (buf[data + (size_t)blen] != '\r' || buf[data + (size_t)blen + 1] != '\n') {
            return fail(cmd, "Protocol error: bad bulk string terminator");
        }
        cmd->argv[cmd->argc].ptr = buf + data;
        cmd->argv[cmd->argc].len = (size_t)blen;
        cmd->argc++;
        pos = data + (size_t)blen + 2;
    }
    cmd->consumed = pos;
    return RESP_OK;
}

bool resp_simple(buffer_t *out, const char *s)
{
    return buffer_append(out, "+", 1) && buffer_append_str(out, s) && buffer_append(out, "\r\n", 2);
}

bool resp_error(buffer_t *out, const char *message)
{
    return buffer_append(out, "-", 1) && buffer_append_str(out, message) &&
           buffer_append(out, "\r\n", 2);
}

bool resp_integer(buffer_t *out, long long n)
{
    char line[32];
    int len = snprintf(line, sizeof(line), ":%lld\r\n", n);
    return buffer_append(out, line, (size_t)len);
}

bool resp_bulk(buffer_t *out, const char *ptr, size_t len)
{
    char head[32];
    int hlen = snprintf(head, sizeof(head), "$%zu\r\n", len);
    return buffer_append(out, head, (size_t)hlen) && buffer_append(out, ptr, len) &&
           buffer_append(out, "\r\n", 2);
}

bool resp_null(buffer_t *out)
{
    return buffer_append(out, "$-1\r\n", 5);
}

bool resp_command(buffer_t *out, size_t argc, const resp_arg_t *argv)
{
    char head[32];
    int hlen = snprintf(head, sizeof(head), "*%zu\r\n", argc);
    if (!buffer_append(out, head, (size_t)hlen)) {
        return false;
    }
    for (size_t i = 0; i < argc; i++) {
        if (!resp_bulk(out, argv[i].ptr, argv[i].len)) {
            return false;
        }
    }
    return true;
}
