/* Opening a store after anything may have happened to it.
 *
 * What the folder shows right now is not proof of what is on disk: the last
 * process may have been killed between a rename and the sync that covers it.
 * So nothing is deleted until a new manifest is written and synced here. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

#include "db_int.h"
#include "io.h"

typedef struct {
    char (*names)[32];
    uint64_t *logs;
    size_t n_names, n_logs;
    uint64_t max;
} listing;

static int by_number(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static int see(const char *name, void *arg) {
    listing *l = arg;
    unsigned long long number;
    int end = 0;
    bool is_log = sscanf(name, "%llu.wal%n", &number, &end) == 1 && end && !name[end];
    if (!is_log) {
        end = 0;
        if (sscanf(name, "%llu.sst%n", &number, &end) != 1 || !end || name[end]) return 0;
    }
    if (strlen(name) >= 32) return 0;
    l->names = xrealloc(l->names, (l->n_names + 1) * sizeof *l->names);
    snprintf(l->names[l->n_names++], 32, "%s", name);
    if (number > l->max) l->max = number;
    if (is_log) {
        l->logs = xrealloc(l->logs, (l->n_logs + 1) * sizeof *l->logs);
        l->logs[l->n_logs++] = number;
    }
    return 0;
}

static int add_to_mem(const entry *e, void *arg) {
    mem_add(arg, e);
    return 0;
}

static int replay_logs(db_t *db, const listing *l, memtable *mem) {
    wal_replay_result res = {.next_seq = db->flushed_seq};
    bool torn = false;
    buf b = {0};
    int rc = CP_OK;
    for (size_t i = 0; i < l->n_logs && !rc; i++) {
        if (l->logs[i] < db->log_floor) continue;
        if (torn) {
            rc = CP_CORRUPT; /* a log was only started once the one before was complete */
            break;
        }
        char name[32];
        wal_name(name, l->logs[i]);
        if ((rc = cp_error(read_file(db->dir, name, &b)))) break;
        rc = wal_replay(b.data, b.len, &res, add_to_mem, mem);
        torn = res.torn;
    }
    buf_free(&b);
    db->next_seq = res.next_seq;
    db->visible_seq = res.next_seq - 1;
    return rc;
}

static void delete_unlisted(db_t *db, const listing *l) {
    for (size_t i = 0; i < l->n_names; i++) {
        uint64_t number = strtoull(l->names[i], NULL, 10);
        bool live = number >= db->log_floor && strstr(l->names[i], ".wal");
        for (size_t j = 0; j < db->ver->n && !live; j++)
            live = db->ver->files[j]->meta.number == number && strstr(l->names[i], ".sst");
        if (!live) io_unlink(db->dir, l->names[i]);
    }
}

int recover(db_t *db) {
    listing l = {0};
    manifest m = {0};
    memtable *mem = mem_new();
    sst *fresh = NULL;
    int rc = cp_error(io_list(db->dir, see, &l));
    if (rc) goto out;
    if (l.n_logs) qsort(l.logs, l.n_logs, sizeof *l.logs, by_number);
    rc = manifest_read(db->dir, &m);
    if (rc == CP_NOTFOUND) {
        /* The first manifest comes before the first log, so data without a
         * manifest means the manifest was lost. */
        rc = l.n_names ? CP_CORRUPT : CP_OK;
        m = (manifest){.next_seq = 1, .next_file = 1, .log_floor = 1};
    }
    if (rc) goto out;
    db->flushed_seq = m.next_seq;
    db->log_floor = m.log_floor;
    db->next_file = m.next_file > l.max ? m.next_file : l.max + 1;
    if ((rc = replay_logs(db, &l, mem))) goto out;

    db->ver = version_new(m.n_files + 1);
    if (mem_count(mem)) {
        if ((rc = write_memtable(db, mem, db->next_file++, &fresh))) goto out;
        db->ver->files[db->ver->n++] = fresh;
        db->ver->n0++;
    }
    for (size_t i = 0; i < m.n_files; i++) {
        sst *s;
        if ((rc = sst_open(&s, db->dir, &m.files[i]))) goto out;
        db->ver->files[db->ver->n++] = s;
        if (s->meta.level == 0) db->ver->n0++;
    }
    /* This manifest retires every old log, torn or not. Its directory sync also
     * settles any rename the last process left unsynced. */
    db->flushed_seq = db->next_seq;
    db->log_floor = db->next_file;
    if ((rc = save_manifest(db, db->ver, db->flushed_seq, db->log_floor))) goto out;
    if ((rc = new_log(db))) goto out;
    delete_unlisted(db, &l);
out:
    mem_unref(mem);
    manifest_free(&m);
    free(l.names), free(l.logs);
    return rc;
}
