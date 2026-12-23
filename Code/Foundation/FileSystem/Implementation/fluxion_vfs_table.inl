/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* Directories as sources, and the mount table over every source. */

/* The longest base a directory may have, with room for a virtual path after. */
#define DIR_BASE_MAX (OS_PATH_MAX - FX_VFS_PATH_MAX - 2)

struct fx_vfs_dir {
    fx_vfs_dir_options options;
    os_dir handle;
    size_t base_len;
    /* Absolute, ready for the system, ending in a separator. */
    char base[];
};

FX_VFS_API fx_vfs_status fx_vfs_dir_open(const uint8_t *path, size_t len, const fx_vfs_dir_options *options, fx_vfs_dir **out) {
    char name[OS_PATH_MAX], base[OS_PATH_MAX];
    if (!out || !c_path(name, path, len)) return FX_VFS_INVALID_ARGUMENT;
    fx_vfs_status st = os_base(name, base, sizeof base);
    if (st) return st;
    int kind = 0;
    if ((st = os_stat(base, NULL, &kind))) return st;
    if (kind != 2) return FX_VFS_NOT_FOUND;
    size_t n = strlen(base);
    if (n > DIR_BASE_MAX) return FX_VFS_PATH_TOO_LONG;
    fx_vfs_dir *d = malloc(sizeof *d + n + 1);
    if (!d) return FX_VFS_OUT_OF_MEMORY;
    if ((st = os_dir_open(base, &d->handle))) {
        free(d);
        return st;
    }
    d->options = options ? *options : (fx_vfs_dir_options){0};
    d->base_len = n;
    memcpy(d->base, base, n + 1);
    *out = d;
    return FX_VFS_OK;
}

FX_VFS_API void fx_vfs_dir_close(fx_vfs_dir *dir) {
    if (dir) os_dir_close(dir->handle);
    free(dir);
}

/* The file at the virtual path, for the system: base, then the path. */
static char *dir_full(const fx_vfs_dir *d, char *full, const uint8_t *path, size_t len) {
    memcpy(full, d->base, d->base_len);
    memcpy(full + d->base_len, path, len);
    full[d->base_len + len] = 0;
    return full;
}

/* Spelled on disk as asked, when that is to be insisted on. */
static bool dir_case(const fx_vfs_dir *d, const uint8_t *path, size_t len) {
    return !d->options.verify_case || os_case_matches(d->base, d->base_len, (const char *)path, len);
}

static fx_vfs_status dir_stat(void *self, const uint8_t *path, size_t len, fx_vfs_stat *stat, bool *found) {
    const fx_vfs_dir *d = self;
    int kind = 0;
    fx_vfs_status st = os_stat_at(d->handle, path, len, stat, &kind);
    *found = !st && kind == 1 && dir_case(self, path, len);
    return st;
}

static fx_vfs_status dir_open_file(const fx_vfs_dir *d, const uint8_t *path, size_t len, os_file *f, uint64_t *size) {
    if (!dir_case(d, path, len)) return FX_VFS_NOT_FOUND;
    fx_vfs_status st = os_open_at(d->handle, path, len, f);
    if (st) return st;
    if ((st = os_size(*f, size))) os_close(*f);
    return st;
}

static fx_vfs_status dir_read(void *self, const uint8_t *path, size_t len, uint64_t limit, uint8_t **bytes, size_t *size) {
    os_file f;
    uint64_t n;
    fx_vfs_status st = dir_open_file(self, path, len, &f, &n);
    if (st) return st;
    uint8_t *out = NULL;
    size_t got = 0;
    if (n > limit) st = FX_VFS_TOO_LARGE;
    else if (n > SIZE_MAX || !(out = fx_vfs_alloc((size_t)n))) st = FX_VFS_OUT_OF_MEMORY;
    else st = os_read(f, out, (size_t)n, &got);
    os_close(f);
    if (st) {
        fx_vfs_free(out);
        return st;
    }
    *bytes = out, *size = got;
    return FX_VFS_OK;
}

static fx_vfs_status dir_open(void *self, const uint8_t *path, size_t len, fx_vfs_stream **stream) {
    os_file f;
    uint64_t n;
    fx_vfs_status st = dir_open_file(self, path, len, &f, &n);
    if (st) return st;
    if ((st = file_stream_new(f, true, 0, n, stream))) os_close(f);
    return st;
}

/* What a file is called while it is being written. */
#define DIR_PART_SUFFIX ".part"

static fx_vfs_status dir_write(void *self, const uint8_t *path, size_t len, const uint8_t *bytes, size_t size) {
    const fx_vfs_dir *d = self;
    char full[OS_PATH_MAX];
    if (!d->options.writable) return FX_VFS_READ_ONLY;
    dir_full(d, full, path, len);
    /* The directories on the way, each made if it is not there. */
    for (size_t i = 0; i < len; i++) {
        if (path[i] != '/') continue;
        full[d->base_len + i] = 0;
        fx_vfs_status st = os_make_dir(full);
        full[d->base_len + i] = OS_SEPARATOR;
        if (st) return st;
    }
    /* Beside the file and then in its place, so that a crash, a full disc or a power cut leaves the older file whole. */
    char part[OS_PATH_MAX + sizeof DIR_PART_SUFFIX];
    size_t full_len = strlen(full);
    memcpy(part, full, full_len);
    memcpy(part + full_len, DIR_PART_SUFFIX, sizeof DIR_PART_SUFFIX);
    os_file f;
    fx_vfs_status st = os_create(part, &f);
    if (st) return st;
    st = os_write(f, bytes, size);
    if (!st) st = os_flush(f);
    os_close(f);
    if (!st) st = os_replace(part, full);
    if (st) os_delete(part);
    return st;
}

static fx_vfs_status dir_remove(void *self, const uint8_t *path, size_t len) {
    const fx_vfs_dir *d = self;
    char full[OS_PATH_MAX];
    if (!d->options.writable) return FX_VFS_READ_ONLY;
    return os_delete(dir_full(d, full, path, len));
}

/* A walk with no recursion: the directories still to look in wait in a
 * list, as paths relative to the base. */
typedef struct dir_walk {
    const uint8_t *glob;
    size_t glob_len, depth, max_depth;
    fx_vfs_listing *into;
    uint8_t rel[FX_VFS_PATH_MAX + 1];
    size_t rel_len;
    fx_vfs_name *pending;
    size_t pending_count, pending_capacity;
    arena names;
} dir_walk;

static fx_vfs_status dir_entry(void *context, const char *name, size_t len, bool directory) {
    dir_walk *w = context;
    uint8_t child[FX_VFS_PATH_MAX + 1];
    size_t n = w->rel_len + (w->rel_len != 0) + len;
    if (n > FX_VFS_PATH_MAX) return FX_VFS_OK;
    memcpy(child, w->rel, w->rel_len);
    if (w->rel_len) child[w->rel_len] = '/';
    memcpy(child + n - len, name, len);
    if (!directory) return fx_vfs_glob_match(w->glob, w->glob_len, child, n) ? fx_vfs_listing_add(w->into, child, n) : FX_VFS_OK;
    if (w->depth + 1 >= w->max_depth) return FX_VFS_OK;
    const uint8_t *kept = arena_copy(&w->names, child, n);
    if (!kept || !GROW(w->pending, w->pending_capacity, w->pending_count)) return FX_VFS_OUT_OF_MEMORY;
    w->pending[w->pending_count++] = (fx_vfs_name){kept, n};
    return FX_VFS_OK;
}

static size_t components(const uint8_t *p, size_t len) {
    size_t n = len != 0;
    for (size_t i = 0; i < len; i++) n += p[i] == '/';
    return n;
}

static fx_vfs_status dir_list(void *self, const uint8_t *glob, size_t len, fx_vfs_listing *into) {
    const fx_vfs_dir *d = self;
    dir_walk w = {.glob = glob, .glob_len = len, .max_depth = len ? glob_depth(glob, len) : SIZE_MAX, .into = into};
    size_t fixed = glob_literal(glob, len);
    fx_vfs_status st = FX_VFS_OK;
    if (GROW(w.pending, w.pending_capacity, 0)) w.pending[w.pending_count++] = (fx_vfs_name){glob, fixed};
    else st = FX_VFS_OUT_OF_MEMORY;
    while (!st && w.pending_count) {
        fx_vfs_name at = w.pending[--w.pending_count];
        memcpy(w.rel, at.bytes, at.len);
        w.rel_len = at.len, w.depth = components(at.bytes, at.len);
        /* A directory that is not there, or went away mid-walk, lists as
         * empty: a listing is of what is there now. */
        st = os_list_at(d->handle, at.bytes, at.len, dir_entry, &w);
        if (st == FX_VFS_NOT_FOUND || st == FX_VFS_ACCESS_DENIED) st = FX_VFS_OK;
    }
    free(w.pending);
    arena_free(&w.names);
    return st;
}

static const fx_vfs_source_vtable dir_vtable = {dir_stat, dir_read, dir_list, dir_open, dir_write, dir_remove, NULL};
static void dir_destroy(void *self) { fx_vfs_dir_close(self); }
static const fx_vfs_source_vtable dir_owned_vtable = {dir_stat, dir_read, dir_list, dir_open, dir_write, dir_remove, dir_destroy};

FX_VFS_API void fx_vfs_dir_source(fx_vfs_dir *dir, fx_vfs_source *source) { *source = (fx_vfs_source){dir, &dir_vtable, dir->options.writable}; }

/* ------------------------------------------------------------------ the table */

typedef struct mount {
    fx_vfs_mount_id id;
    uint8_t *prefix;
    size_t prefix_len;
    fx_vfs_source source;
} mount;

struct fx_vfs {
    mount *mounts;
    size_t count, capacity;
    fx_vfs_rules rules;
    uint64_t generation;
    fx_vfs_mount_id next_id;
};

FX_VFS_API fx_vfs_status fx_vfs_create(fx_vfs **out) {
    if (!out) return FX_VFS_INVALID_ARGUMENT;
    fx_vfs *v = calloc(1, sizeof *v);
    if (!v) return FX_VFS_OUT_OF_MEMORY;
    v->next_id = 1;
    *out = v;
    return FX_VFS_OK;
}

static void mount_release(mount *m) {
    if (m->source.vtable->destroy) m->source.vtable->destroy(m->source.self);
    free(m->prefix);
}

FX_VFS_API void fx_vfs_destroy(fx_vfs *v) {
    if (!v) return;
    while (v->count) mount_release(&v->mounts[--v->count]);
    free(v->mounts);
    free(v);
}

FX_VFS_API void fx_vfs_set_rules(fx_vfs *v, fx_vfs_rules rules) { v->rules = rules; }
FX_VFS_API uint64_t fx_vfs_generation(const fx_vfs *v) { return v->generation; }

FX_VFS_API fx_vfs_status fx_vfs_mount(fx_vfs *v, const uint8_t *prefix, size_t prefix_len, const fx_vfs_source *source, fx_vfs_mount_id *id) {
    if (!v || !source || !source->vtable || (!prefix && prefix_len)) return FX_VFS_INVALID_ARGUMENT;
    uint8_t buf[FX_VFS_PATH_MAX];
    size_t n = 0;
    fx_vfs_status st = prefix_len ? fx_vfs_path_normalize(buf, sizeof buf, prefix, prefix_len, v->rules, &n) : FX_VFS_OK;
    /* An empty prefix is the root, however it was spelled. */
    if (st == FX_VFS_EMPTY_PATH) st = FX_VFS_OK, n = 0;
    if (st) return st;
    uint8_t *owned = NULL;
    if (n && !(owned = malloc(n))) return FX_VFS_OUT_OF_MEMORY;
    if (n) memcpy(owned, buf, n);
    if (!GROW(v->mounts, v->capacity, v->count)) {
        free(owned);
        return FX_VFS_OUT_OF_MEMORY;
    }
    v->mounts[v->count++] = (mount){v->next_id, owned, n, *source};
    if (id) *id = v->next_id;
    v->next_id++, v->generation++;
    return FX_VFS_OK;
}

/* Mount a source the table made, closing it if the mount fails. */
static fx_vfs_status mount_owned(fx_vfs *v, const uint8_t *prefix, size_t prefix_len, fx_vfs_source source, fx_vfs_status opened,
                                 fx_vfs_mount_id *id) {
    if (opened) return opened;
    fx_vfs_status st = fx_vfs_mount(v, prefix, prefix_len, &source, id);
    if (st) source.vtable->destroy(source.self);
    return st;
}

FX_VFS_API fx_vfs_status fx_vfs_mount_dir(fx_vfs *v, const uint8_t *prefix, size_t prefix_len, const uint8_t *path, size_t path_len,
                                          const fx_vfs_dir_options *options, fx_vfs_mount_id *id) {
    fx_vfs_dir *d = NULL;
    fx_vfs_status st = fx_vfs_dir_open(path, path_len, options, &d);
    return mount_owned(v, prefix, prefix_len, (fx_vfs_source){d, &dir_owned_vtable, d && d->options.writable}, st, id);
}

static fx_vfs_status mount_pack(fx_vfs *v, const uint8_t *prefix, size_t prefix_len, fx_vfs_pack *p, fx_vfs_status st, fx_vfs_mount_id *id) {
    return mount_owned(v, prefix, prefix_len, (fx_vfs_source){p, &pack_owned_vtable, false}, st, id);
}

FX_VFS_API fx_vfs_status fx_vfs_mount_pack(fx_vfs *v, const uint8_t *prefix, size_t prefix_len, const uint8_t *path, size_t path_len,
                                           const fx_vfs_pack_options *options, fx_vfs_mount_id *id) {
    fx_vfs_pack *p = NULL;
    fx_vfs_status st = fx_vfs_pack_open(path, path_len, options, &p);
    return mount_pack(v, prefix, prefix_len, p, st, id);
}

FX_VFS_API fx_vfs_status fx_vfs_mount_mapped_pack(fx_vfs *v, const uint8_t *prefix, size_t prefix_len, const uint8_t *path,
                                                  size_t path_len, const fx_vfs_pack_options *options, fx_vfs_mount_id *id) {
    fx_vfs_pack *p = NULL;
    fx_vfs_status st = fx_vfs_pack_map(path, path_len, options, &p);
    return mount_pack(v, prefix, prefix_len, p, st, id);
}

FX_VFS_API fx_vfs_status fx_vfs_mount_pack_bytes(fx_vfs *v, const uint8_t *prefix, size_t prefix_len, const uint8_t *bytes, size_t len,
                                                 const fx_vfs_pack_options *options, fx_vfs_mount_id *id) {
    fx_vfs_pack *p = NULL;
    fx_vfs_status st = fx_vfs_pack_from_bytes(bytes, len, options, &p);
    return mount_pack(v, prefix, prefix_len, p, st, id);
}

FX_VFS_API fx_vfs_status fx_vfs_mount_pack_region(fx_vfs *v, const uint8_t *prefix, size_t prefix_len, const uint8_t *path,
                                                  size_t path_len, uint64_t start, uint64_t length, const fx_vfs_pack_options *options,
                                                  fx_vfs_mount_id *id) {
    fx_vfs_pack *p = NULL;
    fx_vfs_status st = fx_vfs_pack_open_region(path, path_len, start, length, options, &p);
    return mount_pack(v, prefix, prefix_len, p, st, id);
}

FX_VFS_API void fx_vfs_unmount(fx_vfs *v, fx_vfs_mount_id id) {
    for (size_t i = 0; v && i < v->count; i++) {
        if (v->mounts[i].id != id) continue;
        mount_release(&v->mounts[i]);
        memmove(v->mounts + i, v->mounts + i + 1, (v->count - i - 1) * sizeof *v->mounts);
        v->count--, v->generation++;
        return;
    }
}

/* path under the mount, or null: on a component boundary, and never the
 * mount point itself. */
static const uint8_t *beneath(const mount *m, const uint8_t *path, size_t len, size_t *rest) {
    if (!m->prefix_len) {
        *rest = len;
        return path;
    }
    if (len <= m->prefix_len || path[m->prefix_len] != '/' || memcmp(path, m->prefix, m->prefix_len) != 0) return NULL;
    *rest = len - m->prefix_len - 1;
    return path + m->prefix_len + 1;
}

/* Each mount from the top down that path falls under: i counts down. */
#define EACH_MOUNT(v, name, len, under, n)                                                                                                    \
    for (size_t i_ = (v)->count; i_-- > 0;)                                                                                                    \
        if (((under) = beneath(&(v)->mounts[i_], (name), (len), &(n))) != NULL)

#define NORMALIZE(v, path, len, name, n)                                                                                                       \
    uint8_t name[FX_VFS_PATH_MAX];                                                                                                             \
    size_t n = 0;                                                                                                                              \
    do {                                                                                                                                       \
        if (!(v) || (!(path) && (len))) return FX_VFS_INVALID_ARGUMENT;                                                                       \
        fx_vfs_status normal_ = fx_vfs_path_normalize(name, sizeof name, (path), (len), (v)->rules, &n);                                      \
        if (normal_) return normal_;                                                                                                           \
    } while (0)

FX_VFS_API fx_vfs_status fx_vfs_locate(fx_vfs *v, const uint8_t *path, size_t len, fx_vfs_mount_id *id, fx_vfs_stat *stat, bool *found) {
    *found = false;
    NORMALIZE(v, path, len, name, n);
    const uint8_t *under;
    size_t rest;
    fx_vfs_stat seen = {0};
    EACH_MOUNT(v, name, n, under, rest) {
        const mount *m = &v->mounts[i_];
        fx_vfs_status st = m->source.vtable->stat(m->source.self, under, rest, &seen, found);
        if (st) return st;
        if (*found) {
            if (id) *id = m->id;
            if (stat) *stat = seen;
            return FX_VFS_OK;
        }
    }
    return FX_VFS_OK;
}

FX_VFS_API bool fx_vfs_exists(fx_vfs *v, const uint8_t *path, size_t len) {
    bool found = false;
    return fx_vfs_locate(v, path, len, NULL, NULL, &found) == FX_VFS_OK && found;
}

FX_VFS_API fx_vfs_status fx_vfs_read(fx_vfs *v, const uint8_t *path, size_t len, uint64_t limit, uint8_t **bytes, size_t *size) {
    NORMALIZE(v, path, len, name, n);
    const uint8_t *under;
    size_t rest;
    EACH_MOUNT(v, name, n, under, rest) {
        const mount *m = &v->mounts[i_];
        fx_vfs_status st = m->source.vtable->read(m->source.self, under, rest, limit, bytes, size);
        if (st != FX_VFS_NOT_FOUND) return st;
    }
    return FX_VFS_NOT_FOUND;
}

FX_VFS_API fx_vfs_status fx_vfs_open(fx_vfs *v, const uint8_t *path, size_t len, fx_vfs_stream **stream) {
    NORMALIZE(v, path, len, name, n);
    const uint8_t *under;
    size_t rest;
    EACH_MOUNT(v, name, n, under, rest) {
        const mount *m = &v->mounts[i_];
        fx_vfs_status st = m->source.vtable->open(m->source.self, under, rest, stream);
        if (st != FX_VFS_NOT_FOUND) return st;
    }
    return FX_VFS_NOT_FOUND;
}

FX_VFS_API fx_vfs_status fx_vfs_read_into(fx_vfs *v, const uint8_t *path, size_t len, uint8_t *buffer, size_t capacity, size_t *size) {
    fx_vfs_stream *s;
    fx_vfs_status st = fx_vfs_open(v, path, len, &s);
    if (st) return st;
    *size = s->size > SIZE_MAX ? SIZE_MAX : (size_t)s->size;
    size_t at = 0, got = 0;
    if (s->size > capacity) st = FX_VFS_TOO_LARGE;
    while (!st && at < *size && !(st = fx_vfs_stream_read(s, buffer + at, *size - at, &got)) && got) at += got;
    if (!st) *size = at;
    fx_vfs_stream_close(s);
    return st;
}

FX_VFS_API fx_vfs_status fx_vfs_list(fx_vfs *v, const uint8_t *glob, size_t len, fx_vfs_names **names) {
    if (!v || !names || (!glob && len)) return FX_VFS_INVALID_ARGUMENT;
    fx_vfs_listing found = {0};
    fx_vfs_status st = FX_VFS_OK;
    size_t fixed = glob_literal(glob, len);
    for (size_t i = 0; i < v->count && !st; i++) {
        const mount *m = &v->mounts[i];
        found.prefix = m->prefix, found.prefix_len = m->prefix_len, found.filter = NULL, found.filter_len = 0;
        size_t rest = len;
        const uint8_t *under = len ? beneath(m, glob, len, &rest) : glob;
        if (!under) {
            /* A glob that does not reach into the mount still covers it when
             * its fixed start leads to the prefix: all of the mount, then,
             * matched on the whole name. */
            if (fixed > m->prefix_len || memcmp(glob, m->prefix, fixed) != 0 || (fixed && fixed < m->prefix_len && m->prefix[fixed] != '/'))
                continue;
            under = glob, rest = 0, found.filter = glob, found.filter_len = len;
        }
        st = m->source.vtable->list(m->source.self, under, rest, &found);
    }
    if (!st) st = listing_take(&found, names);
    listing_free(&found);
    return st;
}

FX_VFS_API fx_vfs_status fx_vfs_write(fx_vfs *v, const uint8_t *path, size_t len, const uint8_t *bytes, size_t size) {
    NORMALIZE(v, path, len, name, n);
    const uint8_t *under;
    size_t rest;
    EACH_MOUNT(v, name, n, under, rest) {
        const mount *m = &v->mounts[i_];
        if (!m->source.writable) continue;
        return m->source.vtable->write ? m->source.vtable->write(m->source.self, under, rest, bytes, size) : FX_VFS_READ_ONLY;
    }
    return FX_VFS_READ_ONLY;
}

FX_VFS_API fx_vfs_status fx_vfs_remove(fx_vfs *v, const uint8_t *path, size_t len) {
    NORMALIZE(v, path, len, name, n);
    const uint8_t *under;
    size_t rest;
    EACH_MOUNT(v, name, n, under, rest) {
        const mount *m = &v->mounts[i_];
        if (!m->source.writable) continue;
        fx_vfs_status st = m->source.vtable->remove ? m->source.vtable->remove(m->source.self, under, rest) : FX_VFS_READ_ONLY;
        if (st != FX_VFS_NOT_FOUND) return st;
    }
    return FX_VFS_NOT_FOUND;
}
