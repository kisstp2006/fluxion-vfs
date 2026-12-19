/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* Making a pack: the header, each entry's chunks as it is added, then at
 * finish the carried entries, the index, its seal, the signature and the
 * footer. */

typedef struct build_entry {
    fx_vfs_name name; /* first: the name set reads it */
    uint64_t offset, stored, size, nonce;
    pack_chunk *chunks;
    uint32_t count;
    uint8_t compression;
    /* Written, and not taken out since. */
    bool live;
} build_entry;

struct fx_vfs_builder {
    fx_vfs_status (*write)(void *context, const uint8_t *bytes, size_t len);
    void *context;
    os_file file;
    bool has_file, hidden, signs, finished;
    /* Where the bytes go when there is neither a write function nor a file. */
    uint8_t *memory;
    size_t memory_len, memory_capacity;
    uint8_t header[FX_VFS_PACK_HEADER_SIZE];
    fx_crypto_aes_gcm *chunk_key;
    uint8_t index_key[32], seed[32];
    uint64_t at, next_nonce;
    build_entry *entries;
    size_t count, capacity;
    name_set seen;
    arena names;
    const fx_vfs_pack *from;
    bool *dropped;
    fx_deflate_state *deflate;
    /* The first failure to write, which every later call returns. */
    fx_vfs_status failed;
};

static fx_vfs_status emit(fx_vfs_builder *b, const uint8_t *bytes, size_t len) {
    if (b->failed) return b->failed;
    fx_vfs_status st = FX_VFS_OK;
    if (b->write) {
        st = b->write(b->context, bytes, len);
    } else if (b->has_file) {
        st = os_write(b->file, bytes, len);
    } else if (len) {
        if (b->memory_capacity - b->memory_len < len) {
            size_t cap = b->memory_capacity ? b->memory_capacity : 1 << 16;
            while (cap - b->memory_len < len) cap *= 2;
            uint8_t *bigger = handed_grow(b->memory, cap);
            if (!bigger) st = FX_VFS_OUT_OF_MEMORY;
            else b->memory = bigger, b->memory_capacity = cap;
        }
        if (!st) memcpy(b->memory + b->memory_len, bytes, len), b->memory_len += len;
    }
    if (st) b->failed = st;
    else b->at += len;
    return st;
}

FX_VFS_API void fx_vfs_builder_destroy(fx_vfs_builder *b) {
    if (!b) return;
    for (size_t i = 0; i < b->count; i++) free(b->entries[i].chunks);
    free(b->entries);
    set_free(&b->seen);
    arena_free(&b->names);
    if (b->chunk_key) {
        fx_crypto_wipe(b->chunk_key, sizeof *b->chunk_key);
        free(b->chunk_key);
    }
    fx_crypto_wipe(b->index_key, sizeof b->index_key);
    fx_crypto_wipe(b->seed, sizeof b->seed);
    free(b->dropped);
    free(b->deflate);
    fx_vfs_free(b->memory);
    if (b->has_file) os_close(b->file);
    free(b);
}

static fx_vfs_status builder_new(const fx_vfs_builder_options *o, const os_file *file, fx_vfs_builder **out) {
    if (!out || (o && o->seal_key && !o->salt)) return FX_VFS_INVALID_ARGUMENT;
    fx_vfs_builder *b = calloc(1, sizeof *b);
    if (!b) {
        if (file) os_close(*file);
        return FX_VFS_OUT_OF_MEMORY;
    }
    if (file) b->file = *file, b->has_file = true;
    else if (o) b->write = o->write, b->context = o->context;
    b->next_nonce = 1;
    uint8_t flags = 0;
    pack_keys keys = {0};
    fx_vfs_status st = FX_VFS_OK;
    if (o && o->seal_key) {
        draw_keys(&keys, o->seal_key, o->salt);
        if (!(b->chunk_key = malloc(sizeof *b->chunk_key))) st = FX_VFS_OUT_OF_MEMORY;
        else fx_crypto_aes_gcm_init(b->chunk_key, keys.chunks);
        memcpy(b->index_key, keys.index, 32);
        b->hidden = !o->show_index;
        flags |= FX_VFS_PACK_SEALED | (b->hidden ? FX_VFS_PACK_HIDDEN : 0);
    }
    if (o && o->sign_seed) memcpy(b->seed, o->sign_seed, 32), b->signs = true, flags |= FX_VFS_PACK_SIGNED;
    if (o && o->from) {
        b->from = o->from;
        if (!(b->dropped = calloc(o->from->count + 1, sizeof *b->dropped))) st = FX_VFS_OUT_OF_MEMORY;
    }
    fx_vfs_pack_write_header(b->header, flags, o && o->seal_key ? o->salt : NULL, o && o->seal_key ? keys.check : NULL);
    fx_crypto_wipe(&keys, sizeof keys);
    if (!st) st = emit(b, b->header, sizeof b->header);
    if (st) {
        fx_vfs_builder_destroy(b);
        return st;
    }
    *out = b;
    return FX_VFS_OK;
}

FX_VFS_API fx_vfs_status fx_vfs_builder_create(const fx_vfs_builder_options *options, fx_vfs_builder **out) {
    return builder_new(options, NULL, out);
}

FX_VFS_API fx_vfs_status fx_vfs_builder_create_file(const uint8_t *path, size_t len, const fx_vfs_builder_options *options,
                                                    fx_vfs_builder **out) {
    char name[OS_PATH_MAX];
    if (!out || !c_path(name, path, len)) return FX_VFS_INVALID_ARGUMENT;
    os_file file;
    fx_vfs_status st = os_create(name, &file);
    return st ? st : builder_new(options, &file, out);
}

/* Normalize path and hold it for an entry about to be written. */
static fx_vfs_status claim(fx_vfs_builder *b, const uint8_t *path, size_t len) {
    if (b->finished) return FX_VFS_INVALID_ARGUMENT;
    uint8_t buf[FX_VFS_PATH_MAX];
    size_t n = 0;
    fx_vfs_status st = fx_vfs_path_normalize(buf, sizeof buf, path, len, FX_VFS_PORTABLE, &n);
    if (st) return st;
    size_t carried;
    if (set_find(&b->seen, b->entries, sizeof *b->entries, buf, n) != SIZE_MAX ||
        (b->from && fx_vfs_pack_find(b->from, buf, n, &carried) && !b->dropped[carried]))
        return FX_VFS_DUPLICATE_PATH;
    const uint8_t *name = arena_copy(&b->names, buf, n);
    if (!name || !GROW(b->entries, b->capacity, b->count) || !set_put(&b->seen, name, n, b->count)) return FX_VFS_OUT_OF_MEMORY;
    b->entries[b->count++] = (build_entry){.name = {name, n}};
    return FX_VFS_OK;
}

/* Let go of the last name claimed. */
static void unclaim(fx_vfs_builder *b) {
    build_entry *e = &b->entries[--b->count];
    set_remove(&b->seen, e->name.bytes, e->name.len, b->count);
    free(e->chunks);
}

/* An entry deflated and sealed, ready to be written. */
typedef struct prepared {
    uint8_t *stored; /* null: the bytes as they are */
    size_t stored_len;
    pack_chunk *chunks;
    uint8_t compression;
    fx_vfs_status status;
} prepared;

static bool wants_deflate(size_t len, fx_vfs_how how) { return how != FX_VFS_STORE && len; }

static void prepare(const fx_vfs_builder *b, prepared *r, const fx_vfs_name *name, uint64_t nonce, const uint8_t *bytes, size_t len,
                    fx_vfs_how how, fx_deflate_state *deflate) {
    uint32_t count = (uint32_t)fx_vfs_pack_chunk_count(len);
    *r = (prepared){NULL, len, malloc((count ? count : 1) * sizeof(pack_chunk)), 0, FX_VFS_OK};
    if (!r->chunks || (wants_deflate(len, how) && !deflate)) goto out_of_memory;
    if (wants_deflate(len, how)) {
        size_t capacity = len + (size_t)count * 40 + 64, at = 0;
        uint8_t *out = malloc(capacity);
        if (!out) goto out_of_memory;
        for (uint32_t c = 0; c < count; c++) {
            size_t n = fx_vfs_pack_chunk_size(len, c);
            size_t w = fx_deflate(deflate, bytes + (size_t)c * FX_VFS_PACK_CHUNK_LEN, n, out + at, capacity - at);
            r->chunks[c].stored = (uint32_t)w;
            at += w;
        }
        if (how == FX_VFS_DEFLATE || at + len / 16 < len) r->stored = out, r->stored_len = at, r->compression = 1;
        else free(out);
    }
    if (!r->compression) {
        for (uint32_t c = 0; c < count; c++) r->chunks[c].stored = fx_vfs_pack_chunk_size(len, c);
        if (b->chunk_key && !(r->stored = malloc(len ? len : 1))) goto out_of_memory;
    }
    size_t at = 0;
    for (uint32_t c = 0; c < count; c++) {
        size_t n = r->chunks[c].stored;
        if (b->chunk_key) {
            uint8_t nonce12[12];
            chunk_nonce(nonce12, nonce, c);
            const uint8_t *plain = r->compression ? r->stored + at : bytes + at;
            fx_crypto_aes_gcm_seal(b->chunk_key, r->stored + at, r->chunks[c].check, plain, n, name->bytes, name->len, nonce12);
        } else {
            check_of(r->chunks[c].check, (r->stored ? r->stored : bytes) + at, n);
        }
        at += n;
    }
    return;
out_of_memory:
    free(r->chunks), free(r->stored);
    *r = (prepared){.status = FX_VFS_OUT_OF_MEMORY};
}

/* Write the entry claimed at index, as prepared. */
static fx_vfs_status record(fx_vfs_builder *b, size_t index, const uint8_t *bytes, size_t len, prepared *r) {
    build_entry *e = &b->entries[index];
    uint64_t offset = b->at;
    fx_vfs_status st = emit(b, r->stored ? r->stored : bytes, r->stored_len);
    free(r->stored);
    r->stored = NULL;
    if (st) return st;
    e->offset = offset, e->stored = r->stored_len, e->size = len, e->nonce = b->next_nonce++;
    e->chunks = r->chunks, e->count = (uint32_t)fx_vfs_pack_chunk_count(len), e->compression = r->compression, e->live = true;
    r->chunks = NULL;
    return FX_VFS_OK;
}

FX_VFS_API fx_vfs_status fx_vfs_builder_add(fx_vfs_builder *b, const uint8_t *path, size_t path_len, const uint8_t *bytes, size_t len,
                                            fx_vfs_how how) {
    if (!b || (!bytes && len)) return FX_VFS_INVALID_ARGUMENT;
    fx_vfs_status st = claim(b, path, path_len);
    if (st) return st;
    if (wants_deflate(len, how) && !b->deflate) b->deflate = malloc(sizeof *b->deflate);
    prepared r;
    prepare(b, &r, &b->entries[b->count - 1].name, b->next_nonce, bytes, len, how, b->deflate);
    if (!r.status) r.status = record(b, b->count - 1, bytes, len, &r);
    if (r.status) {
        free(r.chunks);
        unclaim(b);
    }
    return r.status;
}

/* Deflate's state, one per thread at work, taken and given back. */
typedef struct deflate_slot {
    atomic_flag busy;
    fx_deflate_state *state;
} deflate_slot;

typedef struct batch {
    const fx_vfs_builder *b;
    const fx_vfs_item *items;
    prepared *results;
    size_t first;
    deflate_slot *slots;
    size_t slot_count;
} batch;

static void prepare_range(void *context, size_t begin, size_t end) {
    batch *job = context;
    for (size_t i = begin; i < end; i++) {
        const fx_vfs_item *item = &job->items[i];
        deflate_slot *slot = NULL;
        if (wants_deflate(item->len, item->how)) {
            for (size_t s = 0; !slot; s = (s + 1) % job->slot_count)
                if (!atomic_flag_test_and_set_explicit(&job->slots[s].busy, memory_order_acquire)) slot = &job->slots[s];
            if (!slot->state) slot->state = malloc(sizeof *slot->state);
        }
        prepare(job->b, &job->results[i], &job->b->entries[job->first + i].name, job->b->next_nonce + i, item->bytes, item->len, item->how,
                slot ? slot->state : NULL);
        if (slot) atomic_flag_clear_explicit(&slot->busy, memory_order_release);
    }
}

#define BATCH_ITEMS 256
#define BATCH_BYTES ((size_t)64 << 20)

FX_VFS_API fx_vfs_status fx_vfs_builder_add_all(fx_vfs_builder *b, const fx_vfs_item *items, size_t count, struct fx_jobs_jobs *jobs) {
    if (!b || (!items && count)) return FX_VFS_INVALID_ARGUMENT;
    if (!count) return FX_VFS_OK;
    size_t slot_count = jobs ? fx_jobs_worker_count(jobs) + 1 : 1;
    prepared *results = calloc(BATCH_ITEMS, sizeof *results);
    deflate_slot *slots = calloc(slot_count, sizeof *slots);
    fx_vfs_status st = results && slots ? FX_VFS_OK : FX_VFS_OUT_OF_MEMORY;
    for (size_t done = 0; done < count && !st;) {
        size_t n = 0, bytes = 0;
        while (done + n < count && n < BATCH_ITEMS && (!n || bytes + items[done + n].len <= BATCH_BYTES)) bytes += items[done + n++].len;

        /* Names in order, so a duplicate is refused where a loop would. */
        size_t first = b->count, named = 0;
        fx_vfs_status refused = FX_VFS_OK;
        while (named < n && !(refused = claim(b, items[done + named].path, items[done + named].path_len))) named++;

        batch job = {b, items + done, results, first, slots, slot_count};
        if (jobs && named > 1) fx_jobs_for_each(jobs, named, 1, prepare_range, &job);
        else prepare_range(&job, 0, named);

        size_t recorded = 0;
        for (; recorded < named && !st; recorded++) {
            const fx_vfs_item *item = &items[done + recorded];
            st = results[recorded].status;
            if (!st) st = record(b, first + recorded, item->bytes, item->len, &results[recorded]);
        }
        if (st) recorded--;
        for (size_t i = recorded; i < named; i++) free(results[i].stored), free(results[i].chunks);
        while (b->count > first + recorded) unclaim(b);
        if (!st) st = refused;
        done += n;
    }
    for (size_t s = 0; slots && s < slot_count; s++) free(slots[s].state);
    free(slots);
    free(results);
    return st;
}

FX_VFS_API fx_vfs_status fx_vfs_builder_remove(fx_vfs_builder *b, const uint8_t *path, size_t path_len) {
    if (!b || b->finished) return FX_VFS_INVALID_ARGUMENT;
    uint8_t buf[FX_VFS_PATH_MAX];
    size_t n = 0, i;
    fx_vfs_status st = fx_vfs_path_normalize(buf, sizeof buf, path, path_len, FX_VFS_PORTABLE, &n);
    if (st) return st;
    if ((i = set_find(&b->seen, b->entries, sizeof *b->entries, buf, n)) != SIZE_MAX) {
        set_remove(&b->seen, buf, n, i);
        b->entries[i].live = false;
    } else if (b->from && fx_vfs_pack_find(b->from, buf, n, &i)) {
        b->dropped[i] = true;
    }
    return FX_VFS_OK;
}

/* The carried pack's entries, copied as stored: opened when it was sealed,
 * sealed again when this one is. */
static fx_vfs_status carry(fx_vfs_builder *b) {
    const fx_vfs_pack *from = b->from;
    uint8_t *scratch = malloc(PACK_MAX_STORED);
    if (!scratch) return FX_VFS_OUT_OF_MEMORY;
    fx_vfs_status st = FX_VFS_OK;
    for (size_t i = 0; i < from->count && !st; i++) {
        const pack_entry *e = &from->entries[i];
        if (b->dropped[i]) continue;
        pack_chunk *chunks = malloc((e->chunks ? e->chunks : 1) * sizeof *chunks);
        if (!chunks || !GROW(b->entries, b->capacity, b->count)) {
            free(chunks);
            st = FX_VFS_OUT_OF_MEMORY;
            break;
        }
        memcpy(chunks, from->chunks + e->first, e->chunks * sizeof *chunks);
        build_entry *to = &b->entries[b->count++];
        *to = (build_entry){e->name, b->at, e->stored, e->size, b->next_nonce++, chunks, e->chunks, e->compression, true};
        uint64_t at = e->offset;
        for (uint32_t c = 0; c < e->chunks && !st; c++) {
            pack_chunk *chunk = &chunks[c];
            uint8_t nonce[12];
            if ((st = pack_fetch(from, scratch, chunk->stored, at))) break;
            at += chunk->stored;
            if (from->chunk_key) {
                chunk_nonce(nonce, e->nonce, c);
                if (!fx_crypto_aes_gcm_open(from->chunk_key, scratch, chunk->check, scratch, chunk->stored, e->name.bytes, e->name.len, nonce)) {
                    st = FX_VFS_CORRUPT;
                    break;
                }
                if (!b->chunk_key) check_of(chunk->check, scratch, chunk->stored);
            }
            if (b->chunk_key) {
                chunk_nonce(nonce, to->nonce, c);
                fx_crypto_aes_gcm_seal(b->chunk_key, scratch, chunk->check, scratch, chunk->stored, e->name.bytes, e->name.len, nonce);
            }
            st = emit(b, scratch, chunk->stored);
        }
    }
    free(scratch);
    return st;
}

static void *data_realloc(void *context, void *ptr, size_t old_size, size_t new_size) {
    (void)context, (void)old_size;
    if (!new_size) {
        free(ptr);
        return NULL;
    }
    return realloc(ptr, new_size);
}

static int entry_order(const void *a, const void *b) {
    return name_order(&(*(build_entry *const *)a)->name, &(*(build_entry *const *)b)->name);
}

FX_VFS_API fx_vfs_status fx_vfs_builder_finish(fx_vfs_builder *b) {
    if (!b || b->finished) return FX_VFS_INVALID_ARGUMENT;
    b->finished = true;
    fx_vfs_status st = b->from ? carry(b) : FX_VFS_OK;
    if (st) return b->failed = st;

    size_t live = 0;
    build_entry **order = malloc((b->count ? b->count : 1) * sizeof *order);
    if (!order) return b->failed = FX_VFS_OUT_OF_MEMORY;
    for (size_t i = 0; i < b->count; i++)
        if (b->entries[i].live) order[live++] = &b->entries[i];
    qsort(order, live, sizeof *order, entry_order);

    fx_data_writer w;
    size_t start = 0;
    fx_data_writer_init_alloc(&w, data_realloc, NULL);
    fx_data_write_frame_begin(&w, &start);
    fx_data_write_length(&w, live);
    for (size_t i = 0; i < live; i++) {
        const build_entry *e = order[i];
        fx_data_write_bytes(&w, e->name.bytes, e->name.len);
        fx_data_write_uint(&w, e->offset, 64), fx_data_write_uint(&w, e->stored, 64);
        fx_data_write_uint(&w, e->size, 64), fx_data_write_uint(&w, e->nonce, 64);
        fx_data_write_uint(&w, e->compression, 8);
        fx_data_write_length(&w, e->count);
        for (uint32_t c = 0; c < e->count; c++) fx_data_write_uint(&w, e->chunks[c].stored, 32), fx_data_write_raw(&w, e->chunks[c].check, 16);
    }
    fx_data_write_frame_end(&w, start, index_fingerprint(), 1);
    free(order);
    if (w.status) {
        fx_data_writer_release(&w);
        return b->failed = FX_VFS_OUT_OF_MEMORY;
    }

    uint8_t foot[FX_VFS_PACK_FOOTER_SIZE] = {0};
    if (b->hidden) {
        static const uint8_t zero_nonce[12];
        fx_crypto_aes_gcm index_key;
        fx_crypto_aes_gcm_init(&index_key, b->index_key);
        fx_crypto_aes_gcm_seal(&index_key, w.bytes, foot, w.bytes, w.length, b->header, sizeof b->header, zero_nonce);
        fx_crypto_wipe(&index_key, sizeof index_key);
    }
    if (b->signs) {
        fx_crypto_part parts[3] = {{b->header, sizeof b->header}, {w.bytes, w.length}, {foot, 16}};
        fx_crypto_ed25519_sign(foot + 16, parts, 3, b->seed);
    }
    fx_crypto_store64_le(foot + 80, b->at);
    st = emit(b, w.bytes, w.length);
    if (!st) st = emit(b, foot, sizeof foot);
    fx_data_writer_release(&w);
    return st;
}

FX_VFS_API fx_vfs_status fx_vfs_builder_take(fx_vfs_builder *b, uint8_t **bytes, size_t *len) {
    if (!b || !b->finished || b->write || b->has_file || !bytes || !len) return FX_VFS_INVALID_ARGUMENT;
    if (b->failed) return b->failed;
    *bytes = b->memory, *len = b->memory_len;
    b->memory = NULL, b->memory_len = b->memory_capacity = 0;
    return FX_VFS_OK;
}

FX_VFS_API fx_vfs_status fx_vfs_build(const fx_vfs_item *items, size_t count, const fx_vfs_builder_options *options, uint8_t **bytes,
                                      size_t *len) {
    fx_vfs_builder_options o = options ? *options : (fx_vfs_builder_options){0};
    o.write = NULL, o.context = NULL;
    fx_vfs_builder *b;
    fx_vfs_status st = fx_vfs_builder_create(&o, &b);
    if (st) return st;
    if (!(st = fx_vfs_builder_add_all(b, items, count, NULL)) && !(st = fx_vfs_builder_finish(b))) st = fx_vfs_builder_take(b, bytes, len);
    fx_vfs_builder_destroy(b);
    return st;
}
