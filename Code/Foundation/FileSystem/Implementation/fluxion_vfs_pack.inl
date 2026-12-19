/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* Reading a pack: [header 48][chunks...][index][footer 88].
 *
 * The index is a fluxion-data frame of every entry: its path, where its
 * chunks start, how many bytes they take and hold, its nonce, its
 * compression, and each chunk's stored length and check. A chunk holds 64 KiB
 * of the entry, the last one the rest; deflated, each chunk is a raw deflate
 * stream of its own. A sealed pack's chunks are AES-256-GCM with the entry's
 * path as associated data, and their check is the tag; otherwise the check is
 * the first 16 bytes of the stored chunk's SHA-256. Keys come from the pack's
 * key by HKDF-SHA256 over the header's salt. A hidden index is sealed too,
 * with the header as associated data; a signature is Ed25519 over header,
 * stored index and index tag. */

#define PACK_MAX_STORED (FX_VFS_PACK_CHUNK_LEN + FX_VFS_PACK_CHUNK_LEN / 2)

static const char index_schema[] =
    "struct{entries:[]struct{path:[]u8,offset:u64,stored:u64,size:u64,nonce:u64,"
    "compression:enum(u8){none,flate},chunks:[]struct{stored:u32,check:[16]u8}}}";

static uint64_t index_fingerprint(void) { return fx_data_fingerprint(index_schema, sizeof index_schema - 1); }

typedef struct pack_keys {
    uint8_t chunks[32], index[32], check[16];
} pack_keys;

static void draw_keys(pack_keys *k, const uint8_t key[32], const uint8_t salt[16]) {
    uint8_t prk[32];
    fx_crypto_hkdf_sha256_extract(prk, salt, 16, key, 32);
    fx_crypto_hkdf_sha256_expand(k->chunks, 32, prk, "fluxion pack: chunks", 20);
    fx_crypto_hkdf_sha256_expand(k->index, 32, prk, "fluxion pack: index", 19);
    fx_crypto_hkdf_sha256_expand(k->check, 16, prk, "fluxion pack: key check", 23);
    fx_crypto_wipe(prk, sizeof prk);
}

static void chunk_nonce(uint8_t nonce[12], uint64_t entry_nonce, uint32_t chunk) {
    fx_crypto_store64_le(nonce, entry_nonce);
    nonce[8] = (uint8_t)chunk, nonce[9] = (uint8_t)(chunk >> 8), nonce[10] = (uint8_t)(chunk >> 16), nonce[11] = (uint8_t)(chunk >> 24);
}

static void check_of(uint8_t check[16], const uint8_t *stored, size_t len) {
    uint8_t digest[32];
    fx_crypto_sha256(digest, stored, len);
    memcpy(check, digest, 16);
}

typedef struct pack_chunk {
    uint32_t stored;
    uint8_t check[16];
} pack_chunk;

typedef struct pack_entry {
    fx_vfs_name name; /* first: the name set reads it */
    uint64_t offset, stored, size, nonce;
    uint32_t chunks, first;
    uint8_t compression;
} pack_entry;

struct fx_vfs_pack {
    /* The whole pack, when it is in memory or mapped. */
    const uint8_t *bytes;
    size_t len;
    /* Otherwise a file, from base on. */
    os_file file;
    bool has_file, owns_file, mapped;
    uint64_t base;
    os_mapping mapping;
    uint8_t flags;
    bool verify;
    fx_crypto_aes_gcm *chunk_key;
    /* The index as read or opened, when the entries' paths cannot borrow
     * the pack's own bytes. */
    uint8_t *index;
    pack_entry *entries;
    size_t count;
    pack_chunk *chunks;
    name_set names;
};

/* n bytes from at bytes into the pack. */
static fx_vfs_status pack_fetch(const fx_vfs_pack *p, uint8_t *into, size_t n, uint64_t at) {
    if (p->bytes) {
        memcpy(into, p->bytes + at, n);
        return FX_VFS_OK;
    }
    size_t got;
    fx_vfs_status st = os_read_at(p->file, into, n, p->base + at, &got);
    return st ? st : got == n ? FX_VFS_OK : FX_VFS_CORRUPT;
}

static fx_vfs_status pack_decode(fx_vfs_pack *p, const uint8_t *index, size_t len) {
    fx_data_reader r;
    int st = fx_data_reader_open(&r, index, len, index_fingerprint(), 1);
    if (st == FX_DATA_SCHEMA_MISMATCH || st == FX_DATA_NOT_FLUXION_DATA || st == FX_DATA_UNSUPPORTED_VERSION) return FX_VFS_UNSUPPORTED_PACK;
    size_t count = 0, chunk_capacity = 0, chunk_count = 0;
    if (st || fx_data_read_count(&r, 7, &count)) return FX_VFS_CORRUPT;
    if (!(p->entries = calloc(count ? count : 1, sizeof *p->entries))) return FX_VFS_OUT_OF_MEMORY;
    for (size_t i = 0; i < count; i++) {
        pack_entry *e = &p->entries[i];
        uint64_t compression = 0;
        size_t chunks = 0;
        if (fx_data_read_bytes(&r, &e->name.bytes, &e->name.len) || fx_data_read_uint(&r, 64, &e->offset) ||
            fx_data_read_uint(&r, 64, &e->stored) || fx_data_read_uint(&r, 64, &e->size) || fx_data_read_uint(&r, 64, &e->nonce) ||
            fx_data_read_uint(&r, 8, &compression) || compression > 1 || fx_data_read_count(&r, 17, &chunks) || chunks > UINT32_MAX)
            return FX_VFS_CORRUPT;
        e->compression = (uint8_t)compression, e->chunks = (uint32_t)chunks, e->first = (uint32_t)chunk_count;
        if (chunk_count + chunks > UINT32_MAX) return FX_VFS_CORRUPT;
        while (chunk_count + chunks > chunk_capacity) {
            size_t cap = chunk_capacity ? chunk_capacity * 2 : count + 16;
            pack_chunk *bigger = realloc(p->chunks, cap * sizeof *bigger);
            if (!bigger) return FX_VFS_OUT_OF_MEMORY;
            p->chunks = bigger, chunk_capacity = cap;
        }
        for (size_t c = 0; c < chunks; c++) {
            uint64_t stored = 0;
            const uint8_t *check;
            if (fx_data_read_uint(&r, 32, &stored) || fx_data_read_raw(&r, 16, &check)) return FX_VFS_CORRUPT;
            p->chunks[chunk_count].stored = (uint32_t)stored;
            memcpy(p->chunks[chunk_count++].check, check, 16);
        }
    }
    if (fx_data_reader_remaining(&r)) return FX_VFS_CORRUPT;
    p->count = count;
    return FX_VFS_OK;
}

/* Everything that must hold before a single entry is read: sorted, unique,
 * normalized, inside the chunks, and chunked the way its size says. */
static fx_vfs_status pack_check(fx_vfs_pack *p, uint64_t blobs_end) {
    for (size_t i = 0; i < p->count; i++) {
        const pack_entry *e = &p->entries[i];
        if (i && name_order(&p->entries[i - 1].name, &e->name) >= 0) return FX_VFS_CORRUPT;
        if (!fx_vfs_path_is_normal(e->name.bytes, e->name.len, FX_VFS_LAX)) return FX_VFS_CORRUPT;
        if (e->offset < FX_VFS_PACK_HEADER_SIZE || e->stored > blobs_end - FX_VFS_PACK_HEADER_SIZE || e->offset > blobs_end - e->stored)
            return FX_VFS_CORRUPT;
        if (e->chunks != fx_vfs_pack_chunk_count(e->size)) return FX_VFS_CORRUPT;
        uint64_t stored = 0;
        for (uint32_t c = 0; c < e->chunks; c++) {
            uint32_t n = p->chunks[e->first + c].stored;
            stored += n;
            if (n > PACK_MAX_STORED) return FX_VFS_CORRUPT;
            if (!e->compression && n != fx_vfs_pack_chunk_size(e->size, c)) return FX_VFS_CORRUPT;
        }
        if (stored != e->stored) return FX_VFS_CORRUPT;
        if (!set_put(&p->names, e->name.bytes, e->name.len, i)) return FX_VFS_OUT_OF_MEMORY;
    }
    return FX_VFS_OK;
}

/* Everything about opening once header, footer and stored index are in
 * hand. A stored index in owned memory becomes the pack's. */
static fx_vfs_status pack_load(fx_vfs_pack *p, const uint8_t *head, const uint8_t *foot, const uint8_t *stored_index, size_t index_len,
                               uint8_t *owned_index, uint64_t at, const fx_vfs_pack_options *o) {
    p->index = owned_index;
    fx_vfs_status st = fx_vfs_pack_check_header(head, &p->flags);
    if (st) return st;
    p->verify = !(o && o->skip_verify);

    pack_keys keys;
    if (p->flags & (FX_VFS_PACK_SEALED | FX_VFS_PACK_HIDDEN)) {
        if (!o || !o->key) return FX_VFS_KEY_NEEDED;
        draw_keys(&keys, o->key, head + 8);
        if (!fx_crypto_equal(keys.check, head + 24, 16)) return FX_VFS_WRONG_KEY;
        if (!(p->chunk_key = malloc(sizeof *p->chunk_key))) return FX_VFS_OUT_OF_MEMORY;
        fx_crypto_aes_gcm_init(p->chunk_key, keys.chunks);
    }

    if (o && o->signed_by) {
        fx_crypto_part parts[3] = {{head, FX_VFS_PACK_HEADER_SIZE}, {stored_index, index_len}, {foot, 16}};
        if (!(p->flags & FX_VFS_PACK_SIGNED) || !fx_crypto_ed25519_verify(foot + 16, parts, 3, o->signed_by)) return FX_VFS_NOT_SIGNED;
    }

    const uint8_t *index = stored_index;
    if (p->flags & FX_VFS_PACK_HIDDEN) {
        if (!owned_index) {
            if (!(p->index = owned_index = malloc(index_len ? index_len : 1))) return FX_VFS_OUT_OF_MEMORY;
        }
        fx_crypto_aes_gcm index_key;
        static const uint8_t zero_nonce[12];
        fx_crypto_aes_gcm_init(&index_key, keys.index);
        bool opened = fx_crypto_aes_gcm_open(&index_key, owned_index, foot, stored_index, index_len, head, FX_VFS_PACK_HEADER_SIZE, zero_nonce);
        fx_crypto_wipe(&index_key, sizeof index_key);
        /* The key check passed, so a seal that does not open is damage. */
        if (!opened) return FX_VFS_CORRUPT;
        index = owned_index;
    }
    fx_crypto_wipe(&keys, sizeof keys);
    st = pack_decode(p, index, index_len);
    return st ? st : pack_check(p, at);
}

FX_VFS_API void fx_vfs_pack_close(fx_vfs_pack *p) {
    if (!p) return;
    if (p->mapped) os_unmap(p->bytes, p->len, &p->mapping);
    if (p->owns_file) os_close(p->file);
    if (p->chunk_key) {
        fx_crypto_wipe(p->chunk_key, sizeof *p->chunk_key);
        free(p->chunk_key);
    }
    free(p->index);
    free(p->entries);
    free(p->chunks);
    set_free(&p->names);
    free(p);
}

static fx_vfs_status pack_done(fx_vfs_pack *p, fx_vfs_status st, fx_vfs_pack **out) {
    if (st) {
        fx_vfs_pack_close(p);
        return st;
    }
    *out = p;
    return FX_VFS_OK;
}

static fx_vfs_status pack_in_memory(fx_vfs_pack *p, const fx_vfs_pack_options *o) {
    if (p->len < FX_VFS_PACK_HEADER_SIZE + FX_VFS_PACK_FOOTER_SIZE) return FX_VFS_UNSUPPORTED_PACK;
    const uint8_t *foot = p->bytes + p->len - FX_VFS_PACK_FOOTER_SIZE;
    uint64_t at;
    fx_vfs_status st = fx_vfs_pack_index_offset(foot, p->len, &at);
    return st ? st : pack_load(p, p->bytes, foot, p->bytes + at, (size_t)(p->len - FX_VFS_PACK_FOOTER_SIZE - at), NULL, at, o);
}

FX_VFS_API fx_vfs_status fx_vfs_pack_from_bytes(const uint8_t *bytes, size_t len, const fx_vfs_pack_options *options, fx_vfs_pack **out) {
    if (!out || (!bytes && len)) return FX_VFS_INVALID_ARGUMENT;
    fx_vfs_pack *p = calloc(1, sizeof *p);
    if (!p) return FX_VFS_OUT_OF_MEMORY;
    p->bytes = bytes, p->len = len;
    return pack_done(p, pack_in_memory(p, options), out);
}

/* A virtual path, a pointer and a length, as the system wants it. */
static bool c_path(char *out, const uint8_t *path, size_t len) {
    if (!path || !len || len >= OS_PATH_MAX || memchr(path, 0, len)) return false;
    memcpy(out, path, len);
    out[len] = 0;
    return true;
}

FX_VFS_API fx_vfs_status fx_vfs_pack_map(const uint8_t *path, size_t len, const fx_vfs_pack_options *options, fx_vfs_pack **out) {
    char name[OS_PATH_MAX];
    if (!out || !c_path(name, path, len)) return FX_VFS_INVALID_ARGUMENT;
    fx_vfs_pack *p = calloc(1, sizeof *p);
    if (!p) return FX_VFS_OUT_OF_MEMORY;
    fx_vfs_status st = os_map(name, &p->bytes, &p->len, &p->mapping);
    if (!st) p->mapped = true, st = pack_in_memory(p, options);
    return pack_done(p, st, out);
}

FX_VFS_API fx_vfs_status fx_vfs_pack_open_region(const uint8_t *path, size_t len, uint64_t start, uint64_t length,
                                                 const fx_vfs_pack_options *options, fx_vfs_pack **out) {
    char name[OS_PATH_MAX];
    if (!out || !c_path(name, path, len)) return FX_VFS_INVALID_ARGUMENT;
    fx_vfs_pack *p = calloc(1, sizeof *p);
    if (!p) return FX_VFS_OUT_OF_MEMORY;
    fx_vfs_status st = os_open(name, &p->file);
    if (st) return pack_done(p, st, out);
    p->has_file = p->owns_file = true, p->base = start;
    if (length == UINT64_MAX) {
        if ((st = os_size(p->file, &length))) return pack_done(p, st, out);
        length -= start < length ? start : length;
    }
    if (length < FX_VFS_PACK_HEADER_SIZE + FX_VFS_PACK_FOOTER_SIZE) return pack_done(p, FX_VFS_UNSUPPORTED_PACK, out);
    uint8_t head[FX_VFS_PACK_HEADER_SIZE], foot[FX_VFS_PACK_FOOTER_SIZE];
    uint64_t at = 0;
    if ((st = pack_fetch(p, head, sizeof head, 0)) || (st = pack_fetch(p, foot, sizeof foot, length - sizeof foot)) ||
        (st = fx_vfs_pack_index_offset(foot, length, &at)))
        return pack_done(p, st, out);
    size_t index_len = (size_t)(length - FX_VFS_PACK_FOOTER_SIZE - at);
    uint8_t *index = malloc(index_len ? index_len : 1);
    if (!index) return pack_done(p, FX_VFS_OUT_OF_MEMORY, out);
    if ((st = pack_fetch(p, index, index_len, at))) {
        free(index);
        return pack_done(p, st, out);
    }
    return pack_done(p, pack_load(p, head, foot, index, index_len, index, at, options), out);
}

FX_VFS_API fx_vfs_status fx_vfs_pack_open(const uint8_t *path, size_t len, const fx_vfs_pack_options *options, fx_vfs_pack **out) {
    return fx_vfs_pack_open_region(path, len, 0, UINT64_MAX, options, out);
}

FX_VFS_API uint8_t fx_vfs_pack_flags(const fx_vfs_pack *p) { return p ? p->flags : 0; }
FX_VFS_API size_t fx_vfs_pack_count(const fx_vfs_pack *p) { return p ? p->count : 0; }

FX_VFS_API bool fx_vfs_pack_entry_at(const fx_vfs_pack *p, size_t index, fx_vfs_pack_entry *entry) {
    if (!p || index >= p->count) return false;
    const pack_entry *e = &p->entries[index];
    *entry = (fx_vfs_pack_entry){e->name.bytes, e->name.len, e->offset, e->stored, e->size, e->chunks, (fx_vfs_compression)e->compression};
    return true;
}

static const pack_entry *pack_find(const fx_vfs_pack *p, const uint8_t *path, size_t len) {
    size_t i = set_find(&p->names, p->entries, sizeof *p->entries, path, len);
    return i == SIZE_MAX ? NULL : &p->entries[i];
}

FX_VFS_API bool fx_vfs_pack_find(const fx_vfs_pack *p, const uint8_t *path, size_t len, size_t *index) {
    const pack_entry *e = p ? pack_find(p, path, len) : NULL;
    if (e && index) *index = (size_t)(e - p->entries);
    return e != NULL;
}

FX_VFS_API bool fx_vfs_pack_slice(const fx_vfs_pack *p, const uint8_t *path, size_t len, const uint8_t **bytes, size_t *size) {
    const pack_entry *e = p && p->bytes && !(p->flags & FX_VFS_PACK_SEALED) ? pack_find(p, path, len) : NULL;
    if (!e || e->compression) return false;
    *bytes = p->bytes + e->offset, *size = (size_t)e->size;
    return true;
}

FX_VFS_API void fx_vfs_public_key(uint8_t public_key[32], const uint8_t seed[32]) { fx_crypto_ed25519_public_key(public_key, seed); }

/* ------------------------------------------------------------------ chunks */

/* The largest stored chunk of an entry. */
static uint32_t largest_chunk(const fx_vfs_pack *p, const pack_entry *e) {
    uint32_t largest = 0;
    for (uint32_t c = 0; c < e->chunks; c++)
        if (p->chunks[e->first + c].stored > largest) largest = p->chunks[e->first + c].stored;
    return largest;
}

/* Chunk c of e, stored at at, checked and undone into out, which takes its
 * whole size. scratch holds the largest stored chunk of a deflated entry. */
static fx_vfs_status pack_chunk_into(const fx_vfs_pack *p, const pack_entry *e, uint32_t c, uint64_t at, uint8_t *out, uint8_t *scratch,
                                     fx_inflate_tables *tables) {
    const pack_chunk *chunk = &p->chunks[e->first + c];
    size_t want = fx_vfs_pack_chunk_size(e->size, c), n = chunk->stored;
    uint8_t *work = e->compression ? scratch : out;
    const uint8_t *stored;
    if (p->bytes) {
        stored = p->bytes + at;
    } else {
        fx_vfs_status st = pack_fetch(p, work, n, at);
        if (st) return st;
        stored = work;
    }
    if (p->chunk_key) {
        uint8_t nonce[12];
        chunk_nonce(nonce, e->nonce, c);
        if (!fx_crypto_aes_gcm_open(p->chunk_key, work, chunk->check, stored, n, e->name.bytes, e->name.len, nonce)) return FX_VFS_CORRUPT;
        stored = work;
    } else if (p->verify) {
        uint8_t check[16];
        check_of(check, stored, n);
        if (memcmp(check, chunk->check, 16) != 0) return FX_VFS_CORRUPT;
    }
    if (e->compression) {
        size_t written = 0;
        if (fx_inflate(tables, stored, n, out, want, &written) != FX_INFLATE_OK || written != want) return FX_VFS_CORRUPT;
    } else if (stored != out) {
        memcpy(out, stored, want);
    }
    return FX_VFS_OK;
}

/* The whole of e into out, which takes its size. */
static fx_vfs_status pack_entry_into(const fx_vfs_pack *p, const pack_entry *e, uint8_t *out) {
    uint8_t *scratch = NULL;
    fx_inflate_tables *tables = NULL;
    if (e->compression) {
        if (!(scratch = malloc(largest_chunk(p, e) + sizeof *tables))) return FX_VFS_OUT_OF_MEMORY;
        tables = (fx_inflate_tables *)scratch, scratch += sizeof *tables;
    }
    fx_vfs_status st = FX_VFS_OK;
    uint64_t at = e->offset;
    for (uint32_t c = 0; c < e->chunks && !st; c++) {
        st = pack_chunk_into(p, e, c, at, out + (size_t)c * FX_VFS_PACK_CHUNK_LEN, scratch, tables);
        at += p->chunks[e->first + c].stored;
    }
    free(tables);
    return st;
}

/* ------------------------------------------------------------------ as a source */

static fx_vfs_status pack_stat(void *self, const uint8_t *path, size_t len, fx_vfs_stat *stat, bool *found) {
    const pack_entry *e = pack_find(self, path, len);
    *found = e != NULL;
    /* No mtime: a pack does not change, which lets a watch pass it over. */
    if (e && stat) *stat = (fx_vfs_stat){e->size, 0, false};
    return FX_VFS_OK;
}

static fx_vfs_status pack_read(void *self, const uint8_t *path, size_t len, uint64_t limit, uint8_t **bytes, size_t *size) {
    const pack_entry *e = pack_find(self, path, len);
    if (!e) return FX_VFS_NOT_FOUND;
    if (e->size > limit) return FX_VFS_TOO_LARGE;
    if (e->size > SIZE_MAX) return FX_VFS_OUT_OF_MEMORY;
    uint8_t *out = fx_vfs_alloc((size_t)e->size);
    if (!out) return FX_VFS_OUT_OF_MEMORY;
    fx_vfs_status st = pack_entry_into(self, e, out);
    if (st) {
        fx_vfs_free(out);
        return st;
    }
    *bytes = out, *size = (size_t)e->size;
    return FX_VFS_OK;
}

static fx_vfs_status pack_list(void *self, const uint8_t *glob, size_t len, fx_vfs_listing *into) {
    const fx_vfs_pack *p = self;
    /* The entries are sorted: those under the glob's fixed start are a run. */
    size_t fixed = glob_literal(glob, len), lo = 0, hi = p->count;
    if (fixed) {
        fx_vfs_name key = {glob, fixed};
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            if (name_order(&p->entries[mid].name, &key) < 0) lo = mid + 1;
            else hi = mid;
        }
        hi = p->count;
    }
    for (size_t i = lo; i < hi; i++) {
        const fx_vfs_name *n = &p->entries[i].name;
        if (fixed && (n->len < fixed || memcmp(n->bytes, glob, fixed) != 0)) break;
        if (!fx_vfs_glob_match(glob, len, n->bytes, n->len)) continue;
        fx_vfs_status st = fx_vfs_listing_add(into, n->bytes, n->len);
        if (st) return st;
    }
    return FX_VFS_OK;
}

/* A sealed, deflated or checked entry, a chunk at a time. */
typedef struct pack_stream {
    const fx_vfs_pack *p;
    const pack_entry *e;
    uint32_t next;
    uint64_t at;
    uint8_t *out, *scratch;
    fx_inflate_tables *tables;
} pack_stream;

static fx_vfs_status pack_stream_next(fx_vfs_stream *s, const uint8_t **piece, size_t *len) {
    pack_stream *r = s->self;
    *len = 0;
    if (r->next == r->e->chunks) return FX_VFS_OK;
    const pack_chunk *chunk = &r->p->chunks[r->e->first + r->next];
    size_t want = fx_vfs_pack_chunk_size(r->e->size, r->next);
    /* In memory and as it is: checked where it lies, and handed out there. */
    if (r->p->bytes && !r->p->chunk_key && !r->e->compression) {
        const uint8_t *stored = r->p->bytes + r->at;
        uint8_t check[16];
        if (r->p->verify && (check_of(check, stored, want), memcmp(check, chunk->check, 16) != 0)) return FX_VFS_CORRUPT;
        *piece = stored;
    } else {
        fx_vfs_status st = pack_chunk_into(r->p, r->e, r->next, r->at, r->out, r->scratch, r->tables);
        if (st) return st;
        *piece = r->out;
    }
    r->at += chunk->stored, r->next++;
    *len = want;
    return FX_VFS_OK;
}

static fx_vfs_status pack_stream_read(fx_vfs_stream *s, uint8_t *into, size_t capacity, size_t *got) {
    pack_stream *r = s->self;
    *got = 0;
    if (r->next == r->e->chunks) return FX_VFS_OK;
    size_t want = fx_vfs_pack_chunk_size(r->e->size, r->next);
    if (capacity >= want) {
        /* Room for the whole chunk: undone straight into the caller's. */
        fx_vfs_status st = pack_chunk_into(r->p, r->e, r->next, r->at, into, r->scratch, r->tables);
        if (st) return st;
        r->at += r->p->chunks[r->e->first + r->next].stored, r->next++;
        *got = want;
        return FX_VFS_OK;
    }
    fx_vfs_status st = pack_stream_next(s, &s->left, &s->left_len);
    if (st) return st;
    memcpy(into, s->left, capacity);
    s->left += capacity, s->left_len -= capacity;
    *got = capacity;
    return FX_VFS_OK;
}

static const stream_kind pack_stream_kind = {pack_stream_read, pack_stream_next, NULL};

static fx_vfs_status pack_open_entry(const fx_vfs_pack *p, const pack_entry *e, fx_vfs_stream **stream) {
    /* Stored as it is, in the clear, unchecked: the chunks lie end to end
     * and are the bytes, read where they are. */
    if (!p->chunk_key && !e->compression && !p->verify) {
        if (p->bytes) return fx_vfs_stream_from_memory(p->bytes + e->offset, (size_t)e->size, stream);
        return file_stream_new(p->file, false, p->base + e->offset, e->size, stream);
    }
    size_t out = e->size < FX_VFS_PACK_CHUNK_LEN ? (size_t)e->size : FX_VFS_PACK_CHUNK_LEN;
    size_t scratch = e->compression ? largest_chunk(p, e) : 0;
    size_t tables = e->compression ? sizeof(fx_inflate_tables) : 0;
    pack_stream *r = stream_make(&pack_stream_kind, sizeof *r + tables + out + scratch, e->size, stream);
    if (!r) return FX_VFS_OUT_OF_MEMORY;
    uint8_t *at = (uint8_t *)(r + 1);
    *r = (pack_stream){p, e, 0, e->offset, at + tables, at + tables + out, tables ? (fx_inflate_tables *)at : NULL};
    return FX_VFS_OK;
}

static fx_vfs_status pack_open_path(void *self, const uint8_t *path, size_t len, fx_vfs_stream **stream) {
    const pack_entry *e = pack_find(self, path, len);
    return e ? pack_open_entry(self, e, stream) : FX_VFS_NOT_FOUND;
}

static void pack_destroy(void *self) { fx_vfs_pack_close(self); }

static const fx_vfs_source_vtable pack_vtable = {pack_stat, pack_read, pack_list, pack_open_path, NULL, NULL, NULL};
static const fx_vfs_source_vtable pack_owned_vtable = {pack_stat, pack_read, pack_list, pack_open_path, NULL, NULL, pack_destroy};

FX_VFS_API void fx_vfs_pack_source(fx_vfs_pack *pack, fx_vfs_source *source) { *source = (fx_vfs_source){pack, &pack_vtable, false}; }
