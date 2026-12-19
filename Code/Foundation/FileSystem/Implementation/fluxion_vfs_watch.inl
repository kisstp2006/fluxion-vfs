/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* Mapping a file, the system's change notification, and the watch. */

struct fx_vfs_map {
    const uint8_t *bytes;
    size_t len;
    os_mapping mapping;
};

FX_VFS_API fx_vfs_status fx_vfs_map_open(const uint8_t *path, size_t len, fx_vfs_map **out) {
    char name[OS_PATH_MAX];
    if (!out || !c_path(name, path, len)) return FX_VFS_INVALID_ARGUMENT;
    fx_vfs_map *m = calloc(1, sizeof *m);
    if (!m) return FX_VFS_OUT_OF_MEMORY;
    fx_vfs_status st = os_map(name, &m->bytes, &m->len, &m->mapping);
    if (st) free(m);
    else *out = m;
    return st;
}

FX_VFS_API const uint8_t *fx_vfs_map_bytes(const fx_vfs_map *m, size_t *len) {
    *len = m ? m->len : 0;
    return m ? m->bytes : NULL;
}

FX_VFS_API void fx_vfs_map_close(fx_vfs_map *m) {
    if (!m) return;
    os_unmap(m->bytes, m->len, &m->mapping);
    free(m);
}

/* ------------------------------------------------------------------ notify */

struct fx_vfs_notify {
    os_notify os;
    /* Each tree as a directory mounted from it has its base, to tell which
     * mounts a change under it is in. */
    char **bases;
    size_t count, capacity;
};

FX_VFS_API bool fx_vfs_notify_supported(void) { return OS_NOTIFY_SUPPORTED; }

FX_VFS_API fx_vfs_status fx_vfs_notify_create(fx_vfs_notify **out) {
    if (!out) return FX_VFS_INVALID_ARGUMENT;
    if (!OS_NOTIFY_SUPPORTED) return FX_VFS_UNSUPPORTED;
    return (*out = calloc(1, sizeof **out)) ? FX_VFS_OK : FX_VFS_OUT_OF_MEMORY;
}

FX_VFS_API void fx_vfs_notify_destroy(fx_vfs_notify *n) {
    if (!n) return;
    os_notify_close(&n->os);
    while (n->count) free(n->bases[--n->count]);
    free(n->bases);
    free(n);
}

FX_VFS_API fx_vfs_status fx_vfs_notify_add(fx_vfs_notify *n, const uint8_t *path, size_t len) {
    char name[OS_PATH_MAX], base[OS_PATH_MAX];
    if (!n || !c_path(name, path, len)) return FX_VFS_INVALID_ARGUMENT;
    fx_vfs_status st = os_base(name, base, sizeof base);
    char *kept = st ? NULL : malloc(strlen(base) + 1);
    if (st || !kept || !GROW(n->bases, n->capacity, n->count)) {
        free(kept);
        return st ? st : FX_VFS_OUT_OF_MEMORY;
    }
    if ((st = os_notify_add(&n->os, name))) {
        free(kept);
        return st;
    }
    n->bases[n->count++] = strcpy(kept, base);
    return FX_VFS_OK;
}

FX_VFS_API bool fx_vfs_notify_drain(fx_vfs_notify *n) { return n && os_notify_drain(&n->os, NULL, NULL) != OS_QUIET; }

/* ------------------------------------------------------------------ watch */

/* What a path resolved to: which mount, how big, when. */
typedef struct watch_state {
    fx_vfs_mount_id mount;
    uint64_t size;
    int64_t mtime;
} watch_state;

static bool same_state(watch_state a, watch_state b) { return a.mount == b.mount && a.size == b.size && a.mtime == b.mtime; }

typedef struct tracked {
    fx_vfs_name name; /* first: the name set reads it; owned */
    watch_state at, pending;
    int64_t since;
    /* Added by hand, kept when it goes; found by a glob, forgotten. */
    bool sticky, present, waiting;
    /* Named by the system's notification since the last poll. */
    bool touched;
} tracked;

struct fx_vfs_watch {
    tracked *items;
    size_t count, capacity;
    name_set names;
    fx_vfs_name *globs;
    size_t glob_count, glob_capacity;
    fx_vfs_change *changes;
    size_t change_count, change_capacity;
    /* Paths that went with the last poll's changes, freed at the next. */
    uint8_t **retired;
    size_t retired_count, retired_capacity;
    fx_vfs_notify *notify;
    uint64_t generation;
    int64_t settle;
    size_t waiting;
    bool dirty;
};

FX_VFS_API fx_vfs_status fx_vfs_watch_create(fx_vfs_watch **out) {
    if (!out) return FX_VFS_INVALID_ARGUMENT;
    fx_vfs_watch *w = calloc(1, sizeof *w);
    if (!w) return FX_VFS_OUT_OF_MEMORY;
    w->generation = UINT64_MAX, w->settle = 100000000, w->dirty = true;
    *out = w;
    return FX_VFS_OK;
}

static void watch_free_retired(fx_vfs_watch *w) {
    while (w->retired_count) free(w->retired[--w->retired_count]);
}

FX_VFS_API void fx_vfs_watch_destroy(fx_vfs_watch *w) {
    if (!w) return;
    for (size_t i = 0; i < w->count; i++) free((void *)w->items[i].name.bytes);
    for (size_t i = 0; i < w->glob_count; i++) free((void *)w->globs[i].bytes);
    watch_free_retired(w);
    free(w->items), free(w->globs), free(w->changes), free(w->retired);
    set_free(&w->names);
    free(w);
}

static fx_vfs_status track(fx_vfs_watch *w, const uint8_t *name, size_t len, bool sticky) {
    size_t i = set_find(&w->names, w->items, sizeof *w->items, name, len);
    if (i != SIZE_MAX) {
        w->items[i].sticky |= sticky;
        return FX_VFS_OK;
    }
    uint8_t *owned = malloc(len ? len : 1);
    if (!owned || !GROW(w->items, w->capacity, w->count) || !set_put(&w->names, name, len, w->count)) {
        free(owned);
        return FX_VFS_OUT_OF_MEMORY;
    }
    memcpy(owned, name, len);
    w->items[w->count++] = (tracked){.name = {owned, len}, .sticky = sticky};
    return FX_VFS_OK;
}

/* Take item i out, the last moving into its place; its path is handed back. */
static uint8_t *untrack(fx_vfs_watch *w, size_t i) {
    tracked *t = &w->items[i];
    uint8_t *path = (uint8_t *)t->name.bytes;
    set_remove(&w->names, t->name.bytes, t->name.len, i);
    w->waiting -= t->waiting;
    size_t last = --w->count;
    if (i != last) {
        set_remove(&w->names, w->items[last].name.bytes, w->items[last].name.len, last);
        w->items[i] = w->items[last];
        set_put(&w->names, w->items[i].name.bytes, w->items[i].name.len, i); /* a slot just freed: cannot fail */
    }
    return path;
}

FX_VFS_API fx_vfs_status fx_vfs_watch_add(fx_vfs_watch *w, const uint8_t *path, size_t len) {
    uint8_t name[FX_VFS_PATH_MAX];
    size_t n = 0;
    fx_vfs_status st = w ? fx_vfs_path_normalize(name, sizeof name, path, len, FX_VFS_PORTABLE, &n) : FX_VFS_INVALID_ARGUMENT;
    if (st || (st = track(w, name, n, true))) return st;
    w->dirty = true;
    return FX_VFS_OK;
}

FX_VFS_API fx_vfs_status fx_vfs_watch_add_glob(fx_vfs_watch *w, const uint8_t *glob, size_t len) {
    if (!w || (!glob && len)) return FX_VFS_INVALID_ARGUMENT;
    for (size_t i = 0; i < w->glob_count; i++)
        if (w->globs[i].len == len && memcmp(w->globs[i].bytes, glob, len) == 0) return FX_VFS_OK;
    uint8_t *owned = malloc(len ? len : 1);
    if (!owned || !GROW(w->globs, w->glob_capacity, w->glob_count)) {
        free(owned);
        return FX_VFS_OUT_OF_MEMORY;
    }
    if (len) memcpy(owned, glob, len);
    w->globs[w->glob_count++] = (fx_vfs_name){owned, len};
    w->dirty = true;
    return FX_VFS_OK;
}

FX_VFS_API void fx_vfs_watch_forget(fx_vfs_watch *w, const uint8_t *path, size_t len) {
    uint8_t name[FX_VFS_PATH_MAX];
    size_t n = 0, i;
    if (!w || fx_vfs_path_normalize(name, sizeof name, path, len, FX_VFS_PORTABLE, &n)) return;
    if ((i = set_find(&w->names, w->items, sizeof *w->items, name, n)) != SIZE_MAX) free(untrack(w, i));
}

FX_VFS_API void fx_vfs_watch_set_settle(fx_vfs_watch *w, int64_t nanoseconds) { w->settle = nanoseconds; }

FX_VFS_API void fx_vfs_watch_use_notify(fx_vfs_watch *w, fx_vfs_notify *notify) {
    w->notify = notify;
    w->dirty = true;
}

FX_VFS_API size_t fx_vfs_watch_count(const fx_vfs_watch *w) { return w ? w->count : 0; }

static fx_vfs_status changed(fx_vfs_watch *w, const tracked *t, fx_vfs_change_kind kind) {
    if (!GROW(w->changes, w->change_capacity, w->change_count)) return FX_VFS_OUT_OF_MEMORY;
    w->changes[w->change_count++] = (fx_vfs_change){t->name.bytes, t->name.len, kind};
    return FX_VFS_OK;
}

static void set_waiting(fx_vfs_watch *w, tracked *t, bool waiting) {
    w->waiting += (size_t)waiting - (size_t)t->waiting;
    t->waiting = waiting;
}

/* Look at item i again; *gone when it is to be dropped. */
static fx_vfs_status watch_check(fx_vfs_watch *w, fx_vfs *files, tracked *t, int64_t now, bool *gone) {
    fx_vfs_mount_id mount = 0;
    fx_vfs_stat stat;
    bool found = false;
    *gone = false;
    fx_vfs_status st = fx_vfs_locate(files, t->name.bytes, t->name.len, &mount, &stat, &found);
    /* A path the table's rules refuse is simply never there. */
    if (st && st <= FX_VFS_NOT_PORTABLE) st = FX_VFS_OK, found = false;
    if (st) return st;
    if (!found) {
        if (!t->present) return FX_VFS_OK;
        t->present = false;
        set_waiting(w, t, false);
        *gone = !t->sticky;
        return changed(w, t, FX_VFS_REMOVED);
    }
    watch_state seen = {mount, stat.size, stat.has_mtime ? stat.mtime_ns : 0};
    if (!t->present) {
        t->present = true, t->at = seen;
        set_waiting(w, t, false);
        return changed(w, t, FX_VFS_ADDED);
    }
    if (same_state(seen, t->at)) {
        set_waiting(w, t, false);
        return FX_VFS_OK;
    }
    /* Changed: reported once it has held still for the settle time. */
    if (!t->waiting || !same_state(seen, t->pending)) {
        t->pending = seen, t->since = now;
        set_waiting(w, t, true);
        return FX_VFS_OK;
    }
    if (now - t->since < w->settle) return FX_VFS_OK;
    t->at = seen;
    set_waiting(w, t, false);
    return changed(w, t, FX_VFS_CHANGED);
}

/* A file the system named, under the tree it was added as: each directory
 * mount from that tree has it at its prefix. A tree no mount is from leaves
 * only a full look. */
typedef struct touching {
    fx_vfs_watch *w;
    const fx_vfs *files;
    bool unmapped;
    size_t count;
} touching;

static void touch(void *context, size_t tree, const char *rel, size_t len) {
    touching *t = context;
    const char *base = t->w->notify->bases[tree];
    bool mapped = false;
    for (size_t m = 0; m < t->files->count; m++) {
        const mount *at = &t->files->mounts[m];
        if (at->source.vtable != &dir_vtable && at->source.vtable != &dir_owned_vtable) continue;
        if (strcmp(((const fx_vfs_dir *)at->source.self)->base, base) != 0) continue;
        mapped = true;
        uint8_t name[2 * FX_VFS_PATH_MAX + 1];
        size_t n = 0;
        if (at->prefix_len + 1 + len > sizeof name) continue;
        if (at->prefix_len) memcpy(name, at->prefix, at->prefix_len), name[at->prefix_len] = '/', n = at->prefix_len + 1;
        memcpy(name + n, rel, len), n += len;
        size_t i = set_find(&t->w->names, t->w->items, sizeof *t->w->items, name, n);
#if defined(_WIN32)
        /* The system spells a name as it is on disk; the watch, as it was
         * asked for, which on Windows may differ in case. */
        for (size_t k = 0; i == SIZE_MAX && k < t->w->count; k++) {
            const fx_vfs_name *have = &t->w->items[k].name;
            size_t c = 0;
            while (have->len == n && c < n && fx_text_to_lower(have->bytes[c]) == fx_text_to_lower(name[c])) c++;
            if (have->len == n && c == n) i = k;
        }
#endif
        if (i != SIZE_MAX && !t->w->items[i].touched) t->w->items[i].touched = true, t->count++;
    }
    if (!mapped) t->unmapped = true;
}

FX_VFS_API fx_vfs_status fx_vfs_watch_poll(fx_vfs_watch *w, fx_vfs *files, const fx_vfs_change **changes, size_t *count) {
    if (!w || !files || !changes || !count) return FX_VFS_INVALID_ARGUMENT;
    watch_free_retired(w);
    w->change_count = 0;
    *changes = NULL, *count = 0;

    bool everything = w->dirty || fx_vfs_generation(files) != w->generation || !w->notify;
    size_t touched = 0;
    if (!everything) {
        /* The system says which files changed in place: only they are
         * looked at, unless something came or went. */
        touching t = {w, files, false, 0};
        os_moved moved = os_notify_drain(&w->notify->os, touch, &t);
        everything = moved == OS_EVERYTHING || t.unmapped;
        touched = t.count;
    } else if (w->notify) {
        os_notify_drain(&w->notify->os, NULL, NULL);
    }
    w->dirty = false;
    w->generation = fx_vfs_generation(files);
    /* Nothing moved, and nothing is waiting to settle: nothing to look at. */
    if (!everything && !w->waiting && !touched) return FX_VFS_OK;

    fx_vfs_status st = FX_VFS_OK;
    for (size_t g = 0; everything && g < w->glob_count && !st; g++) {
        fx_vfs_names *found = NULL;
        if ((st = fx_vfs_list(files, w->globs[g].bytes, w->globs[g].len, &found))) break;
        for (size_t i = 0; i < found->count && !st; i++) st = track(w, found->names[i].bytes, found->names[i].len, false);
        fx_vfs_free(found);
    }
    int64_t now = os_now();
    for (size_t i = 0; i < w->count && !st;) {
        tracked *t = &w->items[i];
        bool gone = false;
        bool look = everything || t->waiting || t->touched;
        t->touched = false;
        if (!look) {
            i++;
            continue;
        }
        if ((st = watch_check(w, files, t, now, &gone)) || !gone) {
            i++;
            continue;
        }
        if (!GROW(w->retired, w->retired_capacity, w->retired_count)) return FX_VFS_OUT_OF_MEMORY;
        w->retired[w->retired_count++] = untrack(w, i);
    }
    *changes = w->changes, *count = w->change_count;
    return st;
}
