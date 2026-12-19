/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The packer: zig build pack -- <command> ...
 *
 *   create <pack> <directory>   put a directory into a pack
 *   update <pack> <directory>   put a directory over an existing pack
 *   list <pack>                 what is in one, and what it cost
 *   extract <pack> <directory>  take it back out
 *
 *   --key <hex>       seal with, or open with, these 32 bytes; the index is hidden
 *   --only <glob>     only the paths that match
 *   --store           store everything as it is, for a pack read without inflating
 *   --threads <n>     how many workers deflate (0: this thread alone)
 *
 * A pack is built by mounting the directory and reading it through the same
 * table a game uses, so everything the library says about paths is true of
 * what goes in. */
#define _CRT_RAND_S
#include "fluxion_jobs.h"
#include "fluxion_vfs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
# include <unistd.h>
#endif

#define S(s) (const uint8_t *)(s), strlen(s)

static void fail(const char *what, fx_vfs_status st) {
    fprintf(stderr, "fluxion-pack: %s: %s\n", what, fx_vfs_status_name(st));
    exit(1);
}

static void fresh_salt(uint8_t salt[16]) {
#if defined(_WIN32)
    for (int i = 0; i < 16; i += 4) {
        unsigned int r;
        if (rand_s(&r)) fail("random", FX_VFS_IO_ERROR);
        memcpy(salt + i, &r, 4);
    }
#else
    if (getentropy(salt, 16)) fail("random", FX_VFS_IO_ERROR);
#endif
}

/* Already compressed: deflating again buys nothing and costs every load. */
static fx_vfs_how how_for(const fx_vfs_name *n, bool store) {
    static const char *const packed[] = {".png", ".jpg", ".jpeg", ".gif", ".webp", ".ogg", ".mp3", ".flac", ".opus", ".mp4", ".zip", ".fxpk"};
    if (store) return FX_VFS_STORE;
    for (size_t i = 0; i < sizeof packed / sizeof *packed; i++) {
        size_t e = strlen(packed[i]);
        if (n->len >= e && !memcmp(n->bytes + n->len - e, packed[i], e)) return FX_VFS_STORE;
    }
    return FX_VFS_AUTO;
}

typedef struct options {
    const char *command, *pack, *dir, *only;
    uint8_t key[32];
    bool has_key, store;
    int threads;
} options;

/* Everything under dir that matches, added in batches of what fits. */
static void feed(fx_vfs_builder *b, const options *o, fx_jobs_jobs *jobs) {
    fx_vfs *files;
    fx_vfs_names *names = NULL;
    fx_vfs_status st;
    if ((st = fx_vfs_create(&files)) || (st = fx_vfs_mount_dir(files, S(""), S(o->dir), NULL, NULL)) ||
        (st = fx_vfs_list(files, S(o->only ? o->only : ""), &names)))
        fail(o->dir, st);
    fx_vfs_item *items = calloc(names->count + 1, sizeof *items);
    size_t held = 0, at = 0;
    for (size_t i = 0; i <= names->count; i++) {
        if (i < names->count) {
            const fx_vfs_name *n = &names->names[i];
            uint8_t *bytes;
            size_t size;
            if ((st = fx_vfs_read(files, n->bytes, n->len, UINT64_MAX, &bytes, &size))) fail("read", st);
            items[i] = (fx_vfs_item){n->bytes, n->len, bytes, size, how_for(n, o->store)};
            held += size;
        }
        /* A batch at a time, so a large tree is not all in memory at once. */
        if (i == names->count || held > ((size_t)256 << 20)) {
            size_t end = i < names->count ? i + 1 : i;
            if ((st = fx_vfs_builder_add_all(b, items + at, end - at, jobs))) fail("add", st);
            for (; at < end; at++) fx_vfs_free((void *)items[at].bytes);
            held = 0;
        }
    }
    printf("%zu files\n", names->count);
    free(items);
    fx_vfs_free(names);
    fx_vfs_destroy(files);
}

static void build(const options *o, const char *out, const fx_vfs_pack *from) {
    uint8_t salt[16];
    fx_vfs_builder_options bo = {0};
    if (o->has_key) fresh_salt(salt), bo.seal_key = o->key, bo.salt = salt;
    bo.from = from;
    fx_jobs_jobs *jobs = NULL;
    fx_jobs_options jo;
    fx_jobs_options_init(&jo);
    if (o->threads >= 0) jo.workers = (uint32_t)o->threads;
    if (jo.workers && fx_jobs_create(&jo, &jobs) != FX_JOBS_OK) jobs = NULL;
    fx_vfs_builder *b;
    fx_vfs_status st = fx_vfs_builder_create_file(S(out), &bo, &b);
    if (st) fail(out, st);
    feed(b, o, jobs);
    if ((st = fx_vfs_builder_finish(b))) fail("finish", st);
    fx_vfs_builder_destroy(b);
    fx_jobs_destroy(jobs);
}

static fx_vfs_pack *open_pack(const options *o) {
    fx_vfs_pack_options po = {false, o->has_key ? o->key : NULL, NULL};
    fx_vfs_pack *p;
    fx_vfs_status st = fx_vfs_pack_open(S(o->pack), &po, &p);
    if (st) fail(o->pack, st);
    return p;
}

static int usage(void) {
    fprintf(stderr, "usage: fluxion-pack create|update <pack> <directory> | list <pack> | extract <pack> <directory>\n"
                    "       [--key <64 hex digits>] [--only <glob>] [--store] [--threads <n>]\n");
    return 2;
}

int main(int argc, char **argv) {
    options o = {.threads = -1};
    const char *plain[3] = {0};
    int count = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *value = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--key") && value && strlen(value) == 64) {
            for (int k = 0; k < 32; k++) {
                unsigned v;
                if (sscanf(value + 2 * k, "%2x", &v) != 1) return usage();
                o.key[k] = (uint8_t)v;
            }
            o.has_key = true, i++;
        } else if (!strcmp(a, "--only") && value) {
            o.only = value, i++;
        } else if (!strcmp(a, "--threads") && value) {
            o.threads = atoi(value), i++;
        } else if (!strcmp(a, "--store")) {
            o.store = true;
        } else if (a[0] != '-' && count < 3) {
            plain[count++] = a;
        } else {
            return usage();
        }
    }
    o.command = plain[0], o.pack = plain[1], o.dir = plain[2];
    if (!o.command || !o.pack) return usage();

    if (!strcmp(o.command, "create") && o.dir) {
        build(&o, o.pack, NULL);
    } else if (!strcmp(o.command, "update") && o.dir) {
        /* Written beside the old one, which it replaces once it is whole. */
        char staging[4096];
        snprintf(staging, sizeof staging, "%s.new", o.pack);
        fx_vfs_pack *old = open_pack(&o);
        options over = o;
        build(&over, staging, old);
        fx_vfs_pack_close(old);
        remove(o.pack);
        if (rename(staging, o.pack)) fail("rename", FX_VFS_IO_ERROR);
    } else if (!strcmp(o.command, "list")) {
        fx_vfs_pack *p = open_pack(&o);
        uint64_t size = 0, stored = 0;
        for (size_t i = 0; i < fx_vfs_pack_count(p); i++) {
            fx_vfs_pack_entry e;
            fx_vfs_pack_entry_at(p, i, &e);
            printf("%10llu %10llu %s %.*s\n", (unsigned long long)e.size, (unsigned long long)e.stored, e.compression ? "deflated" : "stored  ",
                   (int)e.path_len, (const char *)e.path);
            size += e.size, stored += e.stored;
        }
        printf("%zu entries, %llu bytes in %llu\n", fx_vfs_pack_count(p), (unsigned long long)size, (unsigned long long)stored);
        fx_vfs_pack_close(p);
    } else if (!strcmp(o.command, "extract") && o.dir) {
        fx_vfs_pack *p = open_pack(&o);
        fx_vfs_source source;
        fx_vfs_pack_source(p, &source);
        fx_vfs *out;
        fx_vfs_dir_options writable = {true, false};
        fx_vfs_status st;
        if ((st = fx_vfs_create(&out)) || (st = fx_vfs_mount_dir(out, S(""), S(o.dir), &writable, NULL))) fail(o.dir, st);
        for (size_t i = 0; i < fx_vfs_pack_count(p); i++) {
            fx_vfs_pack_entry e;
            uint8_t *bytes;
            size_t size;
            fx_vfs_pack_entry_at(p, i, &e);
            if (o.only && !fx_vfs_glob_match(S(o.only), e.path, e.path_len)) continue;
            if ((st = source.vtable->read(source.self, e.path, e.path_len, UINT64_MAX, &bytes, &size)) ||
                (st = fx_vfs_write(out, e.path, e.path_len, bytes, size)))
                fail("extract", st);
            fx_vfs_free(bytes);
        }
        fx_vfs_destroy(out);
        fx_vfs_pack_close(p);
    } else {
        return usage();
    }
    return 0;
}
