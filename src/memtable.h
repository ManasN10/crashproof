/* A skip list of recent writes. One writer at a time; readers need no lock. */
#ifndef CP_MEMTABLE_H
#define CP_MEMTABLE_H

#include <stdatomic.h>

#include "util.h"

enum { REC_PUT = 1, REC_DELETE = 2, REC_BATCH = 3 };

typedef struct memtable memtable;

/* Entries are ordered by key, then newest first. */
typedef struct {
    slice key, val;
    uint64_t seq;
    uint8_t type;
} entry;

memtable *mem_new(void);
void mem_ref(memtable *);
void mem_unref(memtable *);
void mem_add(memtable *, const entry *);
size_t mem_bytes(const memtable *);
size_t mem_count(const memtable *);
/* The newest entry for key with a sequence number of at most seq. */
bool mem_get(const memtable *, slice key, uint64_t seq, entry *out);

typedef struct mem_node mem_node;
/* The first entry at or after key; an empty key means the start. */
const mem_node *mem_seek(const memtable *, slice key);
const mem_node *mem_next(const mem_node *);
const entry *mem_entry(const mem_node *);

#endif
