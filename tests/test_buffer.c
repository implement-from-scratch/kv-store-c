/* Unit tests for src/buffer.c. */
#include "buffer.h"
#include "check.h"

#include <string.h>

static void test_append_and_consume(void)
{
    buffer_t b;
    buffer_init(&b);
    CHECK(b.data == NULL && b.len == 0 && b.cap == 0);
    CHECK(buffer_append_str(&b, "hello "));
    CHECK(buffer_append(&b, "world", 5));
    CHECK(b.len == 11 && memcmp(b.data, "hello world", 11) == 0);
    buffer_consume(&b, 6);
    CHECK(b.len == 5 && memcmp(b.data, "world", 5) == 0);
    buffer_consume(&b, 100); /* more than is there: empties it */
    CHECK(b.len == 0);
    CHECK(buffer_append(&b, NULL, 0)); /* appending nothing is fine */
    buffer_free(&b);
    CHECK(b.data == NULL && b.len == 0 && b.cap == 0);
}

static void test_growth_keeps_bytes(void)
{
    buffer_t b;
    buffer_init(&b);
    for (int i = 0; i < 100000; i++) {
        char c = (char)('a' + i % 26);
        CHECK(buffer_append(&b, &c, 1));
    }
    CHECK(b.len == 100000 && b.cap >= b.len);
    for (int i = 0; i < 100000; i += 1013) {
        CHECK(b.data[i] == (char)('a' + i % 26));
    }
    buffer_free(&b);
}

static void test_reserve(void)
{
    buffer_t b;
    buffer_init(&b);
    CHECK(buffer_reserve(&b, 1000));
    CHECK(b.cap >= 1000 && b.len == 0);
    size_t cap = b.cap;
    CHECK(buffer_reserve(&b, 10)); /* already room: no change */
    CHECK(b.cap == cap);
    CHECK(buffer_append(&b, "x", 1));
    CHECK(!buffer_reserve(&b, (size_t)-1)); /* len + n overflows */
    CHECK(b.len == 1 && b.cap == cap);      /* and nothing changed */
    buffer_free(&b);
}

int main(void)
{
    test_append_and_consume();
    test_growth_keeps_bytes();
    test_reserve();
    printf("buffer tests passed\n");
    return 0;
}
