/* SPDX-License-Identifier: BSD-2-Clause */
#include "fluxion_vfs.h"
#include "fluxion_text.h"

FX_VFS_API uint32_t fx_vfs_abi_version(void) { return FX_VFS_ABI_VERSION; }

FX_VFS_API const char *fx_vfs_status_name(fx_vfs_status status) {
    switch (status) {
    case FX_VFS_OK: return "ok";
    case FX_VFS_PATH_TOO_LONG: return "path too long";
    case FX_VFS_EMPTY_PATH: return "empty path";
    case FX_VFS_ESCAPES_ROOT: return "escapes root";
    case FX_VFS_NOT_UTF8: return "not UTF-8";
    case FX_VFS_NOT_PORTABLE: return "not portable";
    case FX_VFS_UNSUPPORTED_PACK: return "unsupported pack";
    case FX_VFS_CORRUPT: return "corrupt";
    }
    return "unknown";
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

static fx_vfs_status check(const uint8_t *p, size_t len, fx_vfs_rules rules) {
    size_t index = 0;
    fx_text_span c;
    while (fx_text_path_component_next(p, len, &index, &c)) {
        const uint8_t *name = p + c.start;
        for (size_t i = 0; i < c.len; i++) {
            uint8_t b = name[i];
            if (b == 0) return FX_VFS_NOT_PORTABLE;
            if (rules == FX_VFS_LAX) continue;
            if (b < 0x20 || b == '<' || b == '>' || b == ':' || b == '"' || b == '|' || b == '?' || b == '*')
                return FX_VFS_NOT_PORTABLE;
        }
        if (rules == FX_VFS_LAX) continue;
        uint8_t last = name[c.len - 1];
        if (last == '.' || last == ' ') return FX_VFS_NOT_PORTABLE;
        if (reserved_name(name, c.len)) return FX_VFS_NOT_PORTABLE;
    }
    return FX_VFS_OK;
}

FX_VFS_API fx_vfs_status fx_vfs_path_normalize(uint8_t *out, size_t capacity, const uint8_t *p, size_t len,
                                               fx_vfs_rules rules, size_t *written) {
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

    fx_vfs_status st = check(out, w, rules);
    if (st != FX_VFS_OK) return st;
    *written = w;
    return FX_VFS_OK;
}

FX_VFS_API bool fx_vfs_path_is_normal(const uint8_t *p, size_t len, fx_vfs_rules rules) {
    uint8_t buf[FX_VFS_PATH_MAX];
    size_t w = 0;
    if (fx_vfs_path_normalize(buf, sizeof buf, p, len, rules, &w) != FX_VFS_OK || w != len) return false;
    for (size_t i = 0; i < len; i++)
        if (buf[i] != p[i]) return false;
    return true;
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
