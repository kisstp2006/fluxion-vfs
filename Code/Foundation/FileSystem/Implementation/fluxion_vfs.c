/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The library is this one translation unit; its parts are the .inl files
 * included below, in the order they lean on each other. */
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "fluxion_vfs.h"
#include "fluxion_crypto.h"
#include "fluxion_data.h"
#include "fluxion_deflate.h"
#include "fluxion_jobs.h"
#include "fluxion_text.h"

#if defined(_WIN32)
# include "Win/fluxion_vfs_win.inl"
#else
# include "Posix/fluxion_vfs_posix.inl"
#endif

FX_VFS_API uint32_t fx_vfs_abi_version(void) { return FX_VFS_ABI_VERSION; }

FX_VFS_API const char *fx_vfs_status_name(fx_vfs_status status) {
    static const char *const names[] = {
        "ok", "path too long", "empty path", "escapes root", "not UTF-8", "not portable", "unsupported pack",
        "corrupt", "not found", "read only", "too large", "key needed", "wrong key", "not signed",
        "out of memory", "I/O error", "access denied", "unsupported", "duplicate path", "invalid argument",
    };
    return (unsigned)status < sizeof names / sizeof *names ? names[status] : "unknown";
}

/* What the library hands out carries its size in front, so that a large
 * block given back can be kept for the next large read: a game loads its big
 * assets one after another, and every page of fresh memory is a fault. */
typedef struct handed {
    size_t size, pad;
} handed;
#define SPARE_MIN ((size_t)256 << 10)
static _Atomic(handed *) spare;

FX_VFS_API void *fx_vfs_alloc(size_t size) {
    if (size >= SPARE_MIN) {
        handed *h = atomic_exchange(&spare, NULL);
        if (h && h->size >= size && h->size / 2 <= size) return h + 1;
        free(h);
    }
    handed *h = malloc(sizeof *h + size);
    if (!h) return NULL;
    h->size = size;
    return h + 1;
}

FX_VFS_API void fx_vfs_free(void *memory) {
    if (!memory) return;
    handed *h = (handed *)memory - 1;
    if (h->size >= SPARE_MIN) h = atomic_exchange(&spare, h);
    free(h);
}

/* Handed-out memory grown, as realloc grows it. */
static void *handed_grow(void *memory, size_t size) {
    if (!memory) return fx_vfs_alloc(size);
    handed *h = realloc((handed *)memory - 1, sizeof *h + size);
    if (!h) return NULL;
    h->size = size;
    return h + 1;
}

static uint8_t upper(uint8_t c) { return c >= 'a' && c <= 'z' ? (uint8_t)(c - 32) : c; }

static bool same3(const uint8_t *a, const char *b) {
    return upper(a[0]) == (uint8_t)b[0] && upper(a[1]) == (uint8_t)b[1] && upper(a[2]) == (uint8_t)b[2];
}

/* The device names Windows reserves, up to the first dot, in any case. */
static bool reserved_name(const uint8_t *name, size_t len) {
    size_t stem = 0;
    while (stem < len && name[stem] != '.') stem++;
    if (stem == 3) return same3(name, "CON") || same3(name, "PRN") || same3(name, "AUX") || same3(name, "NUL");
    if (stem == 4 && (same3(name, "COM") || same3(name, "LPT"))) return name[3] >= '1' && name[3] <= '9';
    return false;
}

/* Bytes a portable name refuses: control bytes and <>:"|?*, as bits. */
#define REFUSED_LOW (0xFFFFFFFFull | 1ull << '"' | 1ull << '*' | 1ull << ':' | 1ull << '<' | 1ull << '>' | 1ull << '?')
#define REFUSED_HIGH (1ull << ('|' - 64))

/* One pass over a path: false when it is not already in its one spelling
 * (components between single '/', none empty, '.' or '..', no backslash and
 * no NUL); otherwise *st says whether it is UTF-8 and the rules take it. */
static bool scan(const uint8_t *p, size_t len, fx_vfs_rules rules, fx_vfs_status *st) {
    if (len == 0 || len > FX_VFS_PATH_MAX) return false;
    bool portable = rules == FX_VFS_PORTABLE, refused = false, high = false;
    size_t start = 0;
    for (size_t i = 0; i <= len; i++) {
        uint8_t b = i < len ? p[i] : '/';
        if (b != '/') {
            if (b >= 0x80) high = true;
            else if (b == 0 || b == '\\') return false;
            else if (portable && ((b < 64 ? REFUSED_LOW >> b : REFUSED_HIGH >> (b - 64)) & 1)) refused = true;
            continue;
        }
        size_t n = i - start;
        const uint8_t *name = p + start;
        if (n == 0 || (name[0] == '.' && (n == 1 || (n == 2 && name[1] == '.')))) return false;
        if (portable && (name[n - 1] == '.' || name[n - 1] == ' ' || reserved_name(name, n))) refused = true;
        start = i + 1;
    }
    *st = high && !fx_text_utf8_validate(p, len) ? FX_VFS_NOT_UTF8 : refused ? FX_VFS_NOT_PORTABLE : FX_VFS_OK;
    return true;
}

FX_VFS_API fx_vfs_status fx_vfs_path_normalize(uint8_t *out, size_t capacity, const uint8_t *p, size_t len,
                                               fx_vfs_rules rules, size_t *written) {
    /* Most paths come in normalized already; one scan says so. */
    fx_vfs_status st;
    if (scan(p, len, rules, &st)) {
        if (st) return st;
        if (len > capacity) return FX_VFS_PATH_TOO_LONG;
        memmove(out, p, len);
        *written = len;
        return FX_VFS_OK;
    }
    if (!fx_text_utf8_validate(p, len)) return FX_VFS_NOT_UTF8;
    size_t start = 0;
    while (start < len && fx_text_path_is_separator(p[start])) start++;

    size_t w = 0;
    switch (fx_text_path_normalize(out, capacity, p + start, len - start, &w)) {
    case FX_TEXT_OK: break;
    case FX_TEXT_ESCAPES_ROOT: return FX_VFS_ESCAPES_ROOT;
    default: return FX_VFS_PATH_TOO_LONG;
    }
    if (w > FX_VFS_PATH_MAX) return FX_VFS_PATH_TOO_LONG;
    if (w == 0 || (w == 1 && out[0] == '.')) return FX_VFS_EMPTY_PATH;
    /* A relative result keeps a leading '..', which is escaping the root. */
    if (w >= 2 && out[0] == '.' && out[1] == '.' && (w == 2 || out[2] == '/')) return FX_VFS_ESCAPES_ROOT;

    /* Normalized now: only a NUL byte keeps it from its one spelling. */
    if (!scan(out, w, rules, &st)) return FX_VFS_NOT_PORTABLE;
    if (st) return st;
    *written = w;
    return FX_VFS_OK;
}

FX_VFS_API bool fx_vfs_path_is_normal(const uint8_t *p, size_t len, fx_vfs_rules rules) {
    fx_vfs_status st;
    return scan(p, len, rules, &st) && st == FX_VFS_OK;
}

/* ------------------------------------------------------------------ packs */

static const uint8_t magic[4] = {'F', 'X', 'P', 'K'};

FX_VFS_API fx_vfs_status fx_vfs_pack_check_header(const uint8_t header[FX_VFS_PACK_HEADER_SIZE], uint8_t *flags) {
    for (int i = 0; i < 4; i++)
        if (header[i] != magic[i]) return FX_VFS_UNSUPPORTED_PACK;
    if (header[4] != FX_VFS_PACK_FORMAT_VERSION) return FX_VFS_UNSUPPORTED_PACK;
    /* A flag this build has no name for was set by one that knew more. */
    if (header[5] & ~(FX_VFS_PACK_SEALED | FX_VFS_PACK_HIDDEN | FX_VFS_PACK_SIGNED)) return FX_VFS_UNSUPPORTED_PACK;
    *flags = header[5];
    return FX_VFS_OK;
}

FX_VFS_API fx_vfs_status fx_vfs_pack_index_offset(const uint8_t footer[FX_VFS_PACK_FOOTER_SIZE], uint64_t pack_len,
                                                  uint64_t *offset) {
    if (pack_len < FX_VFS_PACK_HEADER_SIZE + FX_VFS_PACK_FOOTER_SIZE) return FX_VFS_UNSUPPORTED_PACK;
    uint64_t at = 0;
    for (int i = 7; i >= 0; i--) at = (at << 8) | footer[FX_VFS_PACK_FOOTER_SIZE - 8 + i];
    if (at < FX_VFS_PACK_HEADER_SIZE || at > pack_len - FX_VFS_PACK_FOOTER_SIZE) return FX_VFS_CORRUPT;
    *offset = at;
    return FX_VFS_OK;
}

FX_VFS_API void fx_vfs_pack_write_header(uint8_t header[FX_VFS_PACK_HEADER_SIZE], uint8_t flags, const uint8_t *salt16,
                                         const uint8_t *key_check16) {
    for (int i = 0; i < FX_VFS_PACK_HEADER_SIZE; i++) header[i] = 0;
    for (int i = 0; i < 4; i++) header[i] = magic[i];
    header[4] = FX_VFS_PACK_FORMAT_VERSION;
    header[5] = flags;
    for (int i = 0; i < 16; i++) {
        if (salt16) header[8 + i] = salt16[i];
        if (key_check16) header[24 + i] = key_check16[i];
    }
}

FX_VFS_API uint64_t fx_vfs_pack_chunk_count(uint64_t size) {
    return size / FX_VFS_PACK_CHUNK_LEN + (size % FX_VFS_PACK_CHUNK_LEN != 0);
}

FX_VFS_API uint32_t fx_vfs_pack_chunk_size(uint64_t size, uint64_t index) {
    uint64_t start = index * FX_VFS_PACK_CHUNK_LEN;
    if (start >= size) return 0;
    uint64_t left = size - start;
    return (uint32_t)(left < FX_VFS_PACK_CHUNK_LEN ? left : FX_VFS_PACK_CHUNK_LEN);
}

#include "fluxion_vfs_common.inl"
#include "fluxion_vfs_stream.inl"
#include "fluxion_vfs_pack.inl"
#include "fluxion_vfs_build.inl"
#include "fluxion_vfs_table.inl"
#include "fluxion_vfs_watch.inl"
