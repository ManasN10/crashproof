/* An immutable file of sorted entries:
 *     blocks | Bloom filter | index | footer
 * Each part ends with, or is covered by, a crc32c. Numbers are little endian.
 *   entry   key length u32 | value length u32 | sequence u64 | type u8 | key | value
 *   block   entries, about 4 KB | crc32c u32
 *   index   per block: offset u64 | length u32 | last key length u32 | last key; crc32c u32
 *   footer  filter offset u64, length u32 | index offset u64, length u32 | entries u64 |
 *           version u32 | crc32c u32 | magic u64 */
#ifndef CP_SSTABLE_H
#define CP_SSTABLE_H

#include "memtable.h"

#define SST_VERSION 1u
#define SST_MAGIC 0x3154535350524321ull
#define SST_FOOTER 48
#define SST_BLOCK 4096
#define SST_ENTRY 17

typedef struct {
    uint64_t offset;
    uint32_t length; /* without the checksum */
    slice last;
} block_ref;

typedef struct {
    uint64_t number, size;
    int level;
    slice smallest, largest; /* point into keys */
    uint8_t *keys;
} file_meta;

typedef struct {
    _Atomic int refs;
    _Atomic bool obsolete; /* unlink when the last reader is done */
    file_meta meta;
    char *dir;
    int fd;
    buf filter, index;
    block_ref *blocks;
    size_t n_blocks;
    uint64_t n_entries;
} sst;

void sst_name(char out[32], uint64_t number);
void meta_set_keys(file_meta *m, slice smallest, slice largest);

int sst_open(sst **out, const char *dir, const file_meta *meta);
void sst_ref(sst *);
void sst_unref(sst *);
int sst_get(sst *, slice key, uint64_t hash, buf *block, entry *out, bool *found);
/* Reads and verifies one block. */
int sst_block(const sst *, size_t i, buf *out);
/* Decodes the entry at *at and moves past it. */
bool sst_next(const buf *block, size_t *at, entry *out);
/* The first block that could hold key. */
size_t sst_find_block(const sst *, slice key);

/* Entries must arrive in key order, one per key. */
typedef struct sst_builder sst_builder;
int sst_begin(sst_builder **out, const char *dir, uint64_t number, int level);
int sst_add(sst_builder *, const entry *);
uint64_t sst_builder_bytes(const sst_builder *);
/* Writes what is left and makes the contents durable, but not yet the name. */
int sst_finish(sst_builder *, file_meta *out);
void sst_abandon(sst_builder *);

#endif
