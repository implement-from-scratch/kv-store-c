#ifndef HASHTABLE_H
#define HASHTABLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * A hash table from byte strings to byte strings. Keys and values may
 * contain any bytes, including NUL; the table stores its own copies.
 * Collisions are chained; the table doubles when it holds as many entries
 * as it has buckets.
 */
typedef struct entry {
    struct entry *next; /* next entry in the same bucket */
    uint64_t hash;      /* cached, so resizing does not rehash keys */
    size_t key_len;
    size_t value_len;
    char *value;
    char key[]; /* the key's bytes follow the struct */
} entry_t;

typedef struct {
    entry_t **buckets;
    size_t nbuckets; /* always a power of two */
    size_t count;
} table_t;

bool table_init(table_t *t);
void table_free(table_t *t);

/* FNV-1a, 64-bit. */
uint64_t table_hash(const char *key, size_t len);

/* Returns the entry for key, or NULL. */
entry_t *table_get(const table_t *t, const char *key, size_t key_len);

/* Inserts or replaces. Returns false if memory could not be allocated, in
 * which case the table is unchanged. */
bool table_set(table_t *t, const char *key, size_t key_len, const char *value, size_t value_len);

/* Removes key. Returns true if it was present. */
bool table_del(table_t *t, const char *key, size_t key_len);

/* Removes every entry. */
void table_clear(table_t *t);

/* Calls fn for every entry, in no particular order. Stops early and returns
 * false if fn returns false. */
bool table_foreach(const table_t *t, bool (*fn)(const entry_t *e, void *arg), void *arg);

#endif /* HASHTABLE_H */
