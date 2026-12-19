/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* Reading assets through the mount table, timed: two thousand small files
 * and sixteen large ones, from a directory, a pack kept open, and a mapped
 * pack; opening, finding and listing; building and opening a pack; and a
 * watch, both quiet and noticing a write.
 *
 *   zig build bench                              timings, printed
 *   zig build bench -- --out vfs.json            and written as fluxion-bench-v1
 *   zig build bench -- --only pack               the cases whose name has this in it
 *   zig build bench -- --tmp DIR                 where the assets are written (default: TEMP)
 *   zig build bench -- --rounds 15               more rounds (9 by default)
 *
 * The assets are made from a fixed seed: half text-like and compressible,
 * half noise like an already-compressed picture or sound. Reads after the
 * first come from the system's file cache, which is what a game sees for
 * assets it has touched. Each round repeats the operation until it has taken
 * at least 30 ms; the median and 95th percentile of the rounds are kept. */
#include "fluxion_jobs.h"
#include "fluxion_vfs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
# define WIN32_LEAN_AND_MEAN
# include <windows.h>
static uint64_t now_ns(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (uint64_t)((double)t.QuadPart * 1e9 / (double)f.QuadPart);
}
#else
# include <time.h>
static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}
#endif

#define SMALL 2000
#define LARGE 16
#define ALL (SMALL + LARGE)
#define LIMIT ((uint64_t)64 << 20)
#define S(s) (const uint8_t *)(s), strlen(s)
#define TRY(x)                                                                                                                             \
    do {                                                                                                                                   \
        fx_vfs_status st_ = (x);                                                                                                           \
        if (st_) {                                                                                                                         \
            fprintf(stderr, "%s:%d: %s: %s\n", __FILE__, __LINE__, #x, fx_vfs_status_name(st_));                                          \
            exit(1);                                                                                                                       \
        }                                                                                                                                  \
    } while (0)

typedef struct asset {
    char path[64];
    uint8_t *bytes;
    size_t len;
} asset;

static asset assets[ALL];
static asset *small = assets, *large = assets + SMALL;
static fx_vfs_item items[ALL], stored_items[ALL];
static volatile uint64_t sink;

/* ------------------------------------------------------------------ assets */

static uint64_t rng = 0x5eedf115;
static uint64_t next(void) {
    rng ^= rng >> 12, rng ^= rng << 25, rng ^= rng >> 27;
    return rng * 0x2545F4914F6CDD1Dull;
}

static void fill(uint8_t *bytes, size_t len, int text) {
    static const char *const words[] = {"position", "rotation", "\"name\": ", "true", "false", "0.5", "1.0", "texture", "{ ",
                                        " }", ",\n  ", "uniform", "vec3", "return", "local", "function", "end\n"};
    for (size_t at = 0; at < len;) {
        if (!text) {
            bytes[at++] = (uint8_t)(next() >> 24);
            continue;
        }
        const char *w = words[next() % 17];
        size_t n = strlen(w) < len - at ? strlen(w) : len - at;
        memcpy(bytes + at, w, n);
        at += n;
    }
}

static void make_assets(void) {
    static const struct {
        const char *dir, *ext;
        int text;
    } kinds[] = {{"textures/ui", "png", 0}, {"textures/world", "png", 0}, {"sounds/sfx", "ogg", 0}, {"data/items", "json", 1},
                 {"scripts", "lua", 1},     {"shaders", "glsl", 1},       {"levels/props", "prefab", 1}};
    for (int k = 0; k < SMALL; k++) {
        asset *a = &small[k];
        a->len = 256 + next() % (next() % 8 == 0 ? 16 * 1024 : 4 * 1024);
        a->bytes = malloc(a->len);
        fill(a->bytes, a->len, kinds[k % 7].text);
        snprintf(a->path, sizeof a->path, "%s/asset_%04d.%s", kinds[k % 7].dir, k, kinds[k % 7].ext);
    }
    for (int k = 0; k < LARGE; k++) {
        asset *a = &large[k];
        a->len = 1 << 20;
        a->bytes = malloc(a->len);
        fill(a->bytes, a->len, k % 2 == 0);
        snprintf(a->path, sizeof a->path, "%s/large_%02d.%s", k % 2 == 0 ? "levels" : "music", k, k % 2 == 0 ? "level" : "ogg");
    }
    for (int k = 0; k < ALL; k++) {
        size_t n = strlen(assets[k].path);
        int stores = n > 4 && (!strcmp(assets[k].path + n - 4, ".png") || !strcmp(assets[k].path + n - 4, ".ogg"));
        items[k] = (fx_vfs_item){S(assets[k].path), assets[k].bytes, assets[k].len, stores ? FX_VFS_STORE : FX_VFS_AUTO};
        stored_items[k] = items[k], stored_items[k].how = FX_VFS_STORE;
    }
}

/* ------------------------------------------------------------------ the harness */

typedef struct result {
    const char *name;
    uint64_t median, p95, bytes, items, iters;
} result;

static result results[64];
static int result_count, rounds = 9;
static const char *only;

typedef void (*bench_fn)(void *context);

static void print_ns(uint64_t ns) {
    if (ns < 10000) printf("%9llu ns", (unsigned long long)ns);
    else if (ns < 10000000) printf("%9.2f us", ns / 1e3);
    else printf("%9.2f ms", ns / 1e6);
}

static int by_value(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static void run(const char *name, uint64_t bytes, uint64_t count, bench_fn f, void *context) {
    if (only && !strstr(name, only)) return;
    f(context);
    uint64_t reps = 1;
    for (;;) {
        uint64_t t = now_ns();
        for (uint64_t i = 0; i < reps; i++) f(context);
        uint64_t took = now_ns() - t;
        if (took >= 30000000) break;
        reps = took == 0 ? reps * 16 : (reps + 1 > reps * 30000000 / took + reps / 8 ? reps + 1 : reps * 30000000 / took + reps / 8);
    }
    uint64_t samples[64];
    for (int r = 0; r < rounds; r++) {
        uint64_t t = now_ns();
        for (uint64_t i = 0; i < reps; i++) f(context);
        samples[r] = (now_ns() - t) / reps;
    }
    qsort(samples, (size_t)rounds, sizeof *samples, by_value);
    int p95 = (rounds * 95 + 99) / 100 - 1;
    result r = {name, samples[rounds / 2], samples[p95 < rounds - 1 ? p95 : rounds - 1], bytes, count, reps * (uint64_t)rounds};
    results[result_count++] = r;
    double mbs = r.bytes / (1024.0 * 1024.0) / ((r.median ? r.median : 1) / 1e9);
    printf("%-40s", name);
    print_ns(r.median), print_ns(r.p95);
    printf("%10.1f%7.1f%%\n", mbs, 100.0 * (double)(r.p95 - r.median) / (double)(r.median ? r.median : 1));
    fflush(stdout);
}

static void write_json(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "{\"schema\": \"fluxion-bench-v1\", \"lib\": \"vfs\", \"machine\": {\"arch\": \"%s\", \"os\": \"%s\"}, \"optimize\": \"fast\", \"rounds\": %d,\n \"results\": [\n",
#if defined(__x86_64__) || defined(_M_X64)
            "x86_64",
#else
            "other",
#endif
#if defined(_WIN32)
            "windows",
#else
            "posix",
#endif
            rounds);
    for (int k = 0; k < result_count; k++) {
        const result *r = &results[k];
        double secs = (r->median ? r->median : 1) / 1e9;
        fprintf(f, "  {\"lib\": \"vfs\", \"case\": \"%s\", \"better\": \"lower\", \"ns_median\": %llu, \"ns_p95\": %llu, \"bytes\": %llu, \"iters\": %llu, \"extra\": {\"spread_pct\": %.2f, \"ops_s\": %.2f",
                r->name, (unsigned long long)r->median, (unsigned long long)r->p95, (unsigned long long)r->bytes, (unsigned long long)r->iters,
                100.0 * (double)(r->p95 - r->median) / (double)(r->median ? r->median : 1), 1 / secs);
        if (r->bytes) fprintf(f, ", \"mb_s\": %.2f", r->bytes / (1024.0 * 1024.0) / secs);
        if (r->items) fprintf(f, ", \"items\": %llu, \"items_s\": %.2f", (unsigned long long)r->items, r->items / secs);
        fprintf(f, "}}%s\n", k + 1 < result_count ? "," : "");
    }
    fprintf(f, " ]}\n");
    fclose(f);
    printf("wrote %s\n", path);
}

/* ------------------------------------------------------------------ the cases */

typedef struct reading {
    fx_vfs *files;
    const asset *set;
    size_t count;
} reading;

static void read_all(void *context) {
    reading *r = context;
    for (size_t i = 0; i < r->count; i++) {
        uint8_t *bytes;
        size_t size;
        TRY(fx_vfs_read(r->files, S(r->set[i].path), LIMIT, &bytes, &size));
        if (size != r->set[i].len) exit(2);
        sink += bytes[size / 2];
        fx_vfs_free(bytes);
    }
}

static void read_into_all(void *context) {
    reading *r = context;
    static uint8_t buffer[1 << 20];
    for (size_t i = 0; i < r->count; i++) {
        size_t size;
        TRY(fx_vfs_read_into(r->files, S(r->set[i].path), buffer, sizeof buffer, &size));
        if (size != r->set[i].len) exit(2);
        sink += buffer[size / 2];
    }
}

static void stream_all(void *context) {
    reading *r = context;
    static uint8_t piece[64 * 1024];
    for (size_t i = 0; i < r->count; i++) {
        fx_vfs_stream *s;
        TRY(fx_vfs_open(r->files, S(r->set[i].path), &s));
        size_t total = 0, n;
        do {
            TRY(fx_vfs_stream_read(s, piece, sizeof piece, &n));
            sink += piece[0], total += n;
        } while (n);
        fx_vfs_stream_close(s);
        if (total != r->set[i].len) exit(2);
    }
}

static void pieces_all(void *context) {
    reading *r = context;
    for (size_t i = 0; i < r->count; i++) {
        fx_vfs_stream *s;
        TRY(fx_vfs_open(r->files, S(r->set[i].path), &s));
        size_t total = 0, n;
        const uint8_t *piece;
        do {
            TRY(fx_vfs_stream_next(s, &piece, &n));
            if (n) sink += piece[0], total += n;
        } while (n);
        fx_vfs_stream_close(s);
        if (total != r->set[i].len) exit(2);
    }
}

static void open_close_all(void *context) {
    reading *r = context;
    for (size_t i = 0; i < r->count; i++) {
        fx_vfs_stream *s;
        TRY(fx_vfs_open(r->files, S(r->set[i].path), &s));
        sink += fx_vfs_stream_size(s);
        fx_vfs_stream_close(s);
    }
}

static void slice_all(void *context) {
    const fx_vfs_pack *p = context;
    uint64_t sum = 0;
    for (size_t i = 0; i < ALL; i++) {
        const uint8_t *bytes;
        size_t len;
        if (!fx_vfs_pack_slice(p, S(assets[i].path), &bytes, &len)) exit(2);
        sum += bytes[len / 2];
    }
    sink += sum;
}

typedef struct finding {
    fx_vfs *files;
    const char *path;
} finding;

static void locate(void *context) {
    finding *f = context;
    fx_vfs_mount_id id;
    bool found;
    TRY(fx_vfs_locate(f->files, S(f->path), &id, NULL, &found));
    if (!found) exit(2);
    sink += id;
}

static void locate_missing(void *context) {
    if (fx_vfs_exists(context, S("textures/ui/no_such_icon.png"))) exit(2);
}

static void normalize_all(void *context) {
    (void)context;
    uint8_t buf[FX_VFS_PATH_MAX];
    size_t total = 0, n;
    for (size_t i = 0; i < ALL; i++) {
        TRY(fx_vfs_path_normalize(buf, sizeof buf, S(assets[i].path), FX_VFS_PORTABLE, &n));
        total += n;
    }
    sink += total;
}

static void list(void *context) {
    finding *f = context;
    fx_vfs_names *names;
    TRY(fx_vfs_list(f->files, S(f->path), &names));
    sink += names->count;
    fx_vfs_free(names);
}

typedef struct building {
    const fx_vfs_item *items;
    fx_jobs_jobs *jobs;
} building;

static void build_pack(void *context) {
    building *b = context;
    fx_vfs_builder *builder;
    uint8_t *bytes;
    size_t len;
    TRY(fx_vfs_builder_create(NULL, &builder));
    TRY(fx_vfs_builder_add_all(builder, b->items, ALL, b->jobs));
    TRY(fx_vfs_builder_finish(builder));
    TRY(fx_vfs_builder_take(builder, &bytes, &len));
    fx_vfs_builder_destroy(builder);
    sink += bytes[len / 2];
    fx_vfs_free(bytes);
}

typedef struct opening {
    const char *path;
    bool mapped;
} opening;

static void open_pack(void *context) {
    opening *o = context;
    fx_vfs_pack *p;
    TRY(o->mapped ? fx_vfs_pack_map(S(o->path), NULL, &p) : fx_vfs_pack_open(S(o->path), NULL, &p));
    sink += fx_vfs_pack_count(p);
    fx_vfs_pack_close(p);
}

typedef struct watching {
    fx_vfs_watch *watch;
    fx_vfs *files;
    const char *path;
    bool flip;
} watching;

static void poll_quiet(void *context) {
    watching *w = context;
    const fx_vfs_change *changes;
    size_t count;
    TRY(fx_vfs_watch_poll(w->watch, w->files, &changes, &count));
    if (count) exit(3);
}

static void write_and_wait(void *context) {
    watching *w = context;
    w->flip = !w->flip;
    const char *text = w->flip ? "{\"version\": 2}\n" : "{\"version\": 10}\n";
    /* A scanner or an indexer may hold the file a moment after it changed. */
    fx_vfs_status st;
    for (int tries = 0; (st = fx_vfs_write(w->files, S(w->path), (const uint8_t *)text, strlen(text))) && tries < 1000; tries++) {}
    TRY(st);
    for (int polls = 0; polls < 1000000; polls++) {
        const fx_vfs_change *changes;
        size_t count;
        TRY(fx_vfs_watch_poll(w->watch, w->files, &changes, &count));
        for (size_t i = 0; i < count; i++)
            if (changes[i].len == strlen(w->path) && !memcmp(changes[i].path, w->path, changes[i].len)) return;
    }
    exit(4);
}

static char *join(const char *a, const char *b) {
    char *out = malloc(strlen(a) + strlen(b) + 2);
    sprintf(out, "%s/%s", a, b);
    return out;
}

int main(int argc, char **argv) {
    const char *tmp = getenv("TEMP") ? getenv("TEMP") : getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", *out_path = NULL;
    for (int i = 1; i < argc; i++) {
        const char *value = i + 1 < argc ? argv[i + 1] : "";
        if (!strcmp(argv[i], "--out")) out_path = value, i++;
        else if (!strcmp(argv[i], "--tmp")) tmp = value, i++;
        else if (!strcmp(argv[i], "--only")) only = value, i++;
        else if (!strcmp(argv[i], "--rounds")) rounds = atoi(value), i++;
        else if (!strcmp(argv[i], "--quick")) rounds = 5;
        else {
            fprintf(stderr, "unknown argument: %s\n", argv[i]);
            return 1;
        }
    }
    if (rounds < 1) rounds = 1;
    if (rounds > 64) rounds = 64;

    make_assets();
    uint64_t small_bytes = 0, large_bytes = 0;
    for (int k = 0; k < SMALL; k++) small_bytes += small[k].len;
    for (int k = 0; k < LARGE; k++) large_bytes += large[k].len;

    /* The tree, written through a mount of its parent. */
    char *root = join(tmp, "fluxion-vfs-bench");
    fx_vfs *scratch;
    fx_vfs_dir_options writable = {true, false};
    TRY(fx_vfs_create(&scratch));
    fx_vfs_set_rules(scratch, FX_VFS_LAX);
    TRY(fx_vfs_mount_dir(scratch, S(""), S(tmp), &writable, NULL));
    char sub[256];
    for (int k = 0; k < ALL; k++) {
        snprintf(sub, sizeof sub, "fluxion-vfs-bench/assets/%s", assets[k].path);
        TRY(fx_vfs_write(scratch, S(sub), assets[k].bytes, assets[k].len));
    }
    for (int k = 0; k < 20; k++) {
        snprintf(sub, sizeof sub, "fluxion-vfs-bench/patch/%s", assets[k].path);
        TRY(fx_vfs_write(scratch, S(sub), assets[k].bytes, assets[k].len));
    }
    TRY(fx_vfs_write(scratch, S("fluxion-vfs-bench/saves/README"), (const uint8_t *)"saves", 5));
    uint8_t *pack_bytes, *stored_bytes;
    size_t pack_len, stored_len;
    TRY(fx_vfs_build(items, ALL, NULL, &pack_bytes, &pack_len));
    TRY(fx_vfs_build(stored_items, ALL, NULL, &stored_bytes, &stored_len));
    TRY(fx_vfs_write(scratch, S("fluxion-vfs-bench/assets.fxpk"), pack_bytes, pack_len));
    TRY(fx_vfs_write(scratch, S("fluxion-vfs-bench/assets-stored.fxpk"), stored_bytes, stored_len));
    char *assets_dir = join(root, "assets"), *patch_dir = join(root, "patch"), *saves_dir = join(root, "saves");
    char *pack_path = join(root, "assets.fxpk"), *stored_path = join(root, "assets-stored.fxpk");

    printf("%-40s%12s%12s%10s%8s\n", "case", "median", "p95", "MB/s", "spread");
    {
        fx_vfs *dir, *pack, *mapped, *unverified, *stored;
        fx_vfs_pack_options skip = {true, NULL, NULL};
        TRY(fx_vfs_create(&dir));
        TRY(fx_vfs_create(&pack));
        TRY(fx_vfs_create(&mapped));
        TRY(fx_vfs_create(&unverified));
        TRY(fx_vfs_create(&stored));
        TRY(fx_vfs_mount_dir(dir, S(""), S(assets_dir), NULL, NULL));
        TRY(fx_vfs_mount_pack(pack, S(""), S(pack_path), NULL, NULL));
        TRY(fx_vfs_mount_mapped_pack(mapped, S(""), S(pack_path), NULL, NULL));
        TRY(fx_vfs_mount_mapped_pack(unverified, S(""), S(pack_path), &skip, NULL));
        TRY(fx_vfs_mount_mapped_pack(stored, S(""), S(stored_path), NULL, NULL));
        reading r[][2] = {{{dir, small, SMALL}, {dir, large, LARGE}},
                          {{pack, small, SMALL}, {pack, large, LARGE}},
                          {{mapped, small, SMALL}, {mapped, large, LARGE}},
                          {{unverified, small, SMALL}, {unverified, large, LARGE}},
                          {{stored, small, SMALL}, {stored, large, LARGE}}};
        run("dir-read-2000-small", small_bytes, SMALL, read_all, &r[0][0]);
        run("pack-read-2000-small", small_bytes, SMALL, read_all, &r[1][0]);
        run("mapped-pack-read-2000-small", small_bytes, SMALL, read_all, &r[2][0]);
        run("mapped-pack-read-2000-small-no-verify", small_bytes, SMALL, read_all, &r[3][0]);
        run("mapped-stored-pack-read-2000-small", small_bytes, SMALL, read_all, &r[4][0]);
        run("mapped-pack-read-into-2000-small", small_bytes, SMALL, read_into_all, &r[2][0]);
        run("dir-read-16-large", large_bytes, LARGE, read_all, &r[0][1]);
        run("pack-read-16-large", large_bytes, LARGE, read_all, &r[1][1]);
        run("mapped-pack-read-16-large", large_bytes, LARGE, read_all, &r[2][1]);
        run("mapped-pack-read-16-large-no-verify", large_bytes, LARGE, read_all, &r[3][1]);
        run("mapped-stored-pack-read-16-large", large_bytes, LARGE, read_all, &r[4][1]);
        run("dir-stream-16-large-64k", large_bytes, LARGE, stream_all, &r[0][1]);
        run("pack-stream-16-large-64k", large_bytes, LARGE, stream_all, &r[1][1]);
        run("mapped-pack-stream-16-large-64k", large_bytes, LARGE, stream_all, &r[2][1]);
        run("mapped-stored-pack-pieces-16-large", large_bytes, LARGE, pieces_all, &r[4][1]);
        run("dir-open-close-2000-small", 0, SMALL, open_close_all, &r[0][0]);
        run("mapped-pack-open-close-2000-small", 0, SMALL, open_close_all, &r[2][0]);
        fx_vfs_destroy(dir), fx_vfs_destroy(pack), fx_vfs_destroy(mapped), fx_vfs_destroy(unverified), fx_vfs_destroy(stored);
    }
    {
        fx_vfs_pack *p;
        TRY(fx_vfs_pack_map(S(stored_path), NULL, &p));
        run("mapped-stored-pack-slice-2016", small_bytes + large_bytes, ALL, slice_all, p);
        fx_vfs_pack_close(p);
    }
    {
        fx_vfs *files;
        fx_vfs_dir_options save = {true, false};
        TRY(fx_vfs_create(&files));
        TRY(fx_vfs_mount_mapped_pack(files, S(""), S(pack_path), NULL, NULL));
        TRY(fx_vfs_mount_dir(files, S(""), S(patch_dir), NULL, NULL));
        TRY(fx_vfs_mount_dir(files, S("save"), S(saves_dir), &save, NULL));
        finding in_pack = {files, small[SMALL - 1].path}, in_patch = {files, small[0].path}, all = {files, ""}, textures = {files, "textures/**"};
        reading through = {files, small, SMALL};
        run("locate-in-pack-under-patch-dir", 0, 1, locate, &in_pack);
        run("locate-in-patch-dir", 0, 1, locate, &in_patch);
        run("locate-missing", 0, 1, locate_missing, files);
        run("normalize-2016-paths", 0, ALL, normalize_all, NULL);
        run("list-all-2016", 0, ALL, list, &all);
        run("list-glob-textures", 0, 1, list, &textures);
        run("read-2000-small-through-3-mounts", small_bytes, SMALL, read_all, &through);
        fx_vfs_destroy(files);
    }
    {
        fx_jobs_jobs *jobs;
        fx_jobs_options o;
        fx_jobs_options_init(&o);
        if (fx_jobs_create(&o, &jobs) != FX_JOBS_OK) return 1;
        building automatic = {items, NULL}, as_is = {stored_items, NULL}, parallel = {items, jobs};
        run("pack-build-2016-auto", small_bytes + large_bytes, ALL, build_pack, &automatic);
        run("pack-build-2016-stored", small_bytes + large_bytes, ALL, build_pack, &as_is);
        run("pack-build-2016-auto-jobs", small_bytes + large_bytes, ALL, build_pack, &parallel);
        fx_jobs_destroy(jobs);
        opening file = {pack_path, false}, map = {pack_path, true};
        run("pack-open-file-index-2016", 0, ALL, open_pack, &file);
        run("pack-map-index-2016", 0, ALL, open_pack, &map);
    }
    {
        fx_vfs *files;
        fx_vfs_watch *watch;
        TRY(fx_vfs_create(&files));
        TRY(fx_vfs_mount_dir(files, S(""), S(assets_dir), &writable, NULL));
        TRY(fx_vfs_watch_create(&watch));
        for (int k = 0; k < SMALL; k++) TRY(fx_vfs_watch_add(watch, S(small[k].path)));
        const fx_vfs_change *changes;
        size_t count;
        TRY(fx_vfs_watch_poll(watch, files, &changes, &count));
        watching w = {watch, files, small[3].path, false};
        run("watch-poll-quiet-2000-stat", 0, SMALL, poll_quiet, &w);
        fx_vfs_watch_set_settle(watch, 0);
        run("watch-write-to-report-stat", 0, 1, write_and_wait, &w);
        if (fx_vfs_notify_supported()) {
            fx_vfs_notify *notify;
            TRY(fx_vfs_notify_create(&notify));
            TRY(fx_vfs_notify_add(notify, S(assets_dir)));
            fx_vfs_watch_use_notify(watch, notify);
            fx_vfs_watch_set_settle(watch, 100000000);
            TRY(fx_vfs_watch_poll(watch, files, &changes, &count));
            run("watch-poll-quiet-2000-notify", 0, SMALL, poll_quiet, &w);
            fx_vfs_watch_set_settle(watch, 0);
            run("watch-write-to-report-notify", 0, 1, write_and_wait, &w);
            fx_vfs_watch_destroy(watch);
            fx_vfs_notify_destroy(notify);
        } else {
            fx_vfs_watch_destroy(watch);
        }
        fx_vfs_destroy(files);
    }
    printf("\nassets: %d small, %llu bytes; %d large, %llu bytes; pack %zu bytes (%zu stored)\n", SMALL, (unsigned long long)small_bytes, LARGE,
           (unsigned long long)large_bytes, pack_len, stored_len);
    if (out_path) write_json(out_path);

    /* The files go; the folders stay for the next run. */
    for (int k = 0; k < ALL; k++) {
        snprintf(sub, sizeof sub, "fluxion-vfs-bench/assets/%s", assets[k].path);
        fx_vfs_remove(scratch, S(sub));
    }
    for (int k = 0; k < 20; k++) {
        snprintf(sub, sizeof sub, "fluxion-vfs-bench/patch/%s", assets[k].path);
        fx_vfs_remove(scratch, S(sub));
    }
    fx_vfs_remove(scratch, S("fluxion-vfs-bench/assets.fxpk"));
    fx_vfs_remove(scratch, S("fluxion-vfs-bench/assets-stored.fxpk"));
    fx_vfs_destroy(scratch);
    fx_vfs_free(pack_bytes), fx_vfs_free(stored_bytes);
    return 0;
}
