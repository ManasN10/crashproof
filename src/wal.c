#include "wal.h"

#include "io.h"

void wal_encode(buf *out, uint64_t seq, const op *ops, size_t n, bool group_start) {
#if CP_MUTANT == MUTANT_BATCH_SPLIT
    if (n > 1) {
        for (size_t i = 0; i < n; i++) wal_encode(out, seq + i, ops + i, 1, group_start && i == 0);
        return;
    }
#endif
    size_t at = out->len;
    buf_reserve(out, WAL_HEADER);
    out->len += WAL_HEADER;
    for (size_t i = 0; i < n; i++) {
        buf_u8(out, ops[i].is_delete ? REC_DELETE : REC_PUT);
        buf_u32(out, (uint32_t)ops[i].key.len);
        buf_u32(out, ops[i].is_delete ? 0 : (uint32_t)ops[i].val.len);
        buf_add(out, ops[i].key.data, ops[i].key.len);
        if (!ops[i].is_delete) buf_add(out, ops[i].val.data, ops[i].val.len);
    }
    uint8_t *h = out->data + at;
    uint8_t type = n > 1 ? REC_BATCH : ops[0].is_delete ? REC_DELETE : REC_PUT;
    put32(h + 4, (uint32_t)(out->len - at - WAL_HEADER));
    put64(h + 8, seq);
    h[16] = type | (group_start ? WAL_GROUP_START : 0);
    put32(h + 17, (uint32_t)n);
    put32(h, crc32c(0, h + 4, out->len - at - 4));
}

bool wal_decode(const uint8_t *p, size_t len, wal_record *r) {
    if (len < WAL_HEADER) return false;
    size_t ops_len = get32(p + 4);
    uint8_t type = p[16] & ~WAL_GROUP_START;
    uint32_t n = get32(p + 17);
    if (ops_len > len - WAL_HEADER || type < REC_PUT || type > REC_BATCH) return false;
    if (n == 0 || n > CP_MAX_BATCH || (n > 1) != (type == REC_BATCH)) return false;
#if CP_MUTANT != MUTANT_NO_CRC
    if (get32(p) != crc32c(0, p + 4, WAL_HEADER - 4 + ops_len)) return false;
#endif
    *r =
        (wal_record){get64(p + 8),        n, type, p[16] & WAL_GROUP_START, p + WAL_HEADER, ops_len,
                     WAL_HEADER + ops_len};
    return true;
}

/* Is there an intact, plausible group start anywhere after a bad record? */
static bool later_group(const uint8_t *p, size_t len, uint64_t last_seq) {
    for (size_t at = 1; at + WAL_HEADER <= len; at++) {
        if (!(p[at + 16] & WAL_GROUP_START)) continue;
        uint64_t seq = get64(p + at + 8);
        if (seq < last_seq || seq - last_seq > UINT32_MAX) continue;
        wal_record r;
        if (wal_decode(p + at, len - at, &r)) return true;
    }
    return false;
}

int wal_replay(const uint8_t *p, size_t len, wal_replay_result *res, wal_cb cb, void *arg) {
    size_t at = 0;
    wal_record r;
    res->records = 0;
    res->torn = false;
    while (at < len && wal_decode(p + at, len - at, &r)) {
        if (r.seq != res->next_seq) return CP_CORRUPT;
        if (at == 0 && !r.group_start) return CP_CORRUPT;
        reader in = {r.ops, r.ops + r.ops_len, false};
        for (uint32_t i = 0; i < r.n_ops; i++) {
            entry e = {.seq = r.seq + i, .type = rd_u8(&in)};
            e.key.len = rd_u32(&in);
            e.val.len = rd_u32(&in);
            e.key.data = rd_bytes(&in, e.key.len);
            e.val.data = rd_bytes(&in, e.val.len);
            if (in.bad || !e.key.len || (e.type != REC_PUT && e.type != REC_DELETE))
                return CP_CORRUPT;
            int rc = cb ? cb(&e, arg) : 0;
            if (rc) return rc;
        }
        if (in.p != in.end) return CP_CORRUPT;
        res->next_seq += r.n_ops;
        res->records++;
        at += r.size;
    }
    res->good_bytes = at;
    if (at < len) {
        res->torn = true;
        if (later_group(p + at, len - at, res->next_seq)) return CP_CORRUPT;
    }
    return CP_OK;
}
