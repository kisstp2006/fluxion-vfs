/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* What the rest is built from: a growing array, a set of names, an arena of
 * bytes, and the listing every source adds to. */

/* Room for one more item of size bytes in *items, which holds count of
 * *capacity. */
static bool grow(void **items, size_t *capacity, size_t count, size_t size) {
    if (count < *capacity) return true;
    size_t cap = *capacity ? *capacity * 2 : 16;
    void *bigger = realloc(*items, cap * size);
    if (!bigger) return false;
    *items = bigger, *capacity = cap;
    return true;
}
#define GROW(items, capacity, count) grow((void **)&(items), &(capacity), (count), sizeof *(items))

static uint32_t name_hash(const uint8_t *p, size_t n) {
    uint64_t h = 0x9E3779B97F4A7C15ull ^ n, v;
    for (; n >= 8; p += 8, n -= 8) {
        memcpy(&v, p, 8);
        h = (h ^ v) * 0xFF51AFD7ED558CCDull;
        h ^= h >> 29;
    }
    v = 0;
    memcpy(&v, p, n);
    h = (h ^ v) * 0xC4CEB9FE1A85EC53ull;
    return (uint32_t)(h ^ h >> 32);
}

/* A set of names that live elsewhere: an array whose items each start with
 * an fx_vfs_name, stride bytes apart. A slot is the name's hash above its
 * index + 1, so the table grows without looking at a name again. */
typedef struct name_set {
    uint64_t *slots;
    size_t mask, count;
} name_set;

static const fx_vfs_name *set_name(const void *base, size_t stride, size_t i) {
    return (const fx_vfs_name *)((const char *)base + i * stride);
}

/* The index of the name, or SIZE_MAX. */
static size_t set_find(const name_set *s, const void *base, size_t stride, const uint8_t *p, size_t n) {
    if (!s->count) return SIZE_MAX;
    uint32_t h = name_hash(p, n);
    for (size_t i = h & s->mask;; i = (i + 1) & s->mask) {
        uint64_t slot = s->slots[i];
        if (!slot) return SIZE_MAX;
        if ((uint32_t)(slot >> 32) != h) continue;
        size_t at = (uint32_t)slot - 1;
        const fx_vfs_name *name = set_name(base, stride, at);
        if (name->len == n && memcmp(name->bytes, p, n) == 0) return at;
    }
}

static void set_place(uint64_t *slots, size_t mask, uint64_t slot) {
    size_t i = (uint32_t)(slot >> 32) & mask;
    while (slots[i]) i = (i + 1) & mask;
    slots[i] = slot;
}

/* Add the name at index, which is not in the set yet. */
static bool set_put(name_set *s, const uint8_t *p, size_t n, size_t index) {
    if ((s->count + 1) * 4 > (s->slots ? s->mask + 1 : 0) * 3) {
        size_t size = s->slots ? (s->mask + 1) * 2 : 64;
        uint64_t *slots = calloc(size, sizeof *slots);
        if (!slots) return false;
        if (s->slots)
            for (size_t i = 0; i <= s->mask; i++)
                if (s->slots[i]) set_place(slots, size - 1, s->slots[i]);
        free(s->slots);
        s->slots = slots, s->mask = size - 1;
    }
    set_place(s->slots, s->mask, (uint64_t)name_hash(p, n) << 32 | (uint64_t)(index + 1));
    s->count++;
    return true;
}

/* Take out the name at index; the slots after it move back into the gap. */
static void set_remove(name_set *s, const uint8_t *p, size_t n, size_t index) {
    if (!s->count) return;
    uint64_t want = (uint64_t)name_hash(p, n) << 32 | (uint64_t)(index + 1);
    size_t i = (uint32_t)(want >> 32) & s->mask;
    while (s->slots[i] != want) {
        if (!s->slots[i]) return;
        i = (i + 1) & s->mask;
    }
    for (size_t j = (i + 1) & s->mask; s->slots[j]; j = (j + 1) & s->mask) {
        size_t home = (uint32_t)(s->slots[j] >> 32) & s->mask;
        /* j may move to i unless its home lies in (i, j]. */
        if (i <= j ? (home <= i || home > j) : (home <= i && home > j)) s->slots[i] = s->slots[j], i = j;
    }
    s->slots[i] = 0;
    s->count--;
}

static void set_free(name_set *s) {
    free(s->slots);
    *s = (name_set){0};
}

/* Bytes that stay where they are put until the arena goes. */
typedef struct arena_block {
    struct arena_block *next;
    size_t used, capacity;
    uint8_t bytes[];
} arena_block;

typedef struct arena {
    arena_block *head;
} arena;

static uint8_t *arena_copy(arena *a, const void *p, size_t n) {
    arena_block *b = a->head;
    if (!b || b->capacity - b->used < n) {
        size_t cap = n > 65536 ? n : 65536;
        if (!(b = malloc(sizeof *b + cap))) return NULL;
        b->next = a->head, b->used = 0, b->capacity = cap;
        a->head = b;
    }
    uint8_t *at = b->bytes + b->used;
    if (n) memcpy(at, p, n);
    b->used += n;
    return at;
}

static void arena_free(arena *a) {
    for (arena_block *b = a->head, *next; b; b = next) next = b->next, free(b);
    a->head = NULL;
}

/* ------------------------------------------------------------------ globs */

/* The leading components of glob with no wildcard in them: where a walk can
 * start. A glob with none at all names one file, and starts in its
 * directory. */
static size_t glob_literal(const uint8_t *glob, size_t len) {
    size_t end = 0;
    for (size_t i = 0; i <= len; i++) {
        if (i < len && glob[i] != '/') {
            if (glob[i] == '*' || glob[i] == '?' || glob[i] == '[') return end;
            continue;
        }
        end = i;
    }
    while (end && glob[end - 1] == '/') end--;
    if (end == len) {
        while (end && glob[end - 1] != '/') end--;
        if (end) end--;
    }
    return end;
}

FX_VFS_API bool fx_vfs_glob_match(const uint8_t *glob, size_t glob_len, const uint8_t *path, size_t len) {
    if (!glob_len) return true;
    /* Everything under a fixed start: a comparison, not a match. */
    size_t fixed = glob_literal(glob, glob_len);
    if (fixed && glob_len == fixed + 3 && !memcmp(glob + fixed, "/**", 3))
        return len > fixed + 1 && path[fixed] == '/' && !memcmp(path, glob, fixed);
    fx_text_glob_options o = {true, false, '/'};
    return fx_text_glob_match(glob, glob_len, path, len, o);
}

/* How many components deep a match can be: SIZE_MAX with a '**'. */
static size_t glob_depth(const uint8_t *glob, size_t len) {
    size_t depth = 1;
    for (size_t i = 0; i < len; i++) {
        if (glob[i] == '*' && i + 1 < len && glob[i + 1] == '*') return SIZE_MAX;
        depth += glob[i] == '/';
    }
    return depth;
}

/* ------------------------------------------------------------------ listings */

struct fx_vfs_listing {
    fx_vfs_name *names;
    size_t count, capacity;
    arena text;
    /* Put back on each name a source offers: the mount's prefix. */
    const uint8_t *prefix;
    size_t prefix_len;
    /* Matched against the whole name, when the glob reaches past a prefix. */
    const uint8_t *filter;
    size_t filter_len;
};

FX_VFS_API fx_vfs_status fx_vfs_listing_add(fx_vfs_listing *into, const uint8_t *name, size_t len) {
    uint8_t full[2 * FX_VFS_PATH_MAX + 1];
    const uint8_t *p = name;
    size_t n = len;
    if (into->prefix_len) {
        if (into->prefix_len + 1 + len > sizeof full) return FX_VFS_PATH_TOO_LONG;
        memcpy(full, into->prefix, into->prefix_len);
        full[into->prefix_len] = '/';
        memcpy(full + into->prefix_len + 1, name, len);
        p = full, n = into->prefix_len + 1 + len;
    }
    if (into->filter && !fx_vfs_glob_match(into->filter, into->filter_len, p, n)) return FX_VFS_OK;
    /* Duplicates go once the names are in order. */
    if (!GROW(into->names, into->capacity, into->count)) return FX_VFS_OUT_OF_MEMORY;
    const uint8_t *kept = arena_copy(&into->text, p, n);
    if (!kept) return FX_VFS_OUT_OF_MEMORY;
    into->names[into->count++] = (fx_vfs_name){kept, n};
    return FX_VFS_OK;
}

static int name_order(const void *a, const void *b) {
    const fx_vfs_name *x = a, *y = b;
    size_t n = x->len < y->len ? x->len : y->len;
    int c = memcmp(x->bytes, y->bytes, n);
    return c ? c : (x->len > y->len) - (x->len < y->len);
}

/* The names, sorted, in one block: [fx_vfs_names][fx_vfs_name...][bytes]. */
static fx_vfs_status listing_take(fx_vfs_listing *l, fx_vfs_names **out) {
    /* A pack hands its names over in order already: sort only what came
     * after them, and merge the two runs. */
    fx_vfs_name *in = l->names, *merged = NULL;
    size_t n = l->count, sorted = n != 0;
    while (sorted < n && name_order(&in[sorted - 1], &in[sorted]) <= 0) sorted++;
    if (sorted < n) {
        qsort(in + sorted, n - sorted, sizeof *in, name_order);
        if (!(merged = malloc(n * sizeof *in))) return FX_VFS_OUT_OF_MEMORY;
        for (size_t i = 0, j = sorted, k = 0; k < n; k++)
            merged[k] = j == n || (i < sorted && name_order(&in[i], &in[j]) <= 0) ? in[i++] : in[j++];
        in = merged;
    }
    size_t bytes = 0;
    for (size_t i = 0; i < n; i++) bytes += in[i].len;
    fx_vfs_names *all = fx_vfs_alloc(sizeof *all + n * sizeof(fx_vfs_name) + bytes);
    if (!all) {
        free(merged);
        return FX_VFS_OUT_OF_MEMORY;
    }
    fx_vfs_name *names = (fx_vfs_name *)(all + 1);
    uint8_t *text = (uint8_t *)(names + n);
    size_t count = 0;
    for (size_t i = 0; i < n; i++) {
        /* Many mounts may have a name; it is listed once. */
        if (count && names[count - 1].len == in[i].len && !memcmp(names[count - 1].bytes, in[i].bytes, in[i].len)) continue;
        memcpy(text, in[i].bytes, in[i].len);
        names[count++] = (fx_vfs_name){text, in[i].len};
        text += in[i].len;
    }
    free(merged);
    all->count = count, all->names = names;
    *out = all;
    return FX_VFS_OK;
}

static void listing_free(fx_vfs_listing *l) {
    free(l->names);
    arena_free(&l->text);
}
