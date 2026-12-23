/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The C API from C: paths, packs the Zig library made and packs made here,
 * sealed and signed, the mount table, streams, and the watch.
 *
 *   fluxion-vfs-c-tests DATA_DIR [WORK_DIR]
 *
 * DATA_DIR holds the Zig library's packs; WORK_DIR (TEMP by default) gets a
 * folder of scratch files, and this build's packs of the same entries, for
 * the Zig reader to check in turn. */
#include "fluxion_test.h"
#include "fluxion_jobs.h"
#include "fluxion_vfs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
# define WIN32_LEAN_AND_MEAN
# include <windows.h>
# define nap() Sleep(20)
#else
# include <time.h>
# define nap() nanosleep(&(struct timespec){0, 20000000}, NULL)
#endif

#define S(s) (const uint8_t *)(s), strlen(s)

static fx_vfs_status norm(const char *in, fx_vfs_rules rules, char *out) {
    size_t w = 0;
    fx_vfs_status st = fx_vfs_path_normalize((uint8_t *)out, FX_VFS_PATH_MAX, (const uint8_t *)in, strlen(in), rules, &w);
    out[st == FX_VFS_OK ? w : 0] = 0;
    return st;
}

static int is(const char *in, const char *want) {
    char out[FX_VFS_PATH_MAX + 1];
    return norm(in, FX_VFS_PORTABLE, out) == FX_VFS_OK && strcmp(out, want) == 0;
}

static void test_paths(void) {
    char out[FX_VFS_PATH_MAX + 1];
    FX_CHECK(fx_vfs_abi_version() == FX_VFS_ABI_VERSION);
    FX_CHECK(strcmp(fx_vfs_status_name(FX_VFS_DUPLICATE_PATH), "duplicate path") == 0);

    FX_CHECK(is("textures/ui/cursor.png", "textures/ui/cursor.png"));
    FX_CHECK(is("/textures/ui/cursor.png", "textures/ui/cursor.png"));
    FX_CHECK(is("textures//ui///cursor.png", "textures/ui/cursor.png"));
    FX_CHECK(is("textures/ui/../ui/cursor.png", "textures/ui/cursor.png"));
    FX_CHECK(is("./textures/./ui/cursor.png", "textures/ui/cursor.png"));
    FX_CHECK(is("textures\\ui/cursor.png/", "textures/ui/cursor.png"));
    FX_CHECK(is("ui/CONSOLE.png", "ui/CONSOLE.png"));
    FX_CHECK(is("ui/COM0.png", "ui/COM0.png"));

    FX_CHECK(norm("", FX_VFS_PORTABLE, out) == FX_VFS_EMPTY_PATH);
    FX_CHECK(norm("a/..", FX_VFS_PORTABLE, out) == FX_VFS_EMPTY_PATH);
    FX_CHECK(norm("../etc/passwd", FX_VFS_PORTABLE, out) == FX_VFS_ESCAPES_ROOT);
    FX_CHECK(norm("/../a", FX_VFS_PORTABLE, out) == FX_VFS_ESCAPES_ROOT);
    FX_CHECK(norm("a\xff" "b", FX_VFS_PORTABLE, out) == FX_VFS_NOT_UTF8);
    FX_CHECK(norm("textures/a:b.png", FX_VFS_PORTABLE, out) == FX_VFS_NOT_PORTABLE);
    FX_CHECK(norm("ui/nul.txt", FX_VFS_PORTABLE, out) == FX_VFS_NOT_PORTABLE);
    FX_CHECK(norm("trailing /a.png", FX_VFS_PORTABLE, out) == FX_VFS_NOT_PORTABLE);
    FX_CHECK(norm("ui/CON", FX_VFS_LAX, out) == FX_VFS_OK && strcmp(out, "ui/CON") == 0);

    uint8_t small[8];
    size_t w = 0;
    FX_CHECK(fx_vfs_path_normalize(small, sizeof small, S("textures/ui/cursor.png"), FX_VFS_PORTABLE, &w) == FX_VFS_PATH_TOO_LONG);
    FX_CHECK(fx_vfs_path_is_normal(S("a/b"), FX_VFS_PORTABLE));
    FX_CHECK(!fx_vfs_path_is_normal(S("/a/b"), FX_VFS_PORTABLE));
    FX_CHECK(!fx_vfs_path_is_normal(S("a/./b"), FX_VFS_LAX));
    FX_CHECK(!fx_vfs_path_is_normal(S("a\\b"), FX_VFS_LAX));

    FX_CHECK(fx_vfs_glob_match(S(""), S("any/thing")));
    FX_CHECK(fx_vfs_glob_match(S("ui/*.png"), S("ui/a.png")));
    FX_CHECK(!fx_vfs_glob_match(S("ui/*.png"), S("ui/x/a.png")));
    FX_CHECK(fx_vfs_glob_match(S("**/*.png"), S("ui/x/a.png")));

    uint8_t head[FX_VFS_PACK_HEADER_SIZE], flags = 0;
    fx_vfs_pack_write_header(head, FX_VFS_PACK_SEALED, NULL, NULL);
    FX_CHECK(memcmp(head, "FXPK\x02\x01", 6) == 0);
    FX_CHECK(fx_vfs_pack_check_header(head, &flags) == FX_VFS_OK && flags == FX_VFS_PACK_SEALED);
    head[5] = 0x80;
    FX_CHECK(fx_vfs_pack_check_header(head, &flags) == FX_VFS_UNSUPPORTED_PACK);
    uint8_t foot[FX_VFS_PACK_FOOTER_SIZE] = {0};
    uint64_t at = 0;
    foot[FX_VFS_PACK_FOOTER_SIZE - 8] = 100;
    FX_CHECK(fx_vfs_pack_index_offset(foot, 300, &at) == FX_VFS_OK && at == 100);
    FX_CHECK(fx_vfs_pack_index_offset(foot, 150, &at) == FX_VFS_CORRUPT);
    FX_CHECK(fx_vfs_pack_chunk_count(0) == 0);
    FX_CHECK(fx_vfs_pack_chunk_count(FX_VFS_PACK_CHUNK_LEN + 1) == 2);
    FX_CHECK(fx_vfs_pack_chunk_size(FX_VFS_PACK_CHUNK_LEN + 5, 1) == 5);
}

/* ------------------------------------------------------------------ the reference entries */

/* The entries the Zig library's packs hold, made the same way from a seed. */
typedef struct spec {
    const char *path;
    size_t size;
    bool text;
    fx_vfs_how how;
    fx_vfs_compression zig;
} spec;

static const spec specs[] = {
    {"a/empty.txt", 0, true, FX_VFS_AUTO, FX_VFS_STORED},
    {"a/small.txt", 1000, true, FX_VFS_AUTO, FX_VFS_DEFLATED},
    {"b/random.bin", 5000, false, FX_VFS_STORE, FX_VFS_STORED},
    {"b/big.txt", 200000, true, FX_VFS_DEFLATE, FX_VFS_DEFLATED},
    {"b/big.bin", 70000, false, FX_VFS_AUTO, FX_VFS_STORED},
    {"c/exact.txt", 65536, true, FX_VFS_AUTO, FX_VFS_DEFLATED},
    {"d/\xc3\x9cnicode/n\xc3\xa9v.txt", 300, true, FX_VFS_STORE, FX_VFS_STORED},
};
#define SPECS (sizeof specs / sizeof *specs)

static uint8_t *made[SPECS];

static void fill(uint8_t *bytes, size_t len, uint64_t seed, bool text) {
    static const char *const words[] = {"position", "rotation", "\"name\": ", "true", "false", "0.5", "texture", "{ ", " }", ",\n  ", "return", "local"};
    uint64_t x = 0x9E3779B97F4A7C15ull ^ seed;
    for (size_t at = 0; at < len;) {
        x ^= x >> 12, x ^= x << 25, x ^= x >> 27;
        uint64_t r = x * 0x2545F4914F6CDD1Dull;
        if (text) {
            const char *w = words[r % 12];
            size_t n = strlen(w) < len - at ? strlen(w) : len - at;
            memcpy(bytes + at, w, n);
            at += n;
        } else {
            bytes[at++] = (uint8_t)(r >> 24);
        }
    }
}

static void counting(uint8_t *k, size_t n, uint8_t from) {
    for (size_t i = 0; i < n; i++) k[i] = (uint8_t)(from + i);
}

static uint8_t seal_key[32], salt[16], seed[32], public_key[32], other_key[32];

typedef struct variant {
    const char *name;
    bool sealed, shown, signs;
} variant;

static const variant variants[] = {
    {"plain.fxpk", false, false, false}, {"sealed.fxpk", true, true, false}, {"hidden.fxpk", true, false, false},
    {"signed.fxpk", false, false, true}, {"both.fxpk", true, false, true},
};

static fx_vfs_pack_options reader(const variant *v) {
    return (fx_vfs_pack_options){false, v->sealed ? seal_key : NULL, v->signs ? public_key : NULL};
}

static fx_vfs_builder_options writer(const variant *v) {
    fx_vfs_builder_options o = {0};
    if (v->sealed) o.seal_key = seal_key, o.salt = salt, o.show_index = v->shown;
    if (v->signs) o.sign_seed = seed;
    return o;
}

static char *path_in(const char *dir, const char *name) {
    static char buf[8][1024];
    static int next;
    char *out = buf[next++ % 8];
    snprintf(out, sizeof buf[0], "%s/%s", dir, name);
    return out;
}

/* Every entry comes back as it went in: read whole, streamed a piece at a
 * time, and read in small bites. */
static void check_contents(fx_vfs_pack *p, bool from_zig) {
    fx_vfs_source source;
    fx_vfs_pack_source(p, &source);
    FX_CHECK(fx_vfs_pack_count(p) == SPECS);
    for (size_t i = 0; i < SPECS; i++) {
        size_t index = 0;
        fx_vfs_pack_entry e;
        FX_REQUIRE(fx_vfs_pack_find(p, S(specs[i].path), &index) && fx_vfs_pack_entry_at(p, index, &e));
        FX_CHECK(e.size == specs[i].size && e.chunks == fx_vfs_pack_chunk_count(specs[i].size));
        if (from_zig) FX_CHECK(e.compression == specs[i].zig);
        uint8_t *bytes = NULL;
        size_t size = 0;
        FX_CHECK(source.vtable->read(source.self, S(specs[i].path), UINT64_MAX, &bytes, &size) == FX_VFS_OK);
        FX_CHECK(size == specs[i].size && memcmp(bytes, made[i], size) == 0);
        fx_vfs_free(bytes);

        fx_vfs_stream *s;
        FX_REQUIRE(source.vtable->open(source.self, S(specs[i].path), &s) == FX_VFS_OK);
        FX_CHECK(fx_vfs_stream_size(s) == specs[i].size);
        size_t at = 0, len;
        const uint8_t *piece;
        while (fx_vfs_stream_next(s, &piece, &len) == FX_VFS_OK && len) {
            FX_CHECK(at + len <= specs[i].size && memcmp(piece, made[i] + at, len) == 0);
            at += len;
        }
        FX_CHECK(at == specs[i].size);
        fx_vfs_stream_close(s);

        FX_REQUIRE(source.vtable->open(source.self, S(specs[i].path), &s) == FX_VFS_OK);
        uint8_t bite[777];
        at = 0;
        while (fx_vfs_stream_read(s, bite, sizeof bite, &len) == FX_VFS_OK && len) {
            FX_CHECK(at + len <= specs[i].size && memcmp(bite, made[i] + at, len) == 0);
            at += len;
        }
        FX_CHECK(at == specs[i].size);
        fx_vfs_stream_close(s);
    }
    bool found;
    FX_CHECK(source.vtable->stat(source.self, S("a/none.txt"), NULL, &found) == FX_VFS_OK && !found);
}

static uint8_t *load(const char *path, size_t *len) {
    fx_vfs_map *m;
    if (fx_vfs_map_open(S(path), &m) != FX_VFS_OK) return NULL;
    const uint8_t *bytes = fx_vfs_map_bytes(m, len);
    uint8_t *copy = malloc(*len);
    memcpy(copy, bytes, *len);
    fx_vfs_map_close(m);
    return copy;
}

/* A pack, opened every way there is, and refused every way it should be. */
static void check_pack_file(const char *path, const variant *v, bool from_zig) {
    fx_vfs_pack_options o = reader(v);
    fx_vfs_pack *p;
    FX_REQUIRE(fx_vfs_pack_open(S(path), &o, &p) == FX_VFS_OK);
    check_contents(p, from_zig);
    fx_vfs_pack_close(p);
    FX_REQUIRE(fx_vfs_pack_map(S(path), &o, &p) == FX_VFS_OK);
    FX_CHECK(fx_vfs_pack_flags(p) == ((v->sealed ? FX_VFS_PACK_SEALED : 0) | (v->sealed && !v->shown ? FX_VFS_PACK_HIDDEN : 0) |
                                      (v->signs ? FX_VFS_PACK_SIGNED : 0)));
    check_contents(p, from_zig);
    fx_vfs_pack_close(p);

    size_t len = 0;
    uint8_t *bytes = load(path, &len);
    FX_REQUIRE(bytes);
    FX_REQUIRE(fx_vfs_pack_from_bytes(bytes, len, &o, &p) == FX_VFS_OK);
    check_contents(p, from_zig);
    const uint8_t *slice;
    size_t slice_len;
    FX_CHECK(fx_vfs_pack_slice(p, S("b/random.bin"), &slice, &slice_len) == !v->sealed);
    if (!v->sealed) FX_CHECK(slice_len == 5000 && memcmp(slice, made[2], 5000) == 0);
    fx_vfs_pack_close(p);

    fx_vfs_pack_options none = {0}, wrong = {false, other_key, NULL}, stranger = {false, o.key, other_key};
    if (v->sealed) {
        FX_CHECK(fx_vfs_pack_from_bytes(bytes, len, &none, &p) == FX_VFS_KEY_NEEDED);
        FX_CHECK(fx_vfs_pack_from_bytes(bytes, len, &wrong, &p) == FX_VFS_WRONG_KEY);
    }
    FX_CHECK(fx_vfs_pack_from_bytes(bytes, len, &stranger, &p) == FX_VFS_NOT_SIGNED);

    /* A byte of a chunk changed: refused when it is read. */
    bytes[FX_VFS_PACK_HEADER_SIZE + 3] ^= 1;
    FX_REQUIRE(fx_vfs_pack_from_bytes(bytes, len, &o, &p) == FX_VFS_OK);
    fx_vfs_source source;
    fx_vfs_pack_source(p, &source);
    size_t corrupt = 0;
    for (size_t i = 0; i < SPECS; i++) {
        uint8_t *got = NULL;
        size_t size;
        fx_vfs_status st = source.vtable->read(source.self, S(specs[i].path), UINT64_MAX, &got, &size);
        corrupt += st == FX_VFS_CORRUPT;
        fx_vfs_free(got);
    }
    FX_CHECK(corrupt == 1);
    fx_vfs_pack_close(p);
    bytes[FX_VFS_PACK_HEADER_SIZE + 3] ^= 1;

    /* A byte of the index changed: refused when the pack is opened, by the
     * checksum, the seal or the signature. */
    bytes[len - FX_VFS_PACK_FOOTER_SIZE - 6] ^= 1;
    FX_CHECK(fx_vfs_pack_from_bytes(bytes, len, &o, &p) == (v->signs ? FX_VFS_NOT_SIGNED : FX_VFS_CORRUPT));
    free(bytes);
}

static void test_reference_packs(const char *data_dir, const char *work_dir) {
    for (size_t i = 0; i < SPECS; i++) {
        made[i] = malloc(specs[i].size + 1);
        fill(made[i], specs[i].size, i + 1, specs[i].text);
    }
    counting(seal_key, 32, 0), counting(salt, 16, 0xA0), counting(seed, 32, 0x40), counting(other_key, 32, 0x77);
    fx_vfs_public_key(public_key, seed);
    static const uint8_t zig_public[32] = {0x25, 0x43, 0xb9, 0x2f, 0xf1, 0x09, 0x55, 0x11, 0x47, 0x6a, 0xdc, 0x83, 0x69, 0xdb, 0x6d, 0xdc,
                                           0x93, 0x36, 0x65, 0xa1, 0x19, 0x78, 0xdd, 0xa1, 0x40, 0x4e, 0xe1, 0x06, 0x6c, 0xa9, 0x55, 0x9d};
    FX_CHECK(memcmp(public_key, zig_public, 32) == 0);

    fx_vfs_item items[SPECS];
    for (size_t i = 0; i < SPECS; i++) items[i] = (fx_vfs_item){S(specs[i].path), made[i], specs[i].size, specs[i].how};
    for (size_t v = 0; v < sizeof variants / sizeof *variants; v++) {
        check_pack_file(path_in(data_dir, variants[v].name), &variants[v], true);

        /* The same entries packed here: what the Zig reader is given back. */
        fx_vfs_builder_options o = writer(&variants[v]);
        char name[64];
        snprintf(name, sizeof name, "c_%s", variants[v].name);
        const char *out = path_in(work_dir, name);
        fx_vfs_builder *b;
        FX_REQUIRE(fx_vfs_builder_create_file(S(out), &o, &b) == FX_VFS_OK);
        FX_CHECK(fx_vfs_builder_add_all(b, items, SPECS, NULL) == FX_VFS_OK);
        FX_CHECK(fx_vfs_builder_finish(b) == FX_VFS_OK);
        fx_vfs_builder_destroy(b);
        check_pack_file(out, &variants[v], false);
    }
}

/* ------------------------------------------------------------------ building */

static void test_builder(void) {
    fx_vfs_builder *b;
    FX_REQUIRE(fx_vfs_builder_create(NULL, &b) == FX_VFS_OK);
    FX_CHECK(fx_vfs_builder_add(b, S("ui/a.png"), (const uint8_t *)"aaaa", 4, FX_VFS_STORE) == FX_VFS_OK);
    FX_CHECK(fx_vfs_builder_add(b, S("/ui//a.png"), (const uint8_t *)"bbbb", 4, FX_VFS_STORE) == FX_VFS_DUPLICATE_PATH);
    FX_CHECK(fx_vfs_builder_add(b, S("../a.png"), (const uint8_t *)"x", 1, FX_VFS_STORE) == FX_VFS_ESCAPES_ROOT);
    FX_CHECK(fx_vfs_builder_add(b, S("gone.txt"), (const uint8_t *)"x", 1, FX_VFS_AUTO) == FX_VFS_OK);
    FX_CHECK(fx_vfs_builder_remove(b, S("gone.txt")) == FX_VFS_OK);
    FX_CHECK(fx_vfs_builder_add(b, S("gone.txt"), (const uint8_t *)"back", 4, FX_VFS_STORE) == FX_VFS_OK);
    FX_CHECK(fx_vfs_builder_add_all(b, NULL, 0, NULL) == FX_VFS_OK);
    /* A duplicate in a batch: everything before it is in, nothing after. */
    fx_vfs_item batch[3] = {{S("one.txt"), (const uint8_t *)"1", 1, FX_VFS_AUTO},
                            {S("ui/a.png"), (const uint8_t *)"2", 1, FX_VFS_AUTO},
                            {S("three.txt"), (const uint8_t *)"3", 1, FX_VFS_AUTO}};
    FX_CHECK(fx_vfs_builder_add_all(b, batch, 3, NULL) == FX_VFS_DUPLICATE_PATH);
    FX_CHECK(fx_vfs_builder_finish(b) == FX_VFS_OK);
    FX_CHECK(fx_vfs_builder_add(b, S("late.txt"), (const uint8_t *)"x", 1, FX_VFS_AUTO) == FX_VFS_INVALID_ARGUMENT);
    uint8_t *bytes;
    size_t len;
    FX_REQUIRE(fx_vfs_builder_take(b, &bytes, &len) == FX_VFS_OK);
    fx_vfs_builder_destroy(b);

    fx_vfs_pack *p;
    FX_REQUIRE(fx_vfs_pack_from_bytes(bytes, len, NULL, &p) == FX_VFS_OK);
    FX_CHECK(fx_vfs_pack_count(p) == 3);
    fx_vfs_pack_entry e;
    const char *order[] = {"gone.txt", "one.txt", "ui/a.png"};
    for (size_t i = 0; i < 3; i++) FX_CHECK(fx_vfs_pack_entry_at(p, i, &e) && e.path_len == strlen(order[i]) && !memcmp(e.path, order[i], e.path_len));
    const uint8_t *slice;
    size_t n;
    FX_CHECK(fx_vfs_pack_slice(p, S("gone.txt"), &slice, &n) && n == 4 && !memcmp(slice, "back", 4));
    fx_vfs_pack_close(p);
    fx_vfs_free(bytes);

    /* Compression is kept only when it pays: noise is stored, text is not. */
    fx_vfs_item kinds[2] = {{S("noise.bin"), made[4], specs[4].size, FX_VFS_AUTO}, {S("text.txt"), made[3], specs[3].size, FX_VFS_AUTO}};
    FX_REQUIRE(fx_vfs_build(kinds, 2, NULL, &bytes, &len) == FX_VFS_OK);
    FX_REQUIRE(fx_vfs_pack_from_bytes(bytes, len, NULL, &p) == FX_VFS_OK);
    FX_CHECK(fx_vfs_pack_entry_at(p, 0, &e) && e.compression == FX_VFS_STORED && e.stored == e.size);
    FX_CHECK(fx_vfs_pack_entry_at(p, 1, &e) && e.compression == FX_VFS_DEFLATED && e.stored < e.size / 4);
    fx_vfs_pack_close(p);
    fx_vfs_free(bytes);

    /* On several threads, the same bytes as on one. */
    enum { MANY = 600 };
    static fx_vfs_item many[MANY];
    static char names[MANY][32];
    for (size_t i = 0; i < MANY; i++) {
        snprintf(names[i], sizeof names[i], "many/%04zu.txt", (MANY - i) * 7 % MANY);
        const spec *s = &specs[1 + i % (SPECS - 1)];
        many[i] = (fx_vfs_item){S(names[i]), made[s - specs], s->size, s->how};
    }
    fx_jobs_jobs *jobs;
    fx_jobs_options jo;
    fx_jobs_options_init(&jo);
    FX_REQUIRE(fx_jobs_create(&jo, &jobs) == FX_JOBS_OK);
    for (size_t v = 0; v < sizeof variants / sizeof *variants; v++) {
        fx_vfs_builder_options o = writer(&variants[v]);
        uint8_t *one, *several;
        size_t one_len, several_len;
        FX_REQUIRE(fx_vfs_build(many, MANY, &o, &one, &one_len) == FX_VFS_OK);
        FX_REQUIRE(fx_vfs_builder_create(&o, &b) == FX_VFS_OK);
        FX_CHECK(fx_vfs_builder_add_all(b, many, MANY, jobs) == FX_VFS_OK && fx_vfs_builder_finish(b) == FX_VFS_OK);
        FX_REQUIRE(fx_vfs_builder_take(b, &several, &several_len) == FX_VFS_OK);
        fx_vfs_builder_destroy(b);
        FX_CHECK(one_len == several_len && memcmp(one, several, one_len) == 0);

        /* Carried into a pack of every other kind, and still the bytes. */
        fx_vfs_pack_options ro = reader(&variants[v]);
        fx_vfs_pack *from;
        FX_REQUIRE(fx_vfs_pack_from_bytes(one, one_len, &ro, &from) == FX_VFS_OK);
        const variant *to = &variants[(v + 2) % (sizeof variants / sizeof *variants)];
        fx_vfs_builder_options co = writer(to);
        co.from = from;
        FX_REQUIRE(fx_vfs_builder_create(&co, &b) == FX_VFS_OK);
        FX_CHECK(fx_vfs_builder_remove(b, S(names[0])) == FX_VFS_OK);
        FX_CHECK(fx_vfs_builder_add(b, S(names[1]), (const uint8_t *)"x", 1, FX_VFS_AUTO) == FX_VFS_DUPLICATE_PATH);
        FX_CHECK(fx_vfs_builder_add(b, S(names[0]), (const uint8_t *)"new", 3, FX_VFS_AUTO) == FX_VFS_OK);
        FX_CHECK(fx_vfs_builder_finish(b) == FX_VFS_OK);
        FX_REQUIRE(fx_vfs_builder_take(b, &bytes, &len) == FX_VFS_OK);
        fx_vfs_builder_destroy(b);
        fx_vfs_pack_options to_read = reader(to);
        FX_REQUIRE(fx_vfs_pack_from_bytes(bytes, len, &to_read, &p) == FX_VFS_OK);
        FX_CHECK(fx_vfs_pack_count(p) == MANY);
        fx_vfs_source source;
        fx_vfs_pack_source(p, &source);
        for (size_t i = 0; i < MANY; i++) {
            uint8_t *got = NULL;
            size_t size = 0;
            FX_CHECK(source.vtable->read(source.self, S(names[i]), UINT64_MAX, &got, &size) == FX_VFS_OK);
            if (i == 0) FX_CHECK(size == 3 && !memcmp(got, "new", 3));
            else FX_CHECK(size == many[i].len && !memcmp(got, many[i].bytes, size));
            fx_vfs_free(got);
        }
        fx_vfs_pack_close(p);
        fx_vfs_pack_close(from);
        fx_vfs_free(bytes), fx_vfs_free(one), fx_vfs_free(several);
    }
    fx_jobs_destroy(jobs);
}

/* ------------------------------------------------------------------ the table */

static bool holds(fx_vfs *files, const char *path, const char *want) {
    uint8_t *bytes = NULL;
    size_t size = 0;
    bool same = fx_vfs_read(files, S(path), 1 << 20, &bytes, &size) == FX_VFS_OK && size == strlen(want) && !memcmp(bytes, want, size);
    fx_vfs_free(bytes);
    return same;
}

static bool lists(fx_vfs *files, const char *glob, const char *const *want, size_t count) {
    fx_vfs_names *names;
    if (fx_vfs_list(files, S(glob), &names) != FX_VFS_OK) return false;
    bool same = names->count == count;
    for (size_t i = 0; same && i < count; i++)
        same = names->names[i].len == strlen(want[i]) && !memcmp(names->names[i].bytes, want[i], names->names[i].len);
    if (!same)
        for (size_t i = 0; i < names->count; i++) fprintf(stderr, "  listed %.*s\n", (int)names->names[i].len, (const char *)names->names[i].bytes);
    fx_vfs_free(names);
    return same;
}

static void put(fx_vfs *scratch, const char *path, const char *bytes) {
    FX_CHECK(fx_vfs_write(scratch, S(path), (const uint8_t *)bytes, strlen(bytes)) == FX_VFS_OK);
}

static void test_table(fx_vfs *scratch, const char *work) {
    fx_vfs_status st;
    put(scratch, "base/ui/cursor.png", "the old cursor");
    put(scratch, "base/ui/panel.png", "panel");
    put(scratch, "base/levels/one.txt", "level one");
    put(scratch, "base/levels/deep/two.txt", "level two");
    put(scratch, "patch/ui/cursor.png", "the new cursor");
    fx_vfs_remove(scratch, S("saves/slot1.sav"));

    fx_vfs_item items[] = {{S("ui/cursor.png"), (const uint8_t *)"packed cursor", 13, FX_VFS_AUTO},
                           {S("music/theme.ogg"), (const uint8_t *)"la la", 5, FX_VFS_STORE}};
    uint8_t *pack;
    size_t pack_len;
    FX_REQUIRE(fx_vfs_build(items, 2, NULL, &pack, &pack_len) == FX_VFS_OK);

    fx_vfs *files;
    fx_vfs_mount_id pack_id, base_id, patch_id, save_id;
    FX_REQUIRE(fx_vfs_create(&files) == FX_VFS_OK);
    FX_CHECK(fx_vfs_mount_pack_bytes(files, S(""), pack, pack_len, NULL, &pack_id) == FX_VFS_OK);
    FX_CHECK(holds(files, "ui/cursor.png", "packed cursor"));
    FX_CHECK(fx_vfs_mount_dir(files, S(""), S(path_in(work, "base")), NULL, &base_id) == FX_VFS_OK);
    FX_CHECK(holds(files, "ui/cursor.png", "the old cursor"));
    FX_CHECK(fx_vfs_mount_dir(files, S(""), S(path_in(work, "patch")), NULL, &patch_id) == FX_VFS_OK);
    FX_CHECK(holds(files, "/ui/./cursor.png", "the new cursor") && holds(files, "music/theme.ogg", "la la"));
    fx_vfs_unmount(files, patch_id);
    FX_CHECK(holds(files, "ui/cursor.png", "the old cursor"));
    FX_CHECK(fx_vfs_mount_dir(files, S(""), S(path_in(work, "patch")), NULL, &patch_id) == FX_VFS_OK);
    FX_CHECK(fx_vfs_mount_dir(files, S(path_in(work, "nowhere")), S(path_in(work, "nowhere")), NULL, NULL) == FX_VFS_NOT_FOUND);

    fx_vfs_dir_options writable = {true, true};
    put(scratch, "saves/keep.txt", "kept");
    FX_CHECK(fx_vfs_mount_dir(files, S("save"), S(path_in(work, "saves")), &writable, &save_id) == FX_VFS_OK);
    FX_CHECK(holds(files, "save/keep.txt", "kept") && !fx_vfs_exists(files, S("keep.txt")) && !fx_vfs_exists(files, S("save")));

    fx_vfs_mount_id where = 0;
    fx_vfs_stat stat;
    bool found = false;
    FX_CHECK(fx_vfs_locate(files, S("ui/cursor.png"), &where, &stat, &found) == FX_VFS_OK && found && where == patch_id && stat.has_mtime);
    FX_CHECK(fx_vfs_locate(files, S("music/theme.ogg"), &where, &stat, &found) == FX_VFS_OK && found && where == pack_id && !stat.has_mtime);
    FX_CHECK(fx_vfs_locate(files, S("levels"), &where, &stat, &found) == FX_VFS_OK && !found);
    FX_CHECK(fx_vfs_read(files, S("levels"), 100, &pack, &pack_len) == FX_VFS_NOT_FOUND);
    FX_CHECK(fx_vfs_read(files, S("../outside.txt"), 100, &pack, &pack_len) == FX_VFS_ESCAPES_ROOT);
    FX_CHECK(fx_vfs_read(files, S("levels/one.txt"), 3, &pack, &pack_len) == FX_VFS_TOO_LARGE);
    /* Spelled differently than on disk: there on a system that ignores
     * case, but not to a mount that insists. */
    FX_CHECK(!fx_vfs_exists(files, S("save/KEEP.txt")));

    uint8_t buffer[64];
    size_t size = 0;
    FX_CHECK(fx_vfs_read_into(files, S("levels/one.txt"), buffer, sizeof buffer, &size) == FX_VFS_OK && size == 9 && !memcmp(buffer, "level one", 9));
    FX_CHECK(fx_vfs_read_into(files, S("levels/one.txt"), buffer, 4, &size) == FX_VFS_TOO_LARGE && size == 9);
    FX_CHECK(fx_vfs_read_into(files, S("ui/cursor.png"), buffer, sizeof buffer, &size) == FX_VFS_OK && size == 14);

    const char *all[] = {"levels/deep/two.txt", "levels/one.txt", "music/theme.ogg", "save/keep.txt", "ui/cursor.png", "ui/panel.png"};
    FX_CHECK(lists(files, "", all, 6));
    const char *levels[] = {"levels/one.txt"};
    FX_CHECK(lists(files, "levels/*.txt", levels, 1));
    const char *deep[] = {"levels/deep/two.txt", "levels/one.txt"};
    FX_CHECK(lists(files, "levels/**/*.txt", deep, 2));
    const char *txt[] = {"levels/deep/two.txt", "levels/one.txt", "save/keep.txt"};
    FX_CHECK(lists(files, "**/*.txt", txt, 3));
    const char *saves[] = {"save/keep.txt"};
    FX_CHECK(lists(files, "save/*", saves, 1));
    FX_CHECK(lists(files, "sa*/*", saves, 1));
    FX_CHECK(lists(files, "nothing/*", NULL, 0));

    FX_CHECK(fx_vfs_write(files, S("save/slot1.sav"), (const uint8_t *)"progress", 8) == FX_VFS_OK);
    FX_CHECK(holds(scratch, "saves/slot1.sav", "progress"));
    /* Written over whole: a reader that began before goes on with what it opened, and nothing is left beside the file. */
    fx_vfs_stream *older;
    FX_REQUIRE(fx_vfs_open(files, S("save/slot1.sav"), &older) == FX_VFS_OK);
    FX_CHECK(fx_vfs_write(files, S("save/slot1.sav"), (const uint8_t *)"more", 4) == FX_VFS_OK);
    FX_CHECK(holds(scratch, "saves/slot1.sav", "more"));
    uint8_t before_it[8];
    FX_CHECK(fx_vfs_stream_read(older, before_it, sizeof before_it, &size) == FX_VFS_OK && size == 8 && !memcmp(before_it, "progress", 8));
    fx_vfs_stream_close(older);
    const char *written[] = {"save/keep.txt", "save/slot1.sav"};
    FX_CHECK(lists(files, "save/*", written, 2));
    FX_CHECK((st = fx_vfs_write(files, S("ui/new.png"), (const uint8_t *)"x", 1)) == FX_VFS_READ_ONLY);
    FX_CHECK(fx_vfs_remove(files, S("save/slot1.sav")) == FX_VFS_OK && !fx_vfs_exists(files, S("save/slot1.sav")));
    FX_CHECK(fx_vfs_remove(files, S("save/slot1.sav")) == FX_VFS_NOT_FOUND);

    /* Streams from a directory and from a pack. */
    fx_vfs_stream *s;
    uint8_t *all_bytes;
    size_t all_len;
    FX_REQUIRE(fx_vfs_open(files, S("levels/deep/two.txt"), &s) == FX_VFS_OK);
    FX_CHECK(fx_vfs_stream_read(s, buffer, 6, &size) == FX_VFS_OK && size == 6);
    FX_CHECK(fx_vfs_stream_read_all(s, 100, &all_bytes, &all_len) == FX_VFS_OK && all_len == 3 && !memcmp(all_bytes, "two", 3));
    fx_vfs_free(all_bytes);
    fx_vfs_stream_close(s);
    FX_REQUIRE(fx_vfs_open(files, S("music/theme.ogg"), &s) == FX_VFS_OK);
    FX_CHECK(fx_vfs_stream_read_all(s, 2, &all_bytes, &all_len) == FX_VFS_TOO_LARGE);
    FX_CHECK(fx_vfs_stream_read_all(s, 100, &all_bytes, &all_len) == FX_VFS_OK && all_len == 5);
    fx_vfs_free(all_bytes);
    fx_vfs_stream_close(s);
    FX_CHECK(fx_vfs_stream_from_memory((const uint8_t *)"memory", 6, &s) == FX_VFS_OK);
    const uint8_t *piece;
    FX_CHECK(fx_vfs_stream_next(s, &piece, &size) == FX_VFS_OK && size == 6 && !memcmp(piece, "memory", 6));
    FX_CHECK(fx_vfs_stream_next(s, &piece, &size) == FX_VFS_OK && size == 0);
    fx_vfs_stream_close(s);

    uint64_t before = fx_vfs_generation(files);
    fx_vfs_unmount(files, base_id);
    FX_CHECK(fx_vfs_generation(files) == before + 1 && !fx_vfs_exists(files, S("levels/one.txt")));
    fx_vfs_destroy(files);
    fx_vfs_free(pack);

    fx_vfs_map *m;
    put(scratch, "empty.bin", "");
    FX_CHECK(fx_vfs_map_open(S(path_in(work, "empty.bin")), &m) == FX_VFS_CORRUPT);
}

/* ------------------------------------------------------------------ watching */

static fx_vfs_change_kind only_change(fx_vfs_watch *w, fx_vfs *files, size_t *count) {
    const fx_vfs_change *changes;
    FX_CHECK(fx_vfs_watch_poll(w, files, &changes, count) == FX_VFS_OK);
    return *count ? changes[0].kind : (fx_vfs_change_kind)-1;
}

static void test_watch(fx_vfs *scratch, const char *work) {
    size_t n;
    put(scratch, "watched/level.txt", "one");
    fx_vfs_remove(scratch, S("watched/new.txt"));
    fx_vfs *files;
    FX_REQUIRE(fx_vfs_create(&files) == FX_VFS_OK);
    fx_vfs_dir_options writable = {true, false};
    FX_REQUIRE(fx_vfs_mount_dir(files, S(""), S(path_in(work, "watched")), &writable, NULL) == FX_VFS_OK);

    fx_vfs_watch *w;
    FX_REQUIRE(fx_vfs_watch_create(&w) == FX_VFS_OK);
    fx_vfs_watch_set_settle(w, 0);
    FX_CHECK(fx_vfs_watch_add(w, S("level.txt")) == FX_VFS_OK);
    FX_CHECK(only_change(w, files, &n) == FX_VFS_ADDED && n == 1);
    FX_CHECK((only_change(w, files, &n), n == 0));

    put(files, "level.txt", "one and then some more");
    only_change(w, files, &n);
    FX_CHECK(only_change(w, files, &n) == FX_VFS_CHANGED && n == 1);
    FX_CHECK((only_change(w, files, &n), n == 0));

    /* Still being written: not reported until it settles. */
    fx_vfs_watch_set_settle(w, 3600000000000);
    put(files, "level.txt", "a third time");
    FX_CHECK((only_change(w, files, &n), n == 0));
    FX_CHECK((only_change(w, files, &n), n == 0));
    fx_vfs_watch_set_settle(w, 0);
    FX_CHECK(only_change(w, files, &n) == FX_VFS_CHANGED && n == 1);

    FX_CHECK(fx_vfs_remove(files, S("level.txt")) == FX_VFS_OK);
    FX_CHECK(only_change(w, files, &n) == FX_VFS_REMOVED && n == 1);
    FX_CHECK((only_change(w, files, &n), n == 0));
    put(files, "level.txt", "back again");
    FX_CHECK(only_change(w, files, &n) == FX_VFS_ADDED && n == 1);

    /* A glob takes in what appears later. */
    FX_CHECK(fx_vfs_watch_add_glob(w, S("*.txt")) == FX_VFS_OK);
    FX_CHECK((only_change(w, files, &n), n == 0));
    put(files, "new.txt", "hello");
    FX_CHECK(only_change(w, files, &n) == FX_VFS_ADDED && n == 1 && fx_vfs_watch_count(w) == 2);

    /* A mount over a file is a change, though no file was touched. */
    fx_vfs_item over = {S("level.txt"), (const uint8_t *)"packed", 6, FX_VFS_STORE};
    uint8_t *pack;
    size_t pack_len;
    FX_REQUIRE(fx_vfs_build(&over, 1, NULL, &pack, &pack_len) == FX_VFS_OK);
    fx_vfs_mount_id id;
    FX_CHECK(fx_vfs_mount_pack_bytes(files, S(""), pack, pack_len, NULL, &id) == FX_VFS_OK);
    only_change(w, files, &n);
    FX_CHECK(only_change(w, files, &n) == FX_VFS_CHANGED && n == 1);
    fx_vfs_unmount(files, id);
    fx_vfs_free(pack);

    /* Gone from a glob: reported once, then forgotten. */
    FX_CHECK(fx_vfs_remove(files, S("new.txt")) == FX_VFS_OK);
    only_change(w, files, &n);
    only_change(w, files, &n);
    FX_CHECK(fx_vfs_watch_count(w) == 1);
    fx_vfs_watch_forget(w, S("level.txt"));
    FX_CHECK(fx_vfs_watch_count(w) == 0);

    /* With the system's word: quiet is quiet, a write is noticed. */
    if (fx_vfs_notify_supported()) {
        fx_vfs_notify *notify;
        FX_REQUIRE(fx_vfs_notify_create(&notify) == FX_VFS_OK);
        FX_CHECK(fx_vfs_notify_add(notify, S(path_in(work, "watched"))) == FX_VFS_OK);
        FX_CHECK(fx_vfs_watch_add(w, S("level.txt")) == FX_VFS_OK);
        fx_vfs_watch_use_notify(w, notify);
        FX_CHECK(only_change(w, files, &n) == FX_VFS_ADDED);
        nap();
        fx_vfs_notify_drain(notify);
        FX_CHECK(!fx_vfs_notify_drain(notify));
        FX_CHECK((only_change(w, files, &n), n == 0));
        put(files, "level.txt", "noticed");
        bool seen = false;
        for (int i = 0; i < 100 && !seen; i++) {
            nap();
            seen = only_change(w, files, &n) == FX_VFS_CHANGED;
        }
        FX_CHECK(seen);
        fx_vfs_watch_destroy(w);
        fx_vfs_notify_destroy(notify);
    } else {
        fx_vfs_watch_destroy(w);
    }
    fx_vfs_destroy(files);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: fluxion-vfs-c-tests DATA_DIR [WORK_DIR]\n");
        return 2;
    }
    const char *temp = argc > 2 ? argv[2] : getenv("TEMP") ? getenv("TEMP") : getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp";
    char work[1024];
    snprintf(work, sizeof work, "%s/fluxion-vfs-c-tests", temp);

    /* The scratch folder, made by writing through a mount of its parent. */
    fx_vfs *scratch;
    fx_vfs_dir_options writable = {true, false};
    FX_REQUIRE(fx_vfs_create(&scratch) == FX_VFS_OK);
    fx_vfs_set_rules(scratch, FX_VFS_LAX);
    FX_REQUIRE(fx_vfs_mount_dir(scratch, S(""), S(temp), &writable, NULL) == FX_VFS_OK);
    put(scratch, "fluxion-vfs-c-tests/README", "scratch for fluxion-vfs-c-tests");
    fx_vfs_destroy(scratch);
    FX_REQUIRE(fx_vfs_create(&scratch) == FX_VFS_OK);
    FX_REQUIRE(fx_vfs_mount_dir(scratch, S(""), S(work), &writable, NULL) == FX_VFS_OK);

    test_paths();
    test_reference_packs(argv[1], work);
    test_builder();
    test_table(scratch, work);
    test_watch(scratch, work);
    fx_vfs_destroy(scratch);
    for (size_t i = 0; i < SPECS; i++) free(made[i]);
    return fx_test_result("fluxion_vfs C API");
}
