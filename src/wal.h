/* The log. Each record is
 *     crc32c u32 | length u32 | sequence u64 | type u8 | n_ops u32 | ops
 * where length counts the bytes of ops and the checksum covers all that
 * follows it. Each op is  type u8 | key length u32 | value length u32 | key | value.
 *
 * The top bit of type marks the first record of a group, one write that was
 * synced as a unit. A group starts only after the one before it is on disk.
 * So damage with a later group behind it cannot be a torn tail: it is real
 * corruption, and opening must say so. */
#ifndef CP_WAL_H
#define CP_WAL_H

#include "memtable.h"

#define WAL_HEADER 21
#define WAL_GROUP_START 0x80

void wal_encode(buf *out, uint64_t seq, const op *ops, size_t n, bool group_start);

typedef struct {
    uint64_t seq;
    uint32_t n_ops;
    uint8_t type;
    bool group_start;
    const uint8_t *ops;
    size_t ops_len, size; /* size is the whole record */
} wal_record;

/* Decodes the record at p. False if it is cut short or damaged. */
bool wal_decode(const uint8_t *p, size_t len, wal_record *r);

typedef int (*wal_cb)(const entry *e, void *arg);

typedef struct {
    uint64_t next_seq; /* in: first sequence expected; out: one past the last */
    uint64_t records;
    size_t good_bytes; /* length of the intact part */
    bool torn;         /* bytes after it that do not form a record */
} wal_replay_result;

/* Calls cb for every op in order, stopping at a torn tail. CP_CORRUPT for
 * damage that a crash cannot explain, or for a gap in the sequence. */
int wal_replay(const uint8_t *p, size_t len, wal_replay_result *res, wal_cb cb, void *arg);

#endif
