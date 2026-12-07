/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Fluxion VFS, the C core: what a virtual path is, and the fixed framing of a
 * pack file. These are the parts a pack's writer and its reader must agree on
 * byte for byte, whatever language each is in.
 *
 * A virtual path is normalized to one spelling: components separated by '/',
 * no '.' or '..' left, no repeated, leading or trailing separator. Nothing
 * climbs above the root. Under FX_VFS_PORTABLE a name Windows would refuse or
 * mangle is refused everywhere.
 *
 * Link the static library (fluxion_vfs_static) or the shared one
 * (fluxion_vfs, with FX_VFS_SHARED defined by the user).
 */
#ifndef FLUXION_VFS_H
#define FLUXION_VFS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "fluxion_basics.h"

#if !defined(FX_VFS_SHARED)
# define FX_VFS_API
#elif defined(FX_VFS_BUILD)
# define FX_VFS_API FX_EXPORT
#else
# define FX_VFS_API FX_IMPORT
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Changes whenever a declaration below does. */
#define FX_VFS_ABI_VERSION 1

typedef enum fx_vfs_status {
    FX_VFS_OK = 0,
    /* Longer than FX_VFS_PATH_MAX, or than the buffer, once normalized. */
    FX_VFS_PATH_TOO_LONG = 1,
    /* Empty, or nothing but separators and '.' components. */
    FX_VFS_EMPTY_PATH = 2,
    /* A '..' that would climb above the root of the namespace. */
    FX_VFS_ESCAPES_ROOT = 3,
    /* Not valid UTF-8. */
    FX_VFS_NOT_UTF8 = 4,
    /* A character, a component or an ending some filesystem will not take. */
    FX_VFS_NOT_PORTABLE = 5,
    /* Not a pack, or one of a version or with flags this build does not know. */
    FX_VFS_UNSUPPORTED_PACK = 6,
    /* A pack whose framing contradicts itself. */
    FX_VFS_CORRUPT = 7,
} fx_vfs_status;

typedef enum fx_vfs_rules {
    /* Refuse <>:"|?*, control bytes, CON/PRN/AUX/NUL/COM1-9/LPT1-9 (up to the
     * first dot, any case) and a component ending in a dot or a space. */
    FX_VFS_PORTABLE = 0,
    /* Refuse only a NUL byte and bytes that are not UTF-8. */
    FX_VFS_LAX = 1,
} fx_vfs_rules;

/* The longest a normalized path may be. */
#define FX_VFS_PATH_MAX 1024

FX_VFS_API uint32_t fx_vfs_abi_version(void);
FX_VFS_API const char *fx_vfs_status_name(fx_vfs_status status);

/* Normalize p[0..len) into out[0..capacity), the length in *written. A leading
 * separator is dropped; '\\' is a separator on the way in, never on the way
 * out. With a buffer of FX_VFS_PATH_MAX bytes no input can overflow it. */
FX_VFS_API fx_vfs_status fx_vfs_path_normalize(uint8_t *out, size_t capacity, const uint8_t *p, size_t len,
                                               fx_vfs_rules rules, size_t *written);

/* Is p already exactly what fx_vfs_path_normalize would produce? */
FX_VFS_API bool fx_vfs_path_is_normal(const uint8_t *p, size_t len, fx_vfs_rules rules);

/* ------------------------------------------------------------------ packs */

#define FX_VFS_PACK_FORMAT_VERSION 2
/* Magic "FXPK", version, flags, two reserved, salt, key check, padding. */
#define FX_VFS_PACK_HEADER_SIZE 48
/* Index tag (16), signature (64), index offset (8, little endian). */
#define FX_VFS_PACK_FOOTER_SIZE 88
/* How many bytes of an entry one chunk holds; the last holds the rest. */
#define FX_VFS_PACK_CHUNK_LEN (64u * 1024u)

#define FX_VFS_PACK_SEALED 1u
#define FX_VFS_PACK_HIDDEN 2u
#define FX_VFS_PACK_SIGNED 4u

/* Check the header's magic, version and flags; the flags in *flags. */
FX_VFS_API fx_vfs_status fx_vfs_pack_check_header(const uint8_t header[FX_VFS_PACK_HEADER_SIZE], uint8_t *flags);

/* Where the index starts in a pack of pack_len bytes, from its footer. */
FX_VFS_API fx_vfs_status fx_vfs_pack_index_offset(const uint8_t footer[FX_VFS_PACK_FOOTER_SIZE], uint64_t pack_len,
                                                  uint64_t *offset);

/* Write a header with these flags, salt and key check (either may be NULL for
 * zeros), as a pack's writer starts it. */
FX_VFS_API void fx_vfs_pack_write_header(uint8_t header[FX_VFS_PACK_HEADER_SIZE], uint8_t flags, const uint8_t *salt16,
                                         const uint8_t *key_check16);

/* How many chunks an entry of size bytes is stored in, and how many bytes
 * chunk index of it holds. */
FX_VFS_API uint64_t fx_vfs_pack_chunk_count(uint64_t size);
FX_VFS_API uint32_t fx_vfs_pack_chunk_size(uint64_t size, uint64_t index);

#ifdef __cplusplus
}
#endif

#endif /* FLUXION_VFS_H */
