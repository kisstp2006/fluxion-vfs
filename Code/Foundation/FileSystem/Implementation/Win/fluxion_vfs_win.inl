/* SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The system's part on Windows. A directory's base is made absolute once and
 * prefixed with \\?\, so a path is handed to the kernel as it is - no length
 * limit, no second parsing - with its separators turned round on the way. */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

typedef struct os_file {
    HANDLE h;
} os_file;

#define OS_SEPARATOR '\\'
/* Room for a base of up to 3 KiB and a virtual path. */
#define OS_PATH_MAX 4224

/* UTF-8 to UTF-16, '/' to '\\'; false for bytes that are not UTF-8. */
static bool os_wide(const char *path, WCHAR *out) {
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, out, OS_PATH_MAX);
    if (n <= 0) return false;
    for (WCHAR *c = out; *c; c++)
        if (*c == L'/') *c = L'\\';
    return true;
}

static size_t os_narrow(const WCHAR *name, char *out, size_t capacity) {
    int n = WideCharToMultiByte(CP_UTF8, 0, name, -1, out, (int)capacity, NULL, NULL);
    return n > 0 ? (size_t)n - 1 : 0;
}

static fx_vfs_status os_error(void) {
    switch (GetLastError()) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_NAME:
    case ERROR_BAD_PATHNAME:
    case ERROR_DIRECTORY:
    case ERROR_FILENAME_EXCED_RANGE: return FX_VFS_NOT_FOUND;
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION: return FX_VFS_ACCESS_DENIED;
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY: return FX_VFS_OUT_OF_MEMORY;
    default: return FX_VFS_IO_ERROR;
    }
}

static int64_t os_time(FILETIME t) {
    /* 100 ns ticks since 1601 to nanoseconds since 1970. */
    uint64_t ticks = (uint64_t)t.dwHighDateTime << 32 | t.dwLowDateTime;
    return ((int64_t)ticks - 116444736000000000LL) * 100;
}

/* What is at path: 0 nothing, 1 a file, 2 a directory. */
static fx_vfs_status os_stat(const char *path, fx_vfs_stat *stat, int *kind) {
    WCHAR wide[OS_PATH_MAX];
    WIN32_FILE_ATTRIBUTE_DATA a;
    *kind = 0;
    if (!os_wide(path, wide)) return FX_VFS_OK;
    if (!GetFileAttributesExW(wide, GetFileExInfoStandard, &a)) {
        fx_vfs_status s = os_error();
        return s == FX_VFS_NOT_FOUND ? FX_VFS_OK : s;
    }
    *kind = (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 2 : 1;
    if (stat) {
        stat->size = (uint64_t)a.nFileSizeHigh << 32 | a.nFileSizeLow;
        stat->mtime_ns = os_time(a.ftLastWriteTime);
        stat->has_mtime = true;
    }
    return FX_VFS_OK;
}

/* A directory held open, and files opened and looked at relative to it with
 * the kernel's own calls: the path is parsed from there, not from the root. */
typedef struct os_dir {
    HANDLE h;
} os_dir;

typedef LONG os_ntstatus;
typedef struct os_unicode {
    USHORT length, capacity;
    WCHAR *buffer;
} os_unicode;
typedef struct os_attributes {
    ULONG length;
    HANDLE root;
    os_unicode *name;
    ULONG attributes;
    void *security, *quality;
} os_attributes;
typedef struct os_io_status {
    union {
        os_ntstatus status;
        void *pointer;
    };
    ULONG_PTR information;
} os_io_status;
typedef struct os_open_info {
    LARGE_INTEGER created, accessed, written, changed, allocated, size;
    ULONG attributes;
} os_open_info;

typedef os_ntstatus(NTAPI *os_create_fn)(HANDLE *, ACCESS_MASK, os_attributes *, os_io_status *, LARGE_INTEGER *, ULONG, ULONG, ULONG, ULONG,
                                        void *, ULONG);
typedef os_ntstatus(NTAPI *os_query_fn)(os_attributes *, os_open_info *);
typedef os_ntstatus(NTAPI *os_list_fn)(HANDLE, HANDLE, void *, void *, os_io_status *, void *, ULONG, int, BOOLEAN, os_unicode *, BOOLEAN);
typedef os_ntstatus(NTAPI *os_close_fn)(HANDLE);

static struct {
    os_create_fn create;
    os_query_fn query;
    os_list_fn list;
    os_close_fn close;
} os_nt;

static bool os_nt_ready(void) {
    if (!os_nt.query) {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        if (!ntdll) return false;
        os_nt.create = (os_create_fn)(void (*)(void))GetProcAddress(ntdll, "NtCreateFile");
        os_nt.query = (os_query_fn)(void (*)(void))GetProcAddress(ntdll, "NtQueryFullAttributesFile");
        os_nt.list = (os_list_fn)(void (*)(void))GetProcAddress(ntdll, "NtQueryDirectoryFile");
        os_nt.close = (os_close_fn)(void (*)(void))GetProcAddress(ntdll, "NtClose");
    }
    return os_nt.create && os_nt.query && os_nt.list && os_nt.close;
}

static fx_vfs_status os_nt_error(os_ntstatus st) {
    switch ((ULONG)st) {
    case 0xC000000F: /* no such file */
    case 0xC0000033: /* name invalid */
    case 0xC0000034: /* name not found */
    case 0xC000003A: /* path not found */
    case 0xC000003B: /* path syntax bad */
    case 0xC0000056: /* delete pending */
    case 0xC00000BA: /* is a directory */
    case 0xC0000103: /* not a directory */
    case 0xC0000106: /* name too long */ return FX_VFS_NOT_FOUND;
    case 0xC0000022: /* access denied */
    case 0xC0000043: /* sharing violation */ return FX_VFS_ACCESS_DENIED;
    case 0xC0000017:
    case 0xC000009A: return FX_VFS_OUT_OF_MEMORY;
    default: return FX_VFS_IO_ERROR;
    }
}

static fx_vfs_status os_dir_open(const char *base, os_dir *d) {
    WCHAR wide[OS_PATH_MAX];
    if (!os_nt_ready()) return FX_VFS_UNSUPPORTED;
    if (!os_wide(base, wide)) return FX_VFS_NOT_FOUND;
    d->h = CreateFileW(wide, FILE_LIST_DIRECTORY | FILE_TRAVERSE | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                       OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    return d->h == INVALID_HANDLE_VALUE ? os_error() : FX_VFS_OK;
}

static void os_dir_close(os_dir d) { CloseHandle(d.h); }

/* A virtual path under d as the kernel names it; false if it cannot. */
static bool os_relative(os_dir d, const uint8_t *rel, size_t len, WCHAR *wide, os_unicode *name, os_attributes *a) {
    /* Mostly ASCII: widened in place, no conversion call. */
    size_t ascii = 0;
    while (ascii < len && rel[ascii] < 0x80) wide[ascii] = rel[ascii] == '/' ? L'\\' : rel[ascii], ascii++;
    int n = (int)len;
    if (ascii < len) {
        n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)rel, (int)len, wide, FX_VFS_PATH_MAX);
        if (n <= 0) return false;
        for (int i = 0; i < n; i++)
            if (wide[i] == L'/') wide[i] = L'\\';
    }
    *name = (os_unicode){(USHORT)(n * 2), (USHORT)(n * 2), wide};
    /* Case-insensitive, as every Win32 open is. */
    *a = (os_attributes){sizeof *a, d.h, name, 0x40, NULL, NULL};
    return true;
}

static fx_vfs_status os_open_at(os_dir d, const uint8_t *rel, size_t len, os_file *f) {
    WCHAR wide[FX_VFS_PATH_MAX];
    os_unicode name;
    os_attributes a;
    os_io_status io;
    if (!os_relative(d, rel, len, wide, &name, &a)) return FX_VFS_NOT_FOUND;
    /* FILE_OPEN, a file and not a directory, read in order, synchronously. */
    os_ntstatus st = os_nt.create(&f->h, GENERIC_READ | SYNCHRONIZE, &a, &io, NULL, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  1, 0x40 | 0x20 | 0x04, NULL, 0);
    return st < 0 ? os_nt_error(st) : FX_VFS_OK;
}

static fx_vfs_status os_stat_at(os_dir d, const uint8_t *rel, size_t len, fx_vfs_stat *stat, int *kind) {
    WCHAR wide[FX_VFS_PATH_MAX];
    os_unicode name;
    os_attributes a;
    os_open_info info;
    *kind = 0;
    if (!os_relative(d, rel, len, wide, &name, &a)) return FX_VFS_OK;
    os_ntstatus st = os_nt.query(&a, &info);
    if (st < 0) {
        fx_vfs_status s = os_nt_error(st);
        return s == FX_VFS_NOT_FOUND ? FX_VFS_OK : s;
    }
    *kind = (info.attributes & FILE_ATTRIBUTE_DIRECTORY) ? 2 : 1;
    if (stat) {
        FILETIME t = {info.written.LowPart, (DWORD)info.written.HighPart};
        *stat = (fx_vfs_stat){(uint64_t)info.size.QuadPart, os_time(t), true};
    }
    return FX_VFS_OK;
}

static fx_vfs_status os_open(const char *path, os_file *f) {
    WCHAR wide[OS_PATH_MAX];
    if (!os_wide(path, wide)) return FX_VFS_NOT_FOUND;
    f->h = CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (f->h != INVALID_HANDLE_VALUE) return FX_VFS_OK;
    fx_vfs_status s = os_error();
    /* A directory opened as a file is refused as denied; it is not there. */
    DWORD attributes = GetFileAttributesW(wide);
    if (s == FX_VFS_ACCESS_DENIED && attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)) return FX_VFS_NOT_FOUND;
    return s;
}

static void os_close(os_file f) { CloseHandle(f.h); }

static fx_vfs_status os_size(os_file f, uint64_t *size) {
    LARGE_INTEGER n;
    if (!GetFileSizeEx(f.h, &n)) return os_error();
    *size = (uint64_t)n.QuadPart;
    return FX_VFS_OK;
}

/* n bytes at at, or fewer at the end of the file. */
static fx_vfs_status os_read_at(os_file f, uint8_t *into, size_t n, uint64_t at, size_t *got) {
    size_t done = 0;
    while (done < n) {
        OVERLAPPED o = {0};
        o.Offset = (DWORD)(at + done), o.OffsetHigh = (DWORD)((at + done) >> 32);
        DWORD want = n - done > 0x40000000 ? 0x40000000 : (DWORD)(n - done), read = 0;
        if (!ReadFile(f.h, into + done, want, &read, &o)) {
            if (GetLastError() == ERROR_HANDLE_EOF) break;
            return os_error();
        }
        if (!read) break;
        done += read;
    }
    *got = done;
    return FX_VFS_OK;
}

/* The next bytes from where the file is, for a whole file read in order. */
static fx_vfs_status os_read(os_file f, uint8_t *into, size_t n, size_t *got) {
    size_t done = 0;
    while (done < n) {
        DWORD want = n - done > 0x40000000 ? 0x40000000 : (DWORD)(n - done), read = 0;
        if (!ReadFile(f.h, into + done, want, &read, NULL)) return os_error();
        if (!read) break;
        done += read;
    }
    *got = done;
    return FX_VFS_OK;
}

/* A file made empty, or new, for writing in order. */
static fx_vfs_status os_create(const char *path, os_file *f) {
    WCHAR wide[OS_PATH_MAX];
    if (!os_wide(path, wide)) return FX_VFS_NOT_FOUND;
    f->h = CreateFileW(wide, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    return f->h == INVALID_HANDLE_VALUE ? os_error() : FX_VFS_OK;
}

static fx_vfs_status os_write(os_file f, const uint8_t *bytes, size_t size) {
    for (size_t done = 0; done < size;) {
        DWORD want = size - done > 0x40000000 ? 0x40000000 : (DWORD)(size - done), wrote = 0;
        if (!WriteFile(f.h, bytes + done, want, &wrote, NULL)) return os_error();
        done += wrote;
    }
    return FX_VFS_OK;
}

static fx_vfs_status os_make_dir(const char *path) {
    WCHAR wide[OS_PATH_MAX];
    if (!os_wide(path, wide)) return FX_VFS_NOT_FOUND;
    if (CreateDirectoryW(wide, NULL) || GetLastError() == ERROR_ALREADY_EXISTS) return FX_VFS_OK;
    return os_error();
}

/* What was written, on the disc itself. */
static fx_vfs_status os_flush(os_file f) { return FlushFileBuffers(f.h) ? FX_VFS_OK : os_error(); }

/* from takes the place of to, which may be there or not. The kernel's newer
 * rename leaves whoever has the older file open reading it; a disc that knows
 * no such rename, FAT or a share, gets the older one. */
static fx_vfs_status os_replace(const char *from, const char *to) {
    enum { REPLACE_IF_EXISTS = 1, POSIX_SEMANTICS = 2, RENAME_INFO_EX = 22 };
    WCHAR wide_from[OS_PATH_MAX];
    union {
        struct {
            DWORD flags;
            HANDLE root;
            DWORD bytes;
            WCHAR name[OS_PATH_MAX];
        } rename;
        FILE_RENAME_INFO aligned;
    } to_be;
    WCHAR *wide_to = to_be.rename.name;
    if (!os_wide(from, wide_from) || !os_wide(to, wide_to)) return FX_VFS_NOT_FOUND;
    HANDLE h = CreateFileW(wide_from, DELETE | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        to_be.rename.flags = REPLACE_IF_EXISTS | POSIX_SEMANTICS;
        to_be.rename.root = NULL;
        to_be.rename.bytes = (DWORD)(wcslen(wide_to) * sizeof(WCHAR));
        BOOL moved = SetFileInformationByHandle(h, (FILE_INFO_BY_HANDLE_CLASS)RENAME_INFO_EX, &to_be, sizeof to_be);
        CloseHandle(h);
        if (moved) return FX_VFS_OK;
    }
    return MoveFileExW(wide_from, wide_to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) ? FX_VFS_OK : os_error();
}

static fx_vfs_status os_delete(const char *path) {
    WCHAR wide[OS_PATH_MAX];
    if (!os_wide(path, wide)) return FX_VFS_NOT_FOUND;
    return DeleteFileW(wide) ? FX_VFS_OK : os_error();
}

/* Each entry of the directory at path: name, and whether it is a directory.
 * Links are passed over, as a walk does not follow them. */
typedef fx_vfs_status (*os_entry_fn)(void *context, const char *name, size_t len, bool directory);

/* The entries of the directory rel under d ("" for d itself), a buffer of
 * them per call to the kernel; links are left out. */
static fx_vfs_status os_list_at(os_dir d, const uint8_t *rel, size_t len, os_entry_fn fn, void *context) {
    WCHAR wide[FX_VFS_PATH_MAX];
    os_unicode name;
    os_attributes a;
    os_io_status io;
    HANDLE h;
    if (!os_relative(d, rel, len, wide, &name, &a)) return FX_VFS_NOT_FOUND;
    /* FILE_OPEN, a directory, synchronously. */
    os_ntstatus st = os_nt.create(&h, FILE_LIST_DIRECTORY | SYNCHRONIZE, &a, &io, NULL, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  1, 0x01 | 0x20, NULL, 0);
    if (st < 0) return os_nt_error(st);
    static _Thread_local uint64_t buffer[8192];
    fx_vfs_status s = FX_VFS_OK;
    /* FileDirectoryInformation: next offset at 0, attributes at 56, name
     * length in bytes at 60, the name at 64. */
    while (!s && (st = os_nt.list(h, NULL, NULL, NULL, &io, buffer, sizeof buffer, 1, FALSE, NULL, FALSE)) >= 0) {
        for (const uint8_t *e = (const uint8_t *)buffer;;) {
            ULONG next, attributes, bytes;
            memcpy(&next, e, 4), memcpy(&attributes, e + 56, 4), memcpy(&bytes, e + 60, 4);
            const WCHAR *w = (const WCHAR *)(e + 64);
            size_t n = bytes / 2;
            bool dot = w[0] == L'.' && (n == 1 || (n == 2 && w[1] == L'.'));
            if (!dot && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                char narrow[MAX_PATH * 3];
                size_t k = 0;
                while (k < n && w[k] < 0x80) narrow[k] = (char)w[k], k++;
                if (k < n) k = (size_t)WideCharToMultiByte(CP_UTF8, 0, w, (int)n, narrow, sizeof narrow, NULL, NULL);
                if (k) s = fn(context, narrow, k, (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
            }
            if (s || !next) break;
            e += next;
        }
    }
    os_nt.close(h);
    /* No more files ends the loop; anything else is the device. */
    return s ? s : (ULONG)st == 0x80000006 ? FX_VFS_OK : os_nt_error(st);
}

/* path made absolute and ready for the kernel as it is, with a separator on
 * the end. */
static fx_vfs_status os_base(const char *path, char *out, size_t capacity) {
    WCHAR wide[OS_PATH_MAX], full[OS_PATH_MAX], *at = full;
    if (!os_wide(path, wide)) return FX_VFS_NOT_FOUND;
    DWORD n = GetFullPathNameW(wide, OS_PATH_MAX - 8, full, NULL);
    if (!n || n >= OS_PATH_MAX - 8) return FX_VFS_NOT_FOUND;
    char prefix[16];
    if (full[0] == L'\\' && full[1] == L'\\') {
        if (full[2] == L'?' || full[2] == L'.') strcpy(prefix, ""); /* already a device path */
        else strcpy(prefix, "\\\\?\\UNC\\"), at = full + 2;
    } else {
        strcpy(prefix, "\\\\?\\");
    }
    size_t p = strlen(prefix);
    memcpy(out, prefix, p);
    size_t len = os_narrow(at, out + p, capacity - p - 2);
    if (!len) return FX_VFS_NOT_FOUND;
    len += p;
    if (out[len - 1] != '\\') out[len++] = '\\';
    out[len] = 0;
    return FX_VFS_OK;
}

/* Is every component of the relative path spelled on disk as it is here?
 * One lookup per component, which hands back the name as it is stored. */
static bool os_case_matches(const char *base, size_t base_len, const char *rel, size_t rel_len) {
    char full[OS_PATH_MAX];
    WCHAR wide[OS_PATH_MAX];
    memcpy(full, base, base_len);
    size_t start = 0;
    while (start < rel_len) {
        size_t end = start;
        while (end < rel_len && rel[end] != '/') end++;
        memcpy(full + base_len, rel, end);
        full[base_len + end] = 0;
        if (!os_wide(full, wide)) return false;
        WIN32_FIND_DATAW d;
        HANDLE h = FindFirstFileExW(wide, FindExInfoBasic, &d, FindExSearchNameMatch, NULL, 0);
        if (h == INVALID_HANDLE_VALUE) return true; /* not there: not a question of case */
        FindClose(h);
        char name[MAX_PATH * 3 + 1];
        size_t len = os_narrow(d.cFileName, name, sizeof name);
        if (len != end - start || memcmp(name, rel + start, len) != 0) return false;
        start = end + 1;
    }
    return true;
}

typedef struct os_mapping {
    HANDLE section;
} os_mapping;

static fx_vfs_status os_map(const char *path, const uint8_t **bytes, size_t *len, os_mapping *m) {
    os_file f;
    fx_vfs_status s = os_open(path, &f);
    if (s) return s;
    uint64_t size = 0;
    s = os_size(f, &size);
    if (!s && size == 0) s = FX_VFS_CORRUPT;
    if (!s && size > (uint64_t)SIZE_MAX) s = FX_VFS_OUT_OF_MEMORY;
    if (!s) {
        m->section = CreateFileMappingW(f.h, NULL, PAGE_READONLY, 0, 0, NULL);
        if (!m->section) s = os_error();
    }
    if (!s) {
        *bytes = MapViewOfFile(m->section, FILE_MAP_READ, 0, 0, (SIZE_T)size);
        if (!*bytes) {
            s = os_error();
            CloseHandle(m->section);
        }
        *len = (size_t)size;
    }
    os_close(f);
    return s;
}

static void os_unmap(const uint8_t *bytes, size_t len, os_mapping *m) {
    (void)len;
    UnmapViewOfFile(bytes);
    CloseHandle(m->section);
}

static int64_t os_now(void) {
    static LARGE_INTEGER frequency;
    LARGE_INTEGER now;
    if (!frequency.QuadPart) QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&now);
    return (int64_t)((double)now.QuadPart * 1e9 / (double)frequency.QuadPart);
}

/* ------------------------------------------------------------- notify */

#define OS_NOTIFY_SUPPORTED 1

typedef struct os_tree {
    HANDLE handle, event;
    OVERLAPPED overlapped;
    DWORD buffer[16 * 1024];
} os_tree;

typedef struct os_notify {
    os_tree **trees;
    size_t count, capacity;
} os_notify;

static bool os_tree_issue(os_tree *t) {
    t->overlapped.Internal = 0, t->overlapped.InternalHigh = 0;
    const DWORD filter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_ATTRIBUTES |
                         FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_CREATION;
    return ReadDirectoryChangesW(t->handle, t->buffer, sizeof t->buffer, TRUE, filter, NULL, &t->overlapped, NULL) != 0;
}

static fx_vfs_status os_notify_add(os_notify *n, const char *path) {
    WCHAR wide[OS_PATH_MAX];
    if (!os_wide(path, wide)) return FX_VFS_NOT_FOUND;
    if (n->count == n->capacity) {
        size_t cap = n->capacity ? n->capacity * 2 : 4;
        os_tree **grown = realloc(n->trees, cap * sizeof *grown);
        if (!grown) return FX_VFS_OUT_OF_MEMORY;
        n->trees = grown, n->capacity = cap;
    }
    os_tree *t = calloc(1, sizeof *t);
    if (!t) return FX_VFS_OUT_OF_MEMORY;
    t->handle = CreateFileW(wide, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, NULL);
    if (t->handle == INVALID_HANDLE_VALUE) {
        fx_vfs_status s = os_error();
        free(t);
        return s;
    }
    t->event = CreateEventW(NULL, TRUE, FALSE, NULL);
    t->overlapped.hEvent = t->event;
    if (!t->event || !os_tree_issue(t)) {
        fx_vfs_status s = os_error();
        if (t->event) CloseHandle(t->event);
        CloseHandle(t->handle);
        free(t);
        return s;
    }
    n->trees[n->count++] = t;
    return FX_VFS_OK;
}

/* What a drain found: nothing, only files changed in place (each handed to
 * fn by its tree and its path under it), or more than that - an add, a
 * removal, a rename, a lost overflow - which only a full look can answer. */
typedef enum os_moved { OS_QUIET = 0, OS_IN_PLACE = 1, OS_EVERYTHING = 2 } os_moved;
typedef void (*os_changed_fn)(void *context, size_t tree, const char *rel, size_t len);

static os_moved os_tree_read(os_tree *t, size_t tree, DWORD got, os_changed_fn fn, void *context) {
    if (!got) return OS_EVERYTHING;
    for (const uint8_t *at = (const uint8_t *)t->buffer;;) {
        const FILE_NOTIFY_INFORMATION *e = (const FILE_NOTIFY_INFORMATION *)at;
        if (e->Action != FILE_ACTION_MODIFIED) return OS_EVERYTHING;
        char rel[FX_VFS_PATH_MAX * 3];
        int n = WideCharToMultiByte(CP_UTF8, 0, e->FileName, (int)(e->FileNameLength / 2), rel, sizeof rel, NULL, NULL);
        for (int i = 0; i < n; i++)
            if (rel[i] == '\\') rel[i] = '/';
        if (n > 0 && fn) fn(context, tree, rel, (size_t)n);
        if (!e->NextEntryOffset) return OS_IN_PLACE;
        at += e->NextEntryOffset;
    }
}

static os_moved os_notify_drain(os_notify *n, os_changed_fn fn, void *context) {
    os_moved moved = OS_QUIET, seen;
    for (size_t i = 0; i < n->count; i++) {
        os_tree *t = n->trees[i];
        DWORD got = 0;
        if (!GetOverlappedResult(t->handle, &t->overlapped, &got, FALSE)) {
            /* Still waiting is quiet; anything else is worth a full look. */
            if (GetLastError() != ERROR_IO_INCOMPLETE) moved = OS_EVERYTHING;
            continue;
        }
        if ((seen = os_tree_read(t, i, got, fn, context)) > moved) moved = seen;
        ResetEvent(t->event);
        if (!os_tree_issue(t)) moved = OS_EVERYTHING;
    }
    return moved;
}

static void os_notify_close(os_notify *n) {
    for (size_t i = 0; i < n->count; i++) {
        os_tree *t = n->trees[i];
        DWORD got = 0;
        CancelIoEx(t->handle, &t->overlapped);
        GetOverlappedResult(t->handle, &t->overlapped, &got, TRUE);
        CloseHandle(t->event);
        CloseHandle(t->handle);
        free(t);
    }
    free(n->trees);
}
