#include "hashtable.h"

#include <stdlib.h>
#include <string.h>

#define INITIAL_BUCKETS 16

uint64_t table_hash(const char *key, size_t len)
{
    uint64_t h = 14695981039346656037ULL; /* FNV offset basis */
    for (size_t i = 0; i < len; i++) {
        h ^= (unsigned char)key[i];
        h *= 1099511628211ULL; /* FNV prime */
    }
    return h;
}

bool table_init(table_t *t)
{
    t->buckets = calloc(INITIAL_BUCKETS, sizeof(entry_t *));
    t->nbuckets = t->buckets ? INITIAL_BUCKETS : 0;
    t->count = 0;
    return t->buckets != NULL;
}

static void free_entry(entry_t *e)
{
    free(e->value);
    free(e);
}

void table_clear(table_t *t)
{
    for (size_t i = 0; i < t->nbuckets; i++) {
        entry_t *e = t->buckets[i];
        while (e) {
            entry_t *next = e->next;
            free_entry(e);
            e = next;
        }
        t->buckets[i] = NULL;
    }
    t->count = 0;
}

void table_free(table_t *t)
{
    table_clear(t);
    free(t->buckets);
    t->buckets = NULL;
    t->nbuckets = 0;
}

/* nbuckets is a power of two, so the bucket is the hash's low bits. */
static size_t bucket_of(const table_t *t, uint64_t hash)
{
    return (size_t)(hash & (t->nbuckets - 1));
}

entry_t *table_get(const table_t *t, const char *key, size_t key_len)
{
    uint64_t hash = table_hash(key, key_len);
    for (entry_t *e = t->buckets[bucket_of(t, hash)]; e; e = e->next) {
        if (e->hash == hash && e->key_len == key_len && memcmp(e->key, key, key_len) == 0) {
            return e;
        }
    }
    return NULL;
}

/* Moves every entry into a table twice the size. Entries are relinked, not
 * copied, and their cached hashes mean no key is hashed again. */
static bool grow(table_t *t)
{
    size_t n = t->nbuckets * 2;
    entry_t **buckets = calloc(n, sizeof(entry_t *));
    if (buckets == NULL) {
        return false;
    }
    for (size_t i = 0; i < t->nbuckets; i++) {
        entry_t *e = t->buckets[i];
        while (e) {
            entry_t *next = e->next;
            size_t b = (size_t)(e->hash & (n - 1));
            e->next = buckets[b];
            buckets[b] = e;
            e = next;
        }
    }
    free(t->buckets);
    t->buckets = buckets;
    t->nbuckets = n;
    return true;
}

static char *copy_bytes(const char *bytes, size_t len)
{
    /* One extra byte so a value can be read as a C string when convenient
     * (INCR parses numbers); the stored length never includes it. */
    char *copy = malloc(len + 1);
    if (copy) {
        memcpy(copy, bytes, len);
        copy[len] = '\0';
    }
    return copy;
}

bool table_set(table_t *t, const char *key, size_t key_len, const char *value, size_t value_len)
{
    entry_t *existing = table_get(t, key, key_len);
    if (existing) {
        char *copy = copy_bytes(value, value_len);
        if (copy == NULL) {
            return false;
        }
        free(existing->value);
        existing->value = copy;
        existing->value_len = value_len;
        return true;
    }

    /* Grow before inserting, at a load factor of 1. A failed grow is not
     * fatal: the table still works, its chains are just longer. */
    if (t->count >= t->nbuckets) {
        grow(t);
    }

    entry_t *e = malloc(sizeof(entry_t) + key_len);
    char *copy = copy_bytes(value, value_len);
    if (e == NULL || copy == NULL) {
        free(e);
        free(copy);
        return false;
    }
    e->hash = table_hash(key, key_len);
    e->key_len = key_len;
    memcpy(e->key, key, key_len);
    e->value = copy;
    e->value_len = value_len;
    size_t b = bucket_of(t, e->hash);
    e->next = t->buckets[b];
    t->buckets[b] = e;
    t->count++;
    return true;
}

bool table_del(table_t *t, const char *key, size_t key_len)
{
    uint64_t hash = table_hash(key, key_len);
    entry_t **link = &t->buckets[bucket_of(t, hash)];
    while (*link) {
        entry_t *e = *link;
        if (e->hash == hash && e->key_len == key_len && memcmp(e->key, key, key_len) == 0) {
            *link = e->next;
            free_entry(e);
            t->count--;
            return true;
        }
        link = &e->next;
    }
    return false;
}

bool table_foreach(const table_t *t, bool (*fn)(const entry_t *e, void *arg), void *arg)
{
    for (size_t i = 0; i < t->nbuckets; i++) {
        for (const entry_t *e = t->buckets[i]; e; e = e->next) {
            if (!fn(e, arg)) {
                return false;
            }
        }
    }
    return true;
}
