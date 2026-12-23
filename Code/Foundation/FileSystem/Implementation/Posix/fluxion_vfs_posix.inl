/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The system's part on Linux, Android, macOS and the BSDs; the change
 * notification is Linux's inotify, and elsewhere a watch polls. */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

typedef struct os_file {
    int fd;
} os_file;

#define OS_SEPARATOR '/'
/* Room for a base of up to 3 KiB and a virtual path. */
#define OS_PATH_MAX 4224

static fx_vfs_status os_error(void) {
    switch (errno) {
    case ENOENT:
    case ENOTDIR:
    case ENAMETOOLONG:
    case EISDIR:
    case ELOOP: return FX_VFS_NOT_FOUND;
    case EACCES:
    case EPERM:
    case EROFS: return FX_VFS_ACCESS_DENIED;
    case ENOMEM: return FX_VFS_OUT_OF_MEMORY;
    default: return FX_VFS_IO_ERROR;
    }
}

static int64_t os_mtime(const struct stat *st) {
#if defined(__APPLE__)
    return (int64_t)st->st_mtimespec.tv_sec * 1000000000LL + st->st_mtimespec.tv_nsec;
#else
    return (int64_t)st->st_mtim.tv_sec * 1000000000LL + st->st_mtim.tv_nsec;
#endif
}

/* What a stat of a path, through links, says. */
static fx_vfs_status os_stat_result(int failed, const struct stat *st, fx_vfs_stat *out, int *kind) {
    *kind = 0;
    if (failed) {
        fx_vfs_status s = os_error();
        return s == FX_VFS_NOT_FOUND ? FX_VFS_OK : s;
    }
    *kind = S_ISDIR(st->st_mode) ? 2 : S_ISREG(st->st_mode) ? 1 : 0;
    if (out) *out = (fx_vfs_stat){(uint64_t)st->st_size, os_mtime(st), true};
    return FX_VFS_OK;
}

static fx_vfs_status os_stat(const char *path, fx_vfs_stat *out, int *kind) {
    struct stat st;
    return os_stat_result(stat(path, &st), &st, out, kind);
}

/* A directory held open, and files opened and looked at relative to it. */
typedef struct os_dir {
    int fd;
} os_dir;

static fx_vfs_status os_dir_open(const char *base, os_dir *d) {
    d->fd = open(base, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    return d->fd < 0 ? os_error() : FX_VFS_OK;
}

static void os_dir_close(os_dir d) { close(d.fd); }

/* A relative path with its terminator, as the system wants it. */
static bool os_relative(const uint8_t *rel, size_t len, char *out) {
    if (!len || len > FX_VFS_PATH_MAX) return false;
    memcpy(out, rel, len);
    out[len] = 0;
    return true;
}

static fx_vfs_status os_open_at(os_dir d, const uint8_t *rel, size_t len, os_file *f) {
    char name[FX_VFS_PATH_MAX + 1];
    if (!os_relative(rel, len, name)) return FX_VFS_NOT_FOUND;
    f->fd = openat(d.fd, name, O_RDONLY | O_CLOEXEC);
    if (f->fd < 0) return os_error();
    struct stat st;
    if (fstat(f->fd, &st) == 0 && !S_ISREG(st.st_mode)) {
        close(f->fd);
        return FX_VFS_NOT_FOUND;
    }
    return FX_VFS_OK;
}

static fx_vfs_status os_stat_at(os_dir d, const uint8_t *rel, size_t len, fx_vfs_stat *out, int *kind) {
    char name[FX_VFS_PATH_MAX + 1];
    struct stat st;
    *kind = 0;
    if (!os_relative(rel, len, name)) return FX_VFS_OK;
    return os_stat_result(fstatat(d.fd, name, &st, 0), &st, out, kind);
}

static fx_vfs_status os_open(const char *path, os_file *f) {
    f->fd = open(path, O_RDONLY | O_CLOEXEC);
    if (f->fd < 0) return os_error();
    struct stat st;
    if (fstat(f->fd, &st) == 0 && !S_ISREG(st.st_mode)) {
        close(f->fd);
        return FX_VFS_NOT_FOUND;
    }
    return FX_VFS_OK;
}

static void os_close(os_file f) { close(f.fd); }

static fx_vfs_status os_size(os_file f, uint64_t *size) {
    struct stat st;
    if (fstat(f.fd, &st) != 0) return os_error();
    *size = (uint64_t)st.st_size;
    return FX_VFS_OK;
}

static fx_vfs_status os_read_at(os_file f, uint8_t *into, size_t n, uint64_t at, size_t *got) {
    size_t done = 0;
    while (done < n) {
        ssize_t r = pread(f.fd, into + done, n - done, (off_t)(at + done));
        if (r < 0) {
            if (errno == EINTR) continue;
            return os_error();
        }
        if (r == 0) break;
        done += (size_t)r;
    }
    *got = done;
    return FX_VFS_OK;
}

static fx_vfs_status os_read(os_file f, uint8_t *into, size_t n, size_t *got) {
    size_t done = 0;
    while (done < n) {
        ssize_t r = read(f.fd, into + done, n - done);
        if (r < 0) {
            if (errno == EINTR) continue;
            return os_error();
        }
        if (r == 0) break;
        done += (size_t)r;
    }
    *got = done;
    return FX_VFS_OK;
}

/* A file made empty, or new, for writing in order. */
static fx_vfs_status os_create(const char *path, os_file *f) {
    f->fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    return f->fd < 0 ? os_error() : FX_VFS_OK;
}

static fx_vfs_status os_write(os_file f, const uint8_t *bytes, size_t size) {
    for (size_t done = 0; done < size;) {
        ssize_t w = write(f.fd, bytes + done, size - done);
        if (w < 0) {
            if (errno == EINTR) continue;
            return os_error();
        }
        done += (size_t)w;
    }
    return FX_VFS_OK;
}

static fx_vfs_status os_make_dir(const char *path) {
    if (mkdir(path, 0777) == 0 || errno == EEXIST) return FX_VFS_OK;
    return os_error();
}

/* What was written, on the disc itself. */
static fx_vfs_status os_flush(os_file f) { return fsync(f.fd) == 0 ? FX_VFS_OK : os_error(); }

/* from takes the place of to, which may be there or not. */
static fx_vfs_status os_replace(const char *from, const char *to) { return rename(from, to) == 0 ? FX_VFS_OK : os_error(); }

static fx_vfs_status os_delete(const char *path) { return unlink(path) == 0 ? FX_VFS_OK : os_error(); }

typedef fx_vfs_status (*os_entry_fn)(void *context, const char *name, size_t len, bool directory);

/* The entries of an open directory, which it closes; only files and
 * directories, links left out. */
static fx_vfs_status os_list_open(DIR *d, os_entry_fn fn, void *context) {
    if (!d) {
        fx_vfs_status s = os_error();
        return s == FX_VFS_NOT_FOUND ? FX_VFS_OK : s;
    }
    fx_vfs_status s = FX_VFS_OK;
    struct dirent *e;
    while (s == FX_VFS_OK && (e = readdir(d)) != NULL) {
        const char *name = e->d_name;
        if (name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2]))) continue;
        int type = e->d_type;
        if (type == DT_UNKNOWN) {
            struct stat st;
            if (fstatat(dirfd(d), name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
            type = S_ISDIR(st.st_mode) ? DT_DIR : S_ISREG(st.st_mode) ? DT_REG : DT_LNK;
        }
        if (type != DT_DIR && type != DT_REG) continue;
        s = fn(context, name, strlen(name), type == DT_DIR);
    }
    closedir(d);
    return s;
}

static fx_vfs_status os_list_dir(const char *path, os_entry_fn fn, void *context) { return os_list_open(opendir(path), fn, context); }

/* The directory rel under d ("" for d itself). */
static fx_vfs_status os_list_at(os_dir d, const uint8_t *rel, size_t len, os_entry_fn fn, void *context) {
    char name[FX_VFS_PATH_MAX + 1] = ".";
    if (len && !os_relative(rel, len, name)) return FX_VFS_NOT_FOUND;
    int fd = openat(d.fd, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return os_list_open(NULL, fn, context);
    DIR *dir = fdopendir(fd);
    if (!dir) close(fd);
    return os_list_open(dir, fn, context);
}

static fx_vfs_status os_base(const char *path, char *out, size_t capacity) {
    char full[PATH_MAX];
    if (!realpath(path, full)) return os_error();
    size_t len = strlen(full);
    if (len + 2 > capacity) return FX_VFS_PATH_TOO_LONG;
    memcpy(out, full, len);
    if (out[len - 1] != '/') out[len++] = '/';
    out[len] = 0;
    return FX_VFS_OK;
}

typedef struct os_case_search {
    const char *want;
    size_t len;
    bool found;
} os_case_search;

static fx_vfs_status os_case_entry(void *context, const char *name, size_t len, bool directory) {
    (void)directory;
    os_case_search *c = context;
    if (len == c->len && memcmp(name, c->want, len) == 0) c->found = true;
    return FX_VFS_OK;
}

static bool os_case_matches(const char *base, size_t base_len, const char *rel, size_t rel_len) {
    char dir[PATH_MAX + FX_VFS_PATH_MAX];
    memcpy(dir, base, base_len);
    size_t start = 0;
    while (start < rel_len) {
        size_t end = start;
        while (end < rel_len && rel[end] != '/') end++;
        memcpy(dir + base_len, rel, start);
        dir[base_len + start] = 0;
        os_case_search c = {rel + start, end - start, false};
        os_list_dir(dir, os_case_entry, &c);
        if (!c.found) {
            /* Not there in any spelling is not a question of case. */
            memcpy(dir + base_len, rel, end);
            dir[base_len + end] = 0;
            int kind;
            os_stat(dir, NULL, &kind);
            return kind == 0;
        }
        start = end + 1;
    }
    return true;
}

typedef struct os_mapping {
    int unused;
} os_mapping;

static fx_vfs_status os_map(const char *path, const uint8_t **bytes, size_t *len, os_mapping *m) {
    (void)m;
    os_file f;
    fx_vfs_status s = os_open(path, &f);
    if (s) return s;
    uint64_t size = 0;
    s = os_size(f, &size);
    if (!s && size == 0) s = FX_VFS_CORRUPT;
    if (!s) {
        void *p = mmap(NULL, (size_t)size, PROT_READ, MAP_PRIVATE, f.fd, 0);
        if (p == MAP_FAILED) s = os_error();
        else *bytes = p, *len = (size_t)size;
    }
    os_close(f);
    return s;
}

static void os_unmap(const uint8_t *bytes, size_t len, os_mapping *m) {
    (void)m;
    munmap((void *)bytes, len);
}

static int64_t os_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
}

/* ------------------------------------------------------------- notify */

#if defined(__linux__)
# include <sys/inotify.h>
# define OS_NOTIFY_SUPPORTED 1

typedef struct os_watched {
    int wd;
    char *path;
    /* Which tree it is under, and where its path under that tree starts. */
    size_t tree, rel;
} os_watched;

typedef struct os_notify {
    int fd;
    os_watched *dirs;
    size_t count, capacity, trees;
} os_notify;

static const uint32_t os_notify_mask = IN_MODIFY | IN_ATTRIB | IN_CLOSE_WRITE | IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO |
                                       IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR;

static fx_vfs_status os_notify_one(os_notify *n, const char *path, size_t tree, size_t rel) {
    int wd = inotify_add_watch(n->fd, path, os_notify_mask);
    if (wd < 0) return os_error();
    for (size_t i = 0; i < n->count; i++)
        if (n->dirs[i].wd == wd) return FX_VFS_OK;
    if (n->count == n->capacity) {
        size_t cap = n->capacity ? n->capacity * 2 : 16;
        os_watched *grown = realloc(n->dirs, cap * sizeof *grown);
        if (!grown) return FX_VFS_OUT_OF_MEMORY;
        n->dirs = grown, n->capacity = cap;
    }
    char *copy = strdup(path);
    if (!copy) return FX_VFS_OUT_OF_MEMORY;
    n->dirs[n->count++] = (os_watched){wd, copy, tree, rel};
    return FX_VFS_OK;
}

typedef struct os_notify_walk {
    os_notify *n;
    size_t tree, root;
    char path[PATH_MAX];
    size_t len;
} os_notify_walk;

static fx_vfs_status os_notify_entry(void *context, const char *name, size_t len, bool directory) {
    os_notify_walk *w = context;
    if (!directory || w->len + len + 2 > sizeof w->path) return FX_VFS_OK;
    size_t was = w->len;
    w->path[w->len++] = '/';
    memcpy(w->path + w->len, name, len);
    w->len += len;
    w->path[w->len] = 0;
    os_notify_one(w->n, w->path, w->tree, w->root);
    os_list_dir(w->path, os_notify_entry, w);
    w->len = was;
    w->path[was] = 0;
    return FX_VFS_OK;
}

static fx_vfs_status os_notify_add(os_notify *n, const char *path) {
    if (n->fd <= 0) {
        n->fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (n->fd < 0) return os_error();
    }
    size_t root = strlen(path) + 1;
    fx_vfs_status s = os_notify_one(n, path, n->trees, root);
    if (s) return s;
    os_notify_walk *w = malloc(sizeof *w);
    if (!w) return FX_VFS_OUT_OF_MEMORY;
    w->n = n, w->tree = n->trees++, w->root = root, w->len = strlen(path);
    if (w->len >= sizeof w->path) w->len = 0;
    memcpy(w->path, path, w->len);
    w->path[w->len] = 0;
    os_list_dir(w->path, os_notify_entry, w);
    free(w);
    return FX_VFS_OK;
}

/* What a drain found: nothing, only files changed in place (each handed to
 * fn by its tree and its path under it), or more than that - an add, a
 * removal, a rename, a lost overflow - which only a full look can answer. */
typedef enum os_moved { OS_QUIET = 0, OS_IN_PLACE = 1, OS_EVERYTHING = 2 } os_moved;
typedef void (*os_changed_fn)(void *context, size_t tree, const char *rel, size_t len);

static os_moved os_notify_drain(os_notify *n, os_changed_fn fn, void *context) {
    if (n->fd <= 0) return OS_QUIET;
    os_moved moved = OS_QUIET;
    char buffer[16 * 1024] __attribute__((aligned(__alignof__(struct inotify_event))));
    for (;;) {
        ssize_t got = read(n->fd, buffer, sizeof buffer);
        if (got < 0) return errno == EAGAIN ? moved : OS_EVERYTHING;
        if (got == 0) return moved;
        for (ssize_t at = 0; at + (ssize_t)sizeof(struct inotify_event) <= got;) {
            const struct inotify_event *e = (const struct inotify_event *)(buffer + at);
            at += (ssize_t)(sizeof *e + e->len);
            const os_watched *dir = NULL;
            for (size_t i = 0; i < n->count && !dir; i++)
                if (n->dirs[i].wd == e->wd) dir = &n->dirs[i];
            bool in_place = (e->mask & (IN_MODIFY | IN_CLOSE_WRITE | IN_ATTRIB)) && !(e->mask & IN_ISDIR) && e->len && dir;
            if (!in_place) {
                moved = OS_EVERYTHING;
                /* A directory that appeared is watched too. */
                if (dir && (e->mask & IN_ISDIR) && (e->mask & (IN_CREATE | IN_MOVED_TO)) && e->len) {
                    char full[PATH_MAX];
                    snprintf(full, sizeof full, "%s/%s", dir->path, e->name);
                    os_notify_one(n, full, dir->tree, dir->rel);
                }
                continue;
            }
            if (moved < OS_IN_PLACE) moved = OS_IN_PLACE;
            char rel[PATH_MAX];
            const char *under = strlen(dir->path) > dir->rel ? dir->path + dir->rel : "";
            int len = snprintf(rel, sizeof rel, "%s%s%s", under, *under ? "/" : "", e->name);
            if (fn && len > 0 && (size_t)len < sizeof rel) fn(context, dir->tree, rel, (size_t)len);
        }
    }
}

static void os_notify_close(os_notify *n) {
    for (size_t i = 0; i < n->count; i++) free(n->dirs[i].path);
    free(n->dirs);
    if (n->fd > 0) close(n->fd);
}
#else
# define OS_NOTIFY_SUPPORTED 0
typedef struct os_notify {
    int unused;
} os_notify;
static fx_vfs_status os_notify_add(os_notify *n, const char *path) {
    (void)n, (void)path;
    return FX_VFS_UNSUPPORTED;
}
typedef enum os_moved { OS_QUIET = 0, OS_IN_PLACE = 1, OS_EVERYTHING = 2 } os_moved;
typedef void (*os_changed_fn)(void *context, size_t tree, const char *rel, size_t len);

static os_moved os_notify_drain(os_notify *n, os_changed_fn fn, void *context) {
    (void)n, (void)fn, (void)context;
    return OS_QUIET;
}
static void os_notify_close(os_notify *n) { (void)n; }
#endif
