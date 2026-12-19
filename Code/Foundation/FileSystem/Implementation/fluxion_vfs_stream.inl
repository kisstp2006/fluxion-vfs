/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* A stream is a kind and its state, in one allocation. A kind reads into the
 * caller's buffer, or hands out pieces of its own, or both; whichever it
 * lacks is made from the other here. */

typedef struct stream_kind {
    /* Null: take a piece and copy it. */
    fx_vfs_status (*read)(fx_vfs_stream *s, uint8_t *into, size_t capacity, size_t *got);
    /* Null: read into a buffer of the stream's. */
    fx_vfs_status (*next)(fx_vfs_stream *s, const uint8_t **piece, size_t *len);
    void (*close)(fx_vfs_stream *s);
} stream_kind;

struct fx_vfs_stream {
    const stream_kind *kind;
    const fx_vfs_stream_vtable *user;
    void *self;
    uint64_t size, done;
    /* What a piece handed out and a read has not taken yet. */
    const uint8_t *left;
    size_t left_len;
    uint8_t *buffer;
};

#define STREAM_BUFFER (64u * 1024u)

/* A stream with state bytes of its own after it, at s->self. */
static void *stream_make(const stream_kind *kind, size_t state, uint64_t size, fx_vfs_stream **out) {
    fx_vfs_stream *s = malloc(sizeof *s + state);
    if (!s) return NULL;
    *s = (fx_vfs_stream){kind, NULL, s + 1, size, 0, NULL, 0, NULL};
    *out = s;
    return s->self;
}

static fx_vfs_status user_read(fx_vfs_stream *s, uint8_t *into, size_t capacity, size_t *got) {
    return s->user->read(s->self, into, capacity, got);
}
static void user_close(fx_vfs_stream *s) {
    if (s->user->close) s->user->close(s->self);
}
static const stream_kind user_kind = {user_read, NULL, user_close};

FX_VFS_API fx_vfs_status fx_vfs_stream_create(const fx_vfs_stream_vtable *vtable, void *self, uint64_t size, fx_vfs_stream **out) {
    if (!vtable || !vtable->read || !out) return FX_VFS_INVALID_ARGUMENT;
    if (!stream_make(&user_kind, 0, size, out)) return FX_VFS_OUT_OF_MEMORY;
    (*out)->user = vtable, (*out)->self = self;
    return FX_VFS_OK;
}

/* Bytes in memory: one piece, the lot. */
typedef struct memory_stream {
    const uint8_t *bytes;
    size_t len;
} memory_stream;

static fx_vfs_status memory_next(fx_vfs_stream *s, const uint8_t **piece, size_t *len) {
    memory_stream *m = s->self;
    *piece = m->bytes, *len = m->len;
    m->len = 0;
    return FX_VFS_OK;
}
static const stream_kind memory_kind = {NULL, memory_next, NULL};

FX_VFS_API fx_vfs_status fx_vfs_stream_from_memory(const uint8_t *bytes, size_t len, fx_vfs_stream **out) {
    if (!out || (!bytes && len)) return FX_VFS_INVALID_ARGUMENT;
    memory_stream *m = stream_make(&memory_kind, sizeof *m, len, out);
    if (!m) return FX_VFS_OUT_OF_MEMORY;
    *m = (memory_stream){bytes, len};
    return FX_VFS_OK;
}

/* A file, or a stretch of one: read straight into the caller's buffer. */
typedef struct file_stream {
    os_file file;
    uint64_t at, end;
    bool owned;
} file_stream;

static fx_vfs_status file_read(fx_vfs_stream *s, uint8_t *into, size_t capacity, size_t *got) {
    file_stream *f = s->self;
    uint64_t left = f->end - f->at;
    size_t n = left < capacity ? (size_t)left : capacity;
    fx_vfs_status st = f->owned ? os_read(f->file, into, n, got) : os_read_at(f->file, into, n, f->at, got);
    f->at += *got;
    /* A file cut short since it was opened ends where it ends. */
    if (!st && *got < n) f->end = f->at;
    return st;
}
static void file_close(fx_vfs_stream *s) {
    file_stream *f = s->self;
    if (f->owned) os_close(f->file);
}
static const stream_kind file_kind = {file_read, NULL, file_close};

/* An open file, read from its start (owned, and closed with the stream), or
 * size bytes of a shared one from at. */
static fx_vfs_status file_stream_new(os_file file, bool owned, uint64_t at, uint64_t size, fx_vfs_stream **out) {
    file_stream *f = stream_make(&file_kind, sizeof *f, size, out);
    if (!f) return FX_VFS_OUT_OF_MEMORY;
    *f = (file_stream){file, at, at + size, owned};
    return FX_VFS_OK;
}

FX_VFS_API uint64_t fx_vfs_stream_size(const fx_vfs_stream *stream) { return stream ? stream->size : 0; }

FX_VFS_API fx_vfs_status fx_vfs_stream_read(fx_vfs_stream *s, uint8_t *into, size_t capacity, size_t *got) {
    *got = 0;
    if (!capacity) return FX_VFS_OK;
    if (!s->left_len) {
        fx_vfs_status st = s->kind->read ? s->kind->read(s, into, capacity, got) : s->kind->next(s, &s->left, &s->left_len);
        if (st || s->kind->read) {
            s->done += *got;
            return st;
        }
    }
    size_t n = s->left_len < capacity ? s->left_len : capacity;
    memcpy(into, s->left, n);
    s->left += n, s->left_len -= n;
    s->done += n;
    *got = n;
    return FX_VFS_OK;
}

FX_VFS_API fx_vfs_status fx_vfs_stream_next(fx_vfs_stream *s, const uint8_t **piece, size_t *len) {
    fx_vfs_status st = FX_VFS_OK;
    *len = 0;
    if (s->left_len) {
        *piece = s->left, *len = s->left_len;
        s->left_len = 0;
    } else if (s->kind->next) {
        st = s->kind->next(s, piece, len);
    } else if (!s->buffer && !(s->buffer = malloc(STREAM_BUFFER))) {
        return FX_VFS_OUT_OF_MEMORY;
    } else {
        *piece = s->buffer;
        st = s->kind->read(s, s->buffer, STREAM_BUFFER, len);
    }
    s->done += *len;
    return st;
}

FX_VFS_API fx_vfs_status fx_vfs_stream_read_all(fx_vfs_stream *s, uint64_t limit, uint8_t **bytes, size_t *len) {
    *bytes = NULL, *len = 0;
    uint64_t left = s->size > s->done ? s->size - s->done : 0;
    if (left > limit) return FX_VFS_TOO_LARGE;
    if (left > SIZE_MAX) return FX_VFS_OUT_OF_MEMORY;
    size_t size = (size_t)left, at = 0, got;
    uint8_t *out = fx_vfs_alloc(size);
    if (!out) return FX_VFS_OUT_OF_MEMORY;
    fx_vfs_status st = FX_VFS_OK;
    while (at < size && !(st = fx_vfs_stream_read(s, out + at, size - at, &got)) && got) at += got;
    if (at < size && st) {
        fx_vfs_free(out);
        return st;
    }
    *bytes = out, *len = at;
    return FX_VFS_OK;
}

FX_VFS_API void fx_vfs_stream_close(fx_vfs_stream *s) {
    if (!s) return;
    if (s->kind->close) s->kind->close(s);
    free(s->buffer);
    free(s);
}
