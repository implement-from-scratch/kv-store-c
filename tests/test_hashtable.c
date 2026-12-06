/* Unit tests for src/hashtable.c. */
#include "check.h"
#include "hashtable.h"

#include <stdio.h>
#include <string.h>

static bool count_entry(const entry_t *e, void *arg)
{
    (void)e;
    (*(size_t *)arg)++;
    return true;
}

static void test_set_get_replace_delete(void)
{
    table_t t;
    CHECK(table_init(&t));
    CHECK(table_get(&t, "a", 1) == NULL);
    CHECK(table_set(&t, "a", 1, "one", 3));
    const entry_t *e = table_get(&t, "a", 1);
    CHECK(e && e->value_len == 3 && memcmp(e->value, "one", 3) == 0);
    CHECK(table_set(&t, "a", 1, "uno", 3)); /* replace keeps one entry */
    CHECK(t.count == 1);
    CHECK(memcmp(table_get(&t, "a", 1)->value, "uno", 3) == 0);
    CHECK(table_del(&t, "a", 1));
    CHECK(!table_del(&t, "a", 1));
    CHECK(table_get(&t, "a", 1) == NULL && t.count == 0);
    table_free(&t);
}

static void test_binary_keys_and_values(void)
{
    table_t t;
    CHECK(table_init(&t));
    /* Keys that differ only after a NUL byte are different keys. */
    CHECK(table_set(&t, "k\0a", 3, "v\0\r\n", 4));
    CHECK(table_set(&t, "k\0b", 3, "", 0));
    CHECK(t.count == 2);
    const entry_t *a = table_get(&t, "k\0a", 3);
    CHECK(a && a->value_len == 4 && memcmp(a->value, "v\0\r\n", 4) == 0);
    const entry_t *b = table_get(&t, "k\0b", 3);
    CHECK(b && b->value_len == 0);
    CHECK(table_get(&t, "k", 1) == NULL);
    table_free(&t);
}

static void test_growth(void)
{
    table_t t;
    CHECK(table_init(&t));
    char key[32];
    char value[32];
    const int n = 100000;
    for (int i = 0; i < n; i++) {
        int kl = snprintf(key, sizeof(key), "key:%d", i);
        int vl = snprintf(value, sizeof(value), "value:%d", i);
        CHECK(table_set(&t, key, (size_t)kl, value, (size_t)vl));
    }
    CHECK(t.count == (size_t)n);
    CHECK(t.nbuckets >= (size_t)n); /* grew, keeping the load factor at most 1 */
    for (int i = 0; i < n; i += 997) {
        int kl = snprintf(key, sizeof(key), "key:%d", i);
        int vl = snprintf(value, sizeof(value), "value:%d", i);
        const entry_t *e = table_get(&t, key, (size_t)kl);
        CHECK(e && e->value_len == (size_t)vl && memcmp(e->value, value, (size_t)vl) == 0);
    }
    size_t seen = 0;
    CHECK(table_foreach(&t, count_entry, &seen));
    CHECK(seen == (size_t)n);
    table_clear(&t);
    CHECK(t.count == 0 && table_get(&t, "key:1", 5) == NULL);
    table_free(&t);
}

static void test_fnv1a_known_values(void)
{
    /* Published FNV-1a 64-bit test vectors. */
    CHECK(table_hash("", 0) == 0xcbf29ce484222325ULL);
    CHECK(table_hash("a", 1) == 0xaf63dc4c8601ec8cULL);
    CHECK(table_hash("foobar", 6) == 0x85944171f73967e8ULL);
}

int main(void)
{
    test_set_get_replace_delete();
    test_binary_keys_and_values();
    test_growth();
    test_fnv1a_known_values();
    printf("hashtable tests passed\n");
    return 0;
}
