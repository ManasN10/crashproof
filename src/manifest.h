/* The list of live files, rewritten whole on every change:
 *   magic u32 | version u32 | next_sequence u64 | next_file u64 | log_floor u64 |
 *   file count u32 | per file: number u64, level u8, size u64, smallest, largest | crc32c u32
 * Keys are length u32 | bytes. Every write numbered below next_sequence is in
 * a listed file. Logs numbered below log_floor are no longer needed. */
#ifndef CP_MANIFEST_H
#define CP_MANIFEST_H

#include "sstable.h"

#define MANIFEST_NAME "MANIFEST"
#define MANIFEST_TMP "MANIFEST.tmp"

typedef struct {
    uint64_t next_seq, next_file, log_floor;
    file_meta *files;
    size_t n_files;
} manifest;

void manifest_encode(buf *out, const manifest *m);
int manifest_decode(const uint8_t *p, size_t len, manifest *out);
void manifest_free(manifest *m);

/* Replaces the manifest so that a crash leaves the old or the new one. On
 * failure *sync_failed says whether the store must stop writing for good. */
int manifest_write(const char *dir, const manifest *m, bool *sync_failed);
/* CP_NOTFOUND if there is none. */
int manifest_read(const char *dir, manifest *out);
int read_file(const char *dir, const char *name, buf *out);

#endif
