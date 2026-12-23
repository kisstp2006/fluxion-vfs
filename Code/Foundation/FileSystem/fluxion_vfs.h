/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/*
 * Fluxion VFS: one namespace, whatever is behind it.
 *
 *   fx_vfs          the mount table, and the verbs: read, open, list, locate,
 *                   write, remove
 *   fx_vfs_dir      a directory on disk, as a source
 *   fx_vfs_pack     one file holding many, as a source
 *   fx_vfs_builder  what makes a pack
 *   fx_vfs_stream   an asset read a piece at a time
 *   fx_vfs_watch    what changed since you last asked
 *   fx_vfs_notify   the system's word on whether anything did, so a poll can
 *                   be skipped
 *   fx_vfs_source   what any of the above is, so a program can add its own
 *   fx_vfs_path_*   what a virtual path is, and what it is not
 *
 *     fx_vfs *files;
 *     fx_vfs_create(&files);
 *     fx_vfs_mount_pack(files, FX_VFS_STR(""), FX_VFS_STR("assets.fxpk"), NULL, NULL);  // what shipped
 *     fx_vfs_mount_dir(files, FX_VFS_STR(""), FX_VFS_STR("patch"), NULL, NULL);         // patched on top
 *     uint8_t *bytes; size_t size;
 *     if (fx_vfs_read(files, FX_VFS_STR("ui/cursor.png"), 1 << 20, &bytes, &size) == FX_VFS_OK) {
 *         use(bytes, size);
 *         fx_vfs_free(bytes);
 *     }
 *     fx_vfs_destroy(files);
 *
 * A program asks for a path, not for a file: where the bytes come from is the
 * mount table's business, and the last mount wins. A virtual path is
 * normalized to one spelling on the way in: components separated by '/', no
 * '.' or '..' left, no repeated, leading or trailing separator, nothing that
 * climbs above the root, and under FX_VFS_PORTABLE no name some filesystem
 * would refuse.
 *
 * Strings are a pointer and a length, UTF-8, and need no terminator. Memory
 * handed back - a file read whole, a listing, a pack built in memory - is
 * given back with fx_vfs_free. Every object may be used from one thread at a
 * time; reading from a pack or a directory from several at once is fine.
 *
 * Link the static library (fluxion_vfs_static, with fluxion_data_static and
 * fluxion_jobs_static) or the shared one (fluxion_vfs, with FX_VFS_SHARED
 * defined by the user).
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
#define FX_VFS_ABI_VERSION 2

/* A string literal as a pointer and a length. */
#define FX_VFS_STR(s) (const uint8_t *)(s), (sizeof(s) - 1)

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
    /* A pack whose bytes contradict themselves, or a chunk that does not
     * match its check. */
    FX_VFS_CORRUPT = 7,
    /* No mount has the path. */
    FX_VFS_NOT_FOUND = 8,
    /* No writable mount takes the path, or the source cannot be written. */
    FX_VFS_READ_ONLY = 9,
    /* Larger than the limit the caller gave. */
    FX_VFS_TOO_LARGE = 10,
    /* A sealed pack, and no key. */
    FX_VFS_KEY_NEEDED = 11,
    /* A sealed pack, and not its key. */
    FX_VFS_WRONG_KEY = 12,
    /* A signature was asked for, and the pack has none, or not that key's. */
    FX_VFS_NOT_SIGNED = 13,
    FX_VFS_OUT_OF_MEMORY = 14,
    /* The system refused, or a device failed. */
    FX_VFS_IO_ERROR = 15,
    /* The system says this program may not. */
    FX_VFS_ACCESS_DENIED = 16,
    /* Not on this target: memory mapping, change notification. */
    FX_VFS_UNSUPPORTED = 17,
    /* Two entries of one pack with the same path. */
    FX_VFS_DUPLICATE_PATH = 18,
    /* A null where something was needed, or a call out of order. */
    FX_VFS_INVALID_ARGUMENT = 19,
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

/* Memory the library hands back, and memory a source of a program's own
 * hands to it (a whole file it read). */
FX_VFS_API void *fx_vfs_alloc(size_t size);
FX_VFS_API void fx_vfs_free(void *memory);

/* Normalize p[0..len) into out[0..capacity), the length in *written. A leading
 * separator is dropped; '\\' is a separator on the way in, never on the way
 * out. With a buffer of FX_VFS_PATH_MAX bytes no input can overflow it. */
FX_VFS_API fx_vfs_status fx_vfs_path_normalize(uint8_t *out, size_t capacity, const uint8_t *p, size_t len,
                                               fx_vfs_rules rules, size_t *written);

/* Is p already exactly what fx_vfs_path_normalize would produce? */
FX_VFS_API bool fx_vfs_path_is_normal(const uint8_t *p, size_t len, fx_vfs_rules rules);

/* ------------------------------------------------------------------ sources */

/* What a source says about a path it has. A pack has no modification time:
 * it does not change. */
typedef struct fx_vfs_stat {
    uint64_t size;
    /* Nanoseconds since 1970, when has_mtime. */
    int64_t mtime_ns;
    bool has_mtime;
} fx_vfs_stat;

typedef struct fx_vfs_stream fx_vfs_stream;
/* The names a listing is collecting; a source adds what matches. */
typedef struct fx_vfs_listing fx_vfs_listing;

/* What a source is: a set of functions over a pointer of its own. Paths come
 * normalized and relative to the mount. stat sets *found and says FX_VFS_OK
 * when the path is simply not there; read and open say FX_VFS_NOT_FOUND, so
 * the table can ask the next mount down. read hands back memory from
 * fx_vfs_alloc. write and remove may be null for a source that is read-only,
 * destroy for one the table is not to close. */
typedef struct fx_vfs_source_vtable {
    fx_vfs_status (*stat)(void *self, const uint8_t *path, size_t len, fx_vfs_stat *stat, bool *found);
    fx_vfs_status (*read)(void *self, const uint8_t *path, size_t len, uint64_t limit, uint8_t **bytes, size_t *size);
    fx_vfs_status (*list)(void *self, const uint8_t *glob, size_t len, fx_vfs_listing *into);
    fx_vfs_status (*open)(void *self, const uint8_t *path, size_t len, fx_vfs_stream **stream);
    fx_vfs_status (*write)(void *self, const uint8_t *path, size_t len, const uint8_t *bytes, size_t size);
    fx_vfs_status (*remove)(void *self, const uint8_t *path, size_t len);
    void (*destroy)(void *self);
} fx_vfs_source_vtable;

typedef struct fx_vfs_source {
    void *self;
    const fx_vfs_source_vtable *vtable;
    /* Whether the table offers it writes and removals at all. */
    bool writable;
} fx_vfs_source;

/* Add a name to a listing: once, however many sources have it. */
FX_VFS_API fx_vfs_status fx_vfs_listing_add(fx_vfs_listing *into, const uint8_t *name, size_t len);

/* Does path match glob, as listings match it: '*' and '?' within a
 * component, '**' across any number of them, [classes]; empty matches all. */
FX_VFS_API bool fx_vfs_glob_match(const uint8_t *glob, size_t glob_len, const uint8_t *path, size_t len);

/* ------------------------------------------------------------------ streams */

/* A stream of a program's own: read fills into[0..capacity) and says how
 * much in *got, zero at the end; close gives back what self holds. */
typedef struct fx_vfs_stream_vtable {
    fx_vfs_status (*read)(void *self, uint8_t *into, size_t capacity, size_t *got);
    void (*close)(void *self);
} fx_vfs_stream_vtable;

FX_VFS_API fx_vfs_status fx_vfs_stream_create(const fx_vfs_stream_vtable *vtable, void *self, uint64_t size, fx_vfs_stream **out);
/* A stream over bytes that outlive it. */
FX_VFS_API fx_vfs_status fx_vfs_stream_from_memory(const uint8_t *bytes, size_t len, fx_vfs_stream **out);

/* How many bytes the stream yields in all. */
FX_VFS_API uint64_t fx_vfs_stream_size(const fx_vfs_stream *stream);
/* Up to capacity bytes into into; *got is zero at the end. */
FX_VFS_API fx_vfs_status fx_vfs_stream_read(fx_vfs_stream *stream, uint8_t *into, size_t capacity, size_t *got);
/* The next piece as the stream holds it, borrowed until the next call: a
 * pack's chunk, a mapped entry whole, a file's buffer. No copy. *len is zero
 * at the end. */
FX_VFS_API fx_vfs_status fx_vfs_stream_next(fx_vfs_stream *stream, const uint8_t **piece, size_t *len);
/* Everything that is left, freshly allocated (fx_vfs_free). */
FX_VFS_API fx_vfs_status fx_vfs_stream_read_all(fx_vfs_stream *stream, uint64_t limit, uint8_t **bytes, size_t *len);
FX_VFS_API void fx_vfs_stream_close(fx_vfs_stream *stream);

/* ------------------------------------------------------------------ the table */

typedef struct fx_vfs fx_vfs;
/* Which mount: never zero. */
typedef uint32_t fx_vfs_mount_id;

typedef struct fx_vfs_dir_options {
    /* Whether write and remove do anything but say FX_VFS_READ_ONLY. */
    bool writable;
    /* Insist that a name on disk is spelled the way it was asked for, on
     * the filesystems that would otherwise ignore case (Windows, macOS): the
     * bug that hides until a game ships to one that does not. */
    bool verify_case;
} fx_vfs_dir_options;

typedef struct fx_vfs_pack_options {
    /* Do not check a chunk that is not sealed against its hash. */
    bool skip_verify;
    /* 32 bytes: the key of a sealed pack. */
    const uint8_t *key;
    /* 32 bytes: an Ed25519 public key the pack must be signed with. */
    const uint8_t *signed_by;
} fx_vfs_pack_options;

/* The names a listing found, sorted and each once, in one block (fx_vfs_free). */
typedef struct fx_vfs_name {
    const uint8_t *bytes;
    size_t len;
} fx_vfs_name;
typedef struct fx_vfs_names {
    size_t count;
    const fx_vfs_name *names;
} fx_vfs_names;

FX_VFS_API fx_vfs_status fx_vfs_create(fx_vfs **out);
/* Unmounts everything, closing what the table owns. */
FX_VFS_API void fx_vfs_destroy(fx_vfs *vfs);
/* How paths are normalized on the way in; FX_VFS_PORTABLE by default. */
FX_VFS_API void fx_vfs_set_rules(fx_vfs *vfs, fx_vfs_rules rules);
/* Counts every mount and unmount: what a watch compares. */
FX_VFS_API uint64_t fx_vfs_generation(const fx_vfs *vfs);

/* Put source at prefix ("" for the root), on top of every mount before it.
 * id may be null. On failure the source is not the table's. */
FX_VFS_API fx_vfs_status fx_vfs_mount(fx_vfs *vfs, const uint8_t *prefix, size_t prefix_len, const fx_vfs_source *source,
                                      fx_vfs_mount_id *id);
/* A directory, opened here and closed with the mount. */
FX_VFS_API fx_vfs_status fx_vfs_mount_dir(fx_vfs *vfs, const uint8_t *prefix, size_t prefix_len, const uint8_t *path, size_t path_len,
                                          const fx_vfs_dir_options *options, fx_vfs_mount_id *id);
/* A pack file, kept open and read from as it is asked for. */
FX_VFS_API fx_vfs_status fx_vfs_mount_pack(fx_vfs *vfs, const uint8_t *prefix, size_t prefix_len, const uint8_t *path, size_t path_len,
                                           const fx_vfs_pack_options *options, fx_vfs_mount_id *id);
/* A pack file mapped into memory: the fastest to open and read. */
FX_VFS_API fx_vfs_status fx_vfs_mount_mapped_pack(fx_vfs *vfs, const uint8_t *prefix, size_t prefix_len, const uint8_t *path,
                                                  size_t path_len, const fx_vfs_pack_options *options, fx_vfs_mount_id *id);
/* A pack already in memory, which must outlive the mount. */
FX_VFS_API fx_vfs_status fx_vfs_mount_pack_bytes(fx_vfs *vfs, const uint8_t *prefix, size_t prefix_len, const uint8_t *bytes, size_t len,
                                                 const fx_vfs_pack_options *options, fx_vfs_mount_id *id);
/* A pack that is length bytes of a file from start on: written onto the end
 * of a program, or stored as it is inside an archive. */
FX_VFS_API fx_vfs_status fx_vfs_mount_pack_region(fx_vfs *vfs, const uint8_t *prefix, size_t prefix_len, const uint8_t *path,
                                                  size_t path_len, uint64_t start, uint64_t length, const fx_vfs_pack_options *options,
                                                  fx_vfs_mount_id *id);
/* Take a mount out, closing it if the table owns it. Nothing if it is gone. */
FX_VFS_API void fx_vfs_unmount(fx_vfs *vfs, fx_vfs_mount_id id);

/* Which mount answers for path, and what it says; *found false if none. */
FX_VFS_API fx_vfs_status fx_vfs_locate(fx_vfs *vfs, const uint8_t *path, size_t len, fx_vfs_mount_id *mount, fx_vfs_stat *stat,
                                       bool *found);
FX_VFS_API bool fx_vfs_exists(fx_vfs *vfs, const uint8_t *path, size_t len);
/* The whole file, if it is no larger than limit (fx_vfs_free). */
FX_VFS_API fx_vfs_status fx_vfs_read(fx_vfs *vfs, const uint8_t *path, size_t len, uint64_t limit, uint8_t **bytes, size_t *size);
/* The whole file into a buffer of the caller's: FX_VFS_TOO_LARGE, with the
 * size in *size, when it does not fit. */
FX_VFS_API fx_vfs_status fx_vfs_read_into(fx_vfs *vfs, const uint8_t *path, size_t len, uint8_t *buffer, size_t capacity, size_t *size);
FX_VFS_API fx_vfs_status fx_vfs_open(fx_vfs *vfs, const uint8_t *path, size_t len, fx_vfs_stream **stream);
/* Every path under every mount that matches glob (all of them for ""). */
FX_VFS_API fx_vfs_status fx_vfs_list(fx_vfs *vfs, const uint8_t *glob, size_t len, fx_vfs_names **names);
/* Into the topmost writable mount that takes the path. A directory writes
 * beside the file and then puts it in its place: the file holds what it held
 * or all of the new bytes, never a part of them. */
FX_VFS_API fx_vfs_status fx_vfs_write(fx_vfs *vfs, const uint8_t *path, size_t len, const uint8_t *bytes, size_t size);
FX_VFS_API fx_vfs_status fx_vfs_remove(fx_vfs *vfs, const uint8_t *path, size_t len);

/* ------------------------------------------------------------------ directories */

typedef struct fx_vfs_dir fx_vfs_dir;

FX_VFS_API fx_vfs_status fx_vfs_dir_open(const uint8_t *path, size_t len, const fx_vfs_dir_options *options, fx_vfs_dir **out);
FX_VFS_API void fx_vfs_dir_close(fx_vfs_dir *dir);
/* The directory as a source the table does not close. */
FX_VFS_API void fx_vfs_dir_source(fx_vfs_dir *dir, fx_vfs_source *source);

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

typedef struct fx_vfs_pack fx_vfs_pack;

typedef enum fx_vfs_compression {
    FX_VFS_STORED = 0,
    FX_VFS_DEFLATED = 1,
} fx_vfs_compression;

/* One entry of a pack, as its index has it. */
typedef struct fx_vfs_pack_entry {
    const uint8_t *path;
    size_t path_len;
    /* Where its chunks start, how many bytes they take, and how many they
     * hold once undone. */
    uint64_t offset, stored, size;
    uint32_t chunks;
    fx_vfs_compression compression;
} fx_vfs_pack_entry;

/* A pack in memory that outlives it. */
FX_VFS_API fx_vfs_status fx_vfs_pack_from_bytes(const uint8_t *bytes, size_t len, const fx_vfs_pack_options *options, fx_vfs_pack **out);
/* A pack file mapped into memory. FX_VFS_UNSUPPORTED where there is no mapping. */
FX_VFS_API fx_vfs_status fx_vfs_pack_map(const uint8_t *path, size_t len, const fx_vfs_pack_options *options, fx_vfs_pack **out);
/* A pack file kept open, its index read and the rest read as asked for. */
FX_VFS_API fx_vfs_status fx_vfs_pack_open(const uint8_t *path, size_t len, const fx_vfs_pack_options *options, fx_vfs_pack **out);
/* A pack that is length bytes of the file at path, from start on. */
FX_VFS_API fx_vfs_status fx_vfs_pack_open_region(const uint8_t *path, size_t len, uint64_t start, uint64_t length,
                                                 const fx_vfs_pack_options *options, fx_vfs_pack **out);
FX_VFS_API void fx_vfs_pack_close(fx_vfs_pack *pack);

/* FX_VFS_PACK_SEALED, _HIDDEN and _SIGNED, as the header says. */
FX_VFS_API uint8_t fx_vfs_pack_flags(const fx_vfs_pack *pack);
/* The entries, sorted by path. */
FX_VFS_API size_t fx_vfs_pack_count(const fx_vfs_pack *pack);
FX_VFS_API bool fx_vfs_pack_entry_at(const fx_vfs_pack *pack, size_t index, fx_vfs_pack_entry *entry);
/* The index of the entry at path: a hash lookup. */
FX_VFS_API bool fx_vfs_pack_find(const fx_vfs_pack *pack, const uint8_t *path, size_t len, size_t *index);
/* An entry stored as it is, as a slice of the pack's own memory: only for a
 * pack in memory or mapped, not sealed, and an entry not deflated. Not
 * checked. Lives as long as the pack. */
FX_VFS_API bool fx_vfs_pack_slice(const fx_vfs_pack *pack, const uint8_t *path, size_t len, const uint8_t **bytes, size_t *size);
/* The pack as a source the table does not close. */
FX_VFS_API void fx_vfs_pack_source(fx_vfs_pack *pack, fx_vfs_source *source);

/* The Ed25519 public key a signing seed stands for. */
FX_VFS_API void fx_vfs_public_key(uint8_t public_key[32], const uint8_t seed[32]);

/* ------------------------------------------------------------------ building packs */

typedef struct fx_vfs_builder fx_vfs_builder;
struct fx_jobs_jobs;

typedef enum fx_vfs_how {
    /* Deflated, and kept only if that saved at least a sixteenth. */
    FX_VFS_AUTO = 0,
    /* As it is: for what is compressed already. */
    FX_VFS_STORE = 1,
    /* Deflated, whatever it saves. */
    FX_VFS_DEFLATE = 2,
} fx_vfs_how;

typedef struct fx_vfs_builder_options {
    /* 32 bytes: seal every chunk with keys drawn from this. */
    const uint8_t *seal_key;
    /* 16 fresh random bytes, never the same twice for one key; with seal_key. */
    const uint8_t *salt;
    /* With seal_key: leave the index readable, so the names can be listed
     * without the key. */
    bool show_index;
    /* 32 bytes: an Ed25519 seed to sign the pack with. */
    const uint8_t *sign_seed;
    /* Carry this pack's entries over: copied as they are stored, opened and
     * sealed again only between different keys, never compressed again. */
    const fx_vfs_pack *from;
    /* Where the bytes go, in order. Null: into memory, for fx_vfs_builder_take. */
    fx_vfs_status (*write)(void *context, const uint8_t *bytes, size_t len);
    void *context;
} fx_vfs_builder_options;

/* One entry to add. */
typedef struct fx_vfs_item {
    const uint8_t *path;
    size_t path_len;
    const uint8_t *bytes;
    size_t len;
    fx_vfs_how how;
} fx_vfs_item;

/* Start a pack, writing its header. options may be null. */
FX_VFS_API fx_vfs_status fx_vfs_builder_create(const fx_vfs_builder_options *options, fx_vfs_builder **out);
/* Start a pack written to the file at path, which is replaced. */
FX_VFS_API fx_vfs_status fx_vfs_builder_create_file(const uint8_t *path, size_t len, const fx_vfs_builder_options *options,
                                                    fx_vfs_builder **out);
/* Add bytes under path, normalized on the way in. FX_VFS_DUPLICATE_PATH if
 * it is taken. */
FX_VFS_API fx_vfs_status fx_vfs_builder_add(fx_vfs_builder *builder, const uint8_t *path, size_t path_len, const uint8_t *bytes,
                                            size_t len, fx_vfs_how how);
/* Add many, deflated and sealed on jobs' workers (on this thread when jobs is
 * null), written in the order given: the same bytes add in a loop writes. */
FX_VFS_API fx_vfs_status fx_vfs_builder_add_all(fx_vfs_builder *builder, const fx_vfs_item *items, size_t count, struct fx_jobs_jobs *jobs);
/* Take path out: a carried entry is not copied; an added one stays in the
 * bytes, unreachable. Nothing if it was never there. */
FX_VFS_API fx_vfs_status fx_vfs_builder_remove(fx_vfs_builder *builder, const uint8_t *path, size_t path_len);
/* Write the carried entries, the index, its seal, the signature and the
 * footer. Nothing can be added after. */
FX_VFS_API fx_vfs_status fx_vfs_builder_finish(fx_vfs_builder *builder);
/* The pack a builder without a write function made (fx_vfs_free). */
FX_VFS_API fx_vfs_status fx_vfs_builder_take(fx_vfs_builder *builder, uint8_t **bytes, size_t *len);
FX_VFS_API void fx_vfs_builder_destroy(fx_vfs_builder *builder);
/* A whole pack of these items into fresh memory (fx_vfs_free). */
FX_VFS_API fx_vfs_status fx_vfs_build(const fx_vfs_item *items, size_t count, const fx_vfs_builder_options *options, uint8_t **bytes,
                                      size_t *len);

/* ------------------------------------------------------------------ mapping */

typedef struct fx_vfs_map fx_vfs_map;

/* The whole of the file at path, read-only, paged in as it is touched.
 * FX_VFS_UNSUPPORTED where there is no mapping; FX_VFS_CORRUPT for an empty
 * file, which no platform maps. */
FX_VFS_API fx_vfs_status fx_vfs_map_open(const uint8_t *path, size_t len, fx_vfs_map **out);
FX_VFS_API const uint8_t *fx_vfs_map_bytes(const fx_vfs_map *map, size_t *len);
FX_VFS_API void fx_vfs_map_close(fx_vfs_map *map);

/* ------------------------------------------------------------------ watching */

typedef struct fx_vfs_watch fx_vfs_watch;
typedef struct fx_vfs_notify fx_vfs_notify;

typedef enum fx_vfs_change_kind {
    FX_VFS_ADDED = 0,
    FX_VFS_CHANGED = 1,
    FX_VFS_REMOVED = 2,
} fx_vfs_change_kind;

typedef struct fx_vfs_change {
    const uint8_t *path;
    size_t len;
    fx_vfs_change_kind kind;
} fx_vfs_change;

FX_VFS_API fx_vfs_status fx_vfs_watch_create(fx_vfs_watch **out);
FX_VFS_API void fx_vfs_watch_destroy(fx_vfs_watch *watch);
/* Watch one path, which need not exist yet. */
FX_VFS_API fx_vfs_status fx_vfs_watch_add(fx_vfs_watch *watch, const uint8_t *path, size_t len);
/* Watch whatever matches glob, now and as it appears. */
FX_VFS_API fx_vfs_status fx_vfs_watch_add_glob(fx_vfs_watch *watch, const uint8_t *glob, size_t len);
FX_VFS_API void fx_vfs_watch_forget(fx_vfs_watch *watch, const uint8_t *path, size_t len);
/* How long a change must hold still before it is reported (100 ms): an
 * editor's save is a truncate, a write and a close. */
FX_VFS_API void fx_vfs_watch_set_settle(fx_vfs_watch *watch, int64_t nanoseconds);
/* Ask notify first, and skip a poll when nothing moved. */
FX_VFS_API void fx_vfs_watch_use_notify(fx_vfs_watch *watch, fx_vfs_notify *notify);
FX_VFS_API size_t fx_vfs_watch_count(const fx_vfs_watch *watch);
/* What changed in files since the last poll, borrowed until the next one. A
 * change of which mount answers is a change. */
FX_VFS_API fx_vfs_status fx_vfs_watch_poll(fx_vfs_watch *watch, fx_vfs *files, const fx_vfs_change **changes, size_t *count);

/* Whether this target can notify: Windows and Linux. */
FX_VFS_API bool fx_vfs_notify_supported(void);
FX_VFS_API fx_vfs_status fx_vfs_notify_create(fx_vfs_notify **out);
FX_VFS_API void fx_vfs_notify_destroy(fx_vfs_notify *notify);
/* Watch the tree at path, the same path a directory was mounted from. */
FX_VFS_API fx_vfs_status fx_vfs_notify_add(fx_vfs_notify *notify, const uint8_t *path, size_t len);
/* Whether anything under any tree moved since the last drain. */
FX_VFS_API bool fx_vfs_notify_drain(fx_vfs_notify *notify);

#ifdef __cplusplus
}
#endif

#endif /* FLUXION_VFS_H */
