# Chapter 03: The Hash Table

Every command looks a key up, so the lookup must not get slower as the store grows. A hash table finds a key in constant time on average, however many keys there are. `src/hashtable.c` is a chained hash table from byte strings to byte strings.

## The shape

```text
buckets (nbuckets = 8, a power of two)
+---+
| 0 | --> NULL
| 1 | --> [ "user:7" | "ada" ] --> [ "count" | "12" ] --> NULL
| 2 | --> NULL
| 3 | --> [ "greeting" | "hello" ] --> NULL
| 4 | --> NULL
| . |
+---+
```

An array of buckets, each the head of a linked list of entries. A key's hash picks its bucket, and two keys whose hashes pick the same bucket share its list (a **collision**). Lookup walks one short list.

Each entry holds its key in the same allocation, right after the struct, using a flexible array member:

```c
typedef struct entry {
    struct entry *next; /* next entry in the same bucket */
    uint64_t hash;      /* cached, so resizing does not rehash keys */
    size_t key_len;
    size_t value_len;
    char *value;
    char key[]; /* the key's bytes follow the struct */
} entry_t;
```

`malloc(sizeof(entry_t) + key_len)` allocates both at once. The key never changes, so it can live inline. The value is a separate allocation, because `SET` on an existing key replaces it with one of a different size.

Keys and values carry their lengths and are compared with `memcmp`, never `strcmp`, so a key may contain NUL bytes. The value is also given one extra `'\0'` past its end, not counted in `value_len`, so that `INCR` can hand it to `strtoll` without copying.

## The hash function

```c
uint64_t table_hash(const char *key, size_t len)
{
    uint64_t h = 14695981039346656037ULL; /* FNV offset basis */
    for (size_t i = 0; i < len; i++) {
        h ^= (unsigned char)key[i];
        h *= 1099511628211ULL; /* FNV prime */
    }
    return h;
}
```

This is FNV-1a: for each byte, mix it in with XOR, then multiply by a large prime so that the byte's effect spreads across all 64 bits. It is short, fast on short keys, and spreads typical keys (`user:1`, `user:2`, ...) well. The test checks it against the published FNV-1a test vectors.

FNV-1a is not designed to resist an attacker. Someone who knows the function can pick many keys that land in one bucket and turn every lookup into a walk of a long list. Real servers that face untrusted clients use a keyed hash such as SipHash, with a random key chosen at startup. This guide stops at the simple version, but this is the line to change if the store were exposed.

## Picking a bucket

```c
/* nbuckets is a power of two, so the bucket is the hash's low bits. */
static size_t bucket_of(const table_t *t, uint64_t hash)
{
    return (size_t)(hash & (t->nbuckets - 1));
}
```

With `nbuckets` a power of two, `hash % nbuckets` equals `hash & (nbuckets - 1)`, and the AND avoids a division. It works only because FNV-1a's low bits are well mixed: a weak hash whose low bits repeat would fill a few buckets and leave the rest empty.

## Lookup

```c
for (entry_t *e = t->buckets[bucket_of(t, hash)]; e; e = e->next) {
    if (e->hash == hash && e->key_len == key_len && memcmp(e->key, key, key_len) == 0) {
        return e;
    }
}
```

Comparing the cached hash and the length first rejects almost every non-matching entry without touching its key bytes.

## Growing

The **load factor** is entries divided by buckets: the average list length. Lookups stay fast while it stays small, so the table doubles its buckets whenever it holds as many entries as buckets:

```c
if (t->count >= t->nbuckets) {
    grow(t);
}
```

`grow` allocates an array twice as large and relinks every entry into it. Because each entry caches its hash, no key is hashed again; the new bucket is just one more bit of the same hash. Doubling, as with the byte buffer, keeps the total cost of all the growing proportional to the number of inserts.

If `grow` cannot allocate, `table_set` carries on anyway. The table is still correct with longer lists, so running out of memory here slows the store down instead of failing a write.

Growing all at once does pause the server: with ten million keys, one `SET` relinks ten million entries. Redis avoids this by keeping two tables and moving a few buckets on each operation (incremental rehashing). That is a good exercise once this version is clear.

## Deleting

```c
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
```

`link` points at whichever pointer leads to the current entry: the bucket head for the first entry, the previous entry's `next` after that. Unlinking is then one assignment, with no special case for the first entry in the list.

## Tests

`tests/test_hashtable.c` replaces and deletes, stores keys that differ only after a NUL byte, inserts 100,000 keys and checks that the table grew and every key is still found, and checks the FNV-1a test vectors.
