// SPDX-License-Identifier: MIT OR Apache-2.0
<*
 Fluxion VFS for C3: one namespace over directories and packs, through the C
 core (../fluxion_vfs.h). Link the static library (`zig build native` ->
 fluxion_vfs_static, with fluxion_data_static and fluxion_jobs_static) or the
 shared one.

 ```c3
 import fluxion::foundation::vfs;

 vfs::Vfs files = vfs::create()!;
 defer files.destroy();
 files.mount_pack("", "assets.fxpk")!;   // what shipped
 files.mount_dir("", "patch")!;          // patched on top
 char[] bytes = files.read("ui/cursor.png")!;
 defer vfs::free(bytes);
 ```

 Handles are the C core's pointers; memory the core hands back is given back
 with `vfs::free`. Every fallible call returns an Optional whose excuse is the
 core's status: `vfs::NOT_FOUND`, `vfs::WRONG_KEY` and the rest.
*>
module fluxion::foundation::vfs;

// ------------------------------------------------------------------- C ABI

const uint ABI_VERSION = 2;
const usz PATH_MAX = 1024;
const char PACK_FORMAT_VERSION = 2;
const usz PACK_HEADER_SIZE = 48;
const usz PACK_FOOTER_SIZE = 88;
const uint PACK_CHUNK_LEN = 64 * 1024;
const char PACK_SEALED = 1;
const char PACK_HIDDEN = 2;
const char PACK_SIGNED = 4;
<* A read with no limit on its size. *>
const ulong NO_LIMIT = 0xFFFF_FFFF_FFFF_FFFF;

// The C enums, in their order.
enum Rules : CInt { PORTABLE, LAX }
enum How : CInt { AUTO, STORE, DEFLATE }
enum ChangeKind : CInt { ADDED, CHANGED, REMOVED }

typedef Vfs = void*;
typedef Stream = void*;
typedef Pack = void*;
typedef Builder = void*;
typedef Dir = void*;
typedef Watch = void*;
typedef Notify = void*;
typedef Listing = void*;
alias MountId = uint;

struct Stat
{
	ulong size;
	long mtime_ns;
	bool has_mtime;
}

struct Name
{
	char* bytes;
	usz len;
}

struct Names
{
	usz count;
	Name* names;
}

struct DirOptions
{
	bool writable;
	bool verify_case;
}

struct PackOptions
{
	bool skip_verify;
	char* key;
	char* signed_by;
}

struct PackEntry
{
	char* path;
	usz path_len;
	ulong offset, stored, size;
	uint chunks;
	CInt compression;
}

struct Item
{
	char* path;
	usz path_len;
	char* bytes;
	usz len;
	How how;
}

alias WriteFn = fn CInt(void* context, char* bytes, usz len);

struct BuilderOptions
{
	char* seal_key;
	char* salt;
	bool show_index;
	char* sign_seed;
	Pack from;
	WriteFn write;
	void* context;
}

struct Change
{
	char* path;
	usz len;
	ChangeKind kind;
}

alias StatFn = fn CInt(void* self, char* path, usz len, Stat* stat, bool* found);
alias ReadFn = fn CInt(void* self, char* path, usz len, ulong limit, char** bytes, usz* size);
alias ListFn = fn CInt(void* self, char* glob, usz len, Listing into);
alias OpenFn = fn CInt(void* self, char* path, usz len, Stream* stream);
alias PutFn = fn CInt(void* self, char* path, usz len, char* bytes, usz size);
alias RemoveFn = fn CInt(void* self, char* path, usz len);
alias DestroyFn = fn void(void* self);

<* A source of a program's own: functions over a pointer of its own. *>
struct SourceVtable
{
	StatFn stat;
	ReadFn read;
	ListFn list;
	OpenFn open;
	PutFn write;
	RemoveFn remove;
	DestroyFn destroy;
}

struct Source
{
	void* self;
	SourceVtable* vtable;
	bool writable;
}

extern fn uint fx_vfs_abi_version();
extern fn ZString fx_vfs_status_name(CInt status);
extern fn void fx_vfs_free(void* memory);
extern fn CInt fx_vfs_path_normalize(char* out, usz capacity, char* p, usz len, Rules rules, usz* written);
extern fn bool fx_vfs_path_is_normal(char* p, usz len, Rules rules);
extern fn CInt fx_vfs_listing_add(Listing into, char* name, usz len);
extern fn bool fx_vfs_glob_match(char* glob, usz glob_len, char* path, usz len);

extern fn CInt fx_vfs_stream_from_memory(char* bytes, usz len, Stream* out);
extern fn ulong fx_vfs_stream_size(Stream s);
extern fn CInt fx_vfs_stream_read(Stream s, char* into, usz capacity, usz* got);
extern fn CInt fx_vfs_stream_next(Stream s, char** piece, usz* len);
extern fn CInt fx_vfs_stream_read_all(Stream s, ulong limit, char** bytes, usz* len);
extern fn void fx_vfs_stream_close(Stream s);

extern fn CInt fx_vfs_create(Vfs* out);
extern fn void fx_vfs_destroy(Vfs v);
extern fn void fx_vfs_set_rules(Vfs v, Rules rules);
extern fn ulong fx_vfs_generation(Vfs v);
extern fn CInt fx_vfs_mount(Vfs v, char* prefix, usz prefix_len, Source* source, MountId* id);
extern fn CInt fx_vfs_mount_dir(Vfs v, char* prefix, usz prefix_len, char* path, usz path_len, DirOptions* o, MountId* id);
extern fn CInt fx_vfs_mount_pack(Vfs v, char* prefix, usz prefix_len, char* path, usz path_len, PackOptions* o, MountId* id);
extern fn CInt fx_vfs_mount_mapped_pack(Vfs v, char* prefix, usz prefix_len, char* path, usz path_len, PackOptions* o, MountId* id);
extern fn CInt fx_vfs_mount_pack_bytes(Vfs v, char* prefix, usz prefix_len, char* bytes, usz len, PackOptions* o, MountId* id);
extern fn void fx_vfs_unmount(Vfs v, MountId id);
extern fn CInt fx_vfs_locate(Vfs v, char* path, usz len, MountId* mount, Stat* stat, bool* found);
extern fn bool fx_vfs_exists(Vfs v, char* path, usz len);
extern fn CInt fx_vfs_read(Vfs v, char* path, usz len, ulong limit, char** bytes, usz* size);
extern fn CInt fx_vfs_read_into(Vfs v, char* path, usz len, char* buffer, usz capacity, usz* size);
extern fn CInt fx_vfs_open(Vfs v, char* path, usz len, Stream* stream);
extern fn CInt fx_vfs_list(Vfs v, char* glob, usz len, Names** names);
extern fn CInt fx_vfs_write(Vfs v, char* path, usz len, char* bytes, usz size);
extern fn CInt fx_vfs_remove(Vfs v, char* path, usz len);

extern fn CInt fx_vfs_dir_open(char* path, usz len, DirOptions* o, Dir* out);
extern fn void fx_vfs_dir_close(Dir d);
extern fn void fx_vfs_dir_source(Dir d, Source* source);

extern fn CInt fx_vfs_pack_check_header(char* header, char* flags);
extern fn CInt fx_vfs_pack_index_offset(char* footer, ulong pack_len, ulong* offset);
extern fn void fx_vfs_pack_write_header(char* header, char flags, char* salt16, char* key_check16);
extern fn ulong fx_vfs_pack_chunk_count(ulong size);
extern fn uint fx_vfs_pack_chunk_size(ulong size, ulong index);
extern fn CInt fx_vfs_pack_from_bytes(char* bytes, usz len, PackOptions* o, Pack* out);
extern fn CInt fx_vfs_pack_map(char* path, usz len, PackOptions* o, Pack* out);
extern fn CInt fx_vfs_pack_open(char* path, usz len, PackOptions* o, Pack* out);
extern fn void fx_vfs_pack_close(Pack p);
extern fn char fx_vfs_pack_flags(Pack p);
extern fn usz fx_vfs_pack_count(Pack p);
extern fn bool fx_vfs_pack_entry_at(Pack p, usz index, PackEntry* entry);
extern fn bool fx_vfs_pack_find(Pack p, char* path, usz len, usz* index);
extern fn bool fx_vfs_pack_slice(Pack p, char* path, usz len, char** bytes, usz* size);
extern fn void fx_vfs_pack_source(Pack p, Source* source);
extern fn void fx_vfs_public_key(char* public_key, char* seed);

extern fn CInt fx_vfs_builder_create(BuilderOptions* o, Builder* out);
extern fn CInt fx_vfs_builder_create_file(char* path, usz len, BuilderOptions* o, Builder* out);
extern fn CInt fx_vfs_builder_add(Builder b, char* path, usz path_len, char* bytes, usz len, How how);
extern fn CInt fx_vfs_builder_add_all(Builder b, Item* items, usz count, void* jobs);
extern fn CInt fx_vfs_builder_remove(Builder b, char* path, usz path_len);
extern fn CInt fx_vfs_builder_finish(Builder b);
extern fn CInt fx_vfs_builder_take(Builder b, char** bytes, usz* len);
extern fn void fx_vfs_builder_destroy(Builder b);

extern fn CInt fx_vfs_watch_create(Watch* out);
extern fn void fx_vfs_watch_destroy(Watch w);
extern fn CInt fx_vfs_watch_add(Watch w, char* path, usz len);
extern fn CInt fx_vfs_watch_add_glob(Watch w, char* glob, usz len);
extern fn void fx_vfs_watch_forget(Watch w, char* path, usz len);
extern fn void fx_vfs_watch_set_settle(Watch w, long nanoseconds);
extern fn void fx_vfs_watch_use_notify(Watch w, Notify n);
extern fn usz fx_vfs_watch_count(Watch w);
extern fn CInt fx_vfs_watch_poll(Watch w, Vfs files, Change** changes, usz* count);
extern fn bool fx_vfs_notify_supported();
extern fn CInt fx_vfs_notify_create(Notify* out);
extern fn void fx_vfs_notify_destroy(Notify n);
extern fn CInt fx_vfs_notify_add(Notify n, char* path, usz len);
extern fn bool fx_vfs_notify_drain(Notify n);

// ------------------------------------------------------------------ status

excuse
{
	PATH_TOO_LONG,
	EMPTY_PATH,
	ESCAPES_ROOT,
	NOT_UTF8,
	NOT_PORTABLE,
	UNSUPPORTED_PACK,
	CORRUPT,
	NOT_FOUND,
	READ_ONLY,
	TOO_LARGE,
	KEY_NEEDED,
	WRONG_KEY,
	NOT_SIGNED,
	OUT_OF_MEMORY,
	IO_ERROR,
	ACCESS_DENIED,
	UNSUPPORTED,
	DUPLICATE_PATH,
	INVALID_ARGUMENT,
	ABI_MISMATCH,
}

<* The excuse for a non-zero fx_vfs_status, in the header's order. *>
fn fault status_fault(CInt status)
{
	fault[*] by_status = {
		INVALID_ARGUMENT, PATH_TOO_LONG, EMPTY_PATH, ESCAPES_ROOT, NOT_UTF8, NOT_PORTABLE, UNSUPPORTED_PACK,
		CORRUPT, NOT_FOUND, READ_ONLY, TOO_LARGE, KEY_NEEDED, WRONG_KEY, NOT_SIGNED, OUT_OF_MEMORY,
		IO_ERROR, ACCESS_DENIED, UNSUPPORTED, DUPLICATE_PATH, INVALID_ARGUMENT,
	};
	return status > 0 && status < by_status.len ? by_status[status] : INVALID_ARGUMENT;
}

macro void? check(CInt status) @local
{
	if (status != 0) return status_fault(status)~;
}

fn ZString status_name(CInt status) => fx_vfs_status_name(status);
fn uint abi_version() => fx_vfs_abi_version();
<* Gives back memory the core handed out: a file read whole, a listing, a pack. *>
fn void free(void* memory) => fx_vfs_free(memory);

// ------------------------------------------------------------------- paths

<* Normalize `p` into `buf`; the result borrows `buf`. *>
fn String? normalize(char[] buf, String p, Rules rules = PORTABLE)
{
	usz written;
	check(fx_vfs_path_normalize(buf.ptr, buf.len, p.ptr, p.len, rules, &written))!;
	return (String)buf[:written];
}

fn bool is_normal(String p, Rules rules = PORTABLE) => fx_vfs_path_is_normal(p.ptr, p.len, rules);
fn bool glob_match(String glob, String path) => fx_vfs_glob_match(glob.ptr, glob.len, path.ptr, path.len);
fn void? Listing.add(self, String name) => check(fx_vfs_listing_add(self, name.ptr, name.len));

// ------------------------------------------------------------------ the table

<* A mount table. *>
fn Vfs? create()
{
	if (fx_vfs_abi_version() != ABI_VERSION) return ABI_MISMATCH~;
	Vfs v;
	check(fx_vfs_create(&v))!;
	return v;
}

fn void Vfs.destroy(self) => fx_vfs_destroy(self);
fn void Vfs.set_rules(self, Rules rules) => fx_vfs_set_rules(self, rules);
fn ulong Vfs.generation(self) => fx_vfs_generation(self);

<* Puts `source` at `prefix`, on top of every mount before it. *>
fn MountId? Vfs.mount(self, String prefix, Source* source)
{
	MountId id;
	check(fx_vfs_mount(self, prefix.ptr, prefix.len, source, &id))!;
	return id;
}

fn MountId? Vfs.mount_dir(self, String prefix, String path, DirOptions options = {})
{
	MountId id;
	check(fx_vfs_mount_dir(self, prefix.ptr, prefix.len, path.ptr, path.len, &options, &id))!;
	return id;
}

fn MountId? Vfs.mount_pack(self, String prefix, String path, PackOptions options = {}, bool mapped = false)
{
	MountId id;
	check(mapped ? fx_vfs_mount_mapped_pack(self, prefix.ptr, prefix.len, path.ptr, path.len, &options, &id)
	             : fx_vfs_mount_pack(self, prefix.ptr, prefix.len, path.ptr, path.len, &options, &id))!;
	return id;
}

<* A pack already in memory, which must outlive the mount. *>
fn MountId? Vfs.mount_pack_bytes(self, String prefix, char[] bytes, PackOptions options = {})
{
	MountId id;
	check(fx_vfs_mount_pack_bytes(self, prefix.ptr, prefix.len, bytes.ptr, bytes.len, &options, &id))!;
	return id;
}

fn void Vfs.unmount(self, MountId id) => fx_vfs_unmount(self, id);
fn bool Vfs.exists(self, String path) => fx_vfs_exists(self, path.ptr, path.len);

<* Which mount answers for `path`, and what it says; NOT_FOUND if none. *>
fn Stat? Vfs.stat(self, String path, MountId* mount = null)
{
	MountId m;
	Stat s;
	bool found;
	check(fx_vfs_locate(self, path.ptr, path.len, &m, &s, &found))!;
	if (!found) return NOT_FOUND~;
	if (mount) *mount = m;
	return s;
}

<* The whole file (`vfs::free`). *>
fn char[]? Vfs.read(self, String path, ulong limit = NO_LIMIT)
{
	char* bytes;
	usz size;
	check(fx_vfs_read(self, path.ptr, path.len, limit, &bytes, &size))!;
	return bytes[:size];
}

<* The whole file into `buffer`: TOO_LARGE when it does not fit. *>
fn char[]? Vfs.read_into(self, String path, char[] buffer)
{
	usz size;
	check(fx_vfs_read_into(self, path.ptr, path.len, buffer.ptr, buffer.len, &size))!;
	return buffer[:size];
}

fn Stream? Vfs.open(self, String path)
{
	Stream s;
	check(fx_vfs_open(self, path.ptr, path.len, &s))!;
	return s;
}

<* Every path that matches `glob`, sorted, in one block (`vfs::free`). *>
fn Names*? Vfs.list(self, String glob = "")
{
	Names* names;
	check(fx_vfs_list(self, glob.ptr, glob.len, &names))!;
	return names;
}

fn void? Vfs.write(self, String path, char[] bytes) => check(fx_vfs_write(self, path.ptr, path.len, bytes.ptr, bytes.len));
fn void? Vfs.remove(self, String path) => check(fx_vfs_remove(self, path.ptr, path.len));

fn usz Names.len(&self) @operator(len) => self.count;
fn String Names.get(&self, usz i) @operator([]) => (String)self.names[i].bytes[:self.names[i].len];

// ------------------------------------------------------------------ streams

<* A stream over bytes that outlive it. *>
fn Stream? stream_from(char[] bytes)
{
	Stream s;
	check(fx_vfs_stream_from_memory(bytes.ptr, bytes.len, &s))!;
	return s;
}

fn ulong Stream.size(self) => fx_vfs_stream_size(self);

<* Up to `into.len` bytes; empty at the end. *>
fn char[]? Stream.read(self, char[] into)
{
	usz got;
	check(fx_vfs_stream_read(self, into.ptr, into.len, &got))!;
	return into[:got];
}

<* The next piece as the stream holds it, borrowed until the next call; empty at the end. *>
fn char[]? Stream.next(self)
{
	char* piece;
	usz len;
	check(fx_vfs_stream_next(self, &piece, &len))!;
	return piece[:len];
}

<* Everything that is left (`vfs::free`). *>
fn char[]? Stream.read_all(self, ulong limit = NO_LIMIT)
{
	char* bytes;
	usz len;
	check(fx_vfs_stream_read_all(self, limit, &bytes, &len))!;
	return bytes[:len];
}

fn void Stream.close(self) => fx_vfs_stream_close(self);

// ------------------------------------------------------------------ directories

fn Dir? open_dir(String path, DirOptions options = {})
{
	Dir d;
	check(fx_vfs_dir_open(path.ptr, path.len, &options, &d))!;
	return d;
}

fn void Dir.close(self) => fx_vfs_dir_close(self);

fn Source Dir.source(self)
{
	Source s;
	fx_vfs_dir_source(self, &s);
	return s;
}

// ------------------------------------------------------------------- packs

<* The flags of a pack whose header this is. *>
fn char? check_header(char[] header)
{
	if (header.len < PACK_HEADER_SIZE) return UNSUPPORTED_PACK~;
	char flags;
	check(fx_vfs_pack_check_header(header.ptr, &flags))!;
	return flags;
}

<* Where the index of a pack of `pack_len` bytes starts, from its footer. *>
fn ulong? index_offset(char[] footer, ulong pack_len)
{
	if (footer.len < PACK_FOOTER_SIZE) return CORRUPT~;
	ulong at;
	check(fx_vfs_pack_index_offset(footer.ptr, pack_len, &at))!;
	return at;
}

<*
 @require header.len >= PACK_HEADER_SIZE
*>
fn void write_header(char[] header, char flags) => fx_vfs_pack_write_header(header.ptr, flags, null, null);
fn ulong chunk_count(ulong size) => fx_vfs_pack_chunk_count(size);
fn uint chunk_size(ulong size, ulong index) => fx_vfs_pack_chunk_size(size, index);

<* A pack file kept open, or mapped; or one already in memory, which must outlive it. *>
fn Pack? open_pack(String path, PackOptions options = {}, bool mapped = false)
{
	Pack p;
	check(mapped ? fx_vfs_pack_map(path.ptr, path.len, &options, &p) : fx_vfs_pack_open(path.ptr, path.len, &options, &p))!;
	return p;
}

fn Pack? pack_from(char[] bytes, PackOptions options = {})
{
	Pack p;
	check(fx_vfs_pack_from_bytes(bytes.ptr, bytes.len, &options, &p))!;
	return p;
}

fn void Pack.close(self) => fx_vfs_pack_close(self);
fn char Pack.flags(self) => fx_vfs_pack_flags(self);
fn usz Pack.len(self) @operator(len) => fx_vfs_pack_count(self);

fn PackEntry Pack.get(self, usz index) @operator([])
{
	PackEntry e;
	fx_vfs_pack_entry_at(self, index, &e);
	return e;
}

fn usz? Pack.find(self, String path)
{
	usz index;
	if (!fx_vfs_pack_find(self, path.ptr, path.len, &index)) return NOT_FOUND~;
	return index;
}

<* An unsealed, stored entry of a pack in memory, as a slice of it; unchecked. *>
fn char[]? Pack.slice(self, String path)
{
	char* bytes;
	usz size;
	if (!fx_vfs_pack_slice(self, path.ptr, path.len, &bytes, &size)) return NOT_FOUND~;
	return bytes[:size];
}

fn Source Pack.source(self)
{
	Source s;
	fx_vfs_pack_source(self, &s);
	return s;
}

fn String PackEntry.name(&self) => (String)self.path[:self.path_len];

fn char[32] public_key(char[32] seed)
{
	char[32] key;
	fx_vfs_public_key(&key, &seed);
	return key;
}

// ------------------------------------------------------------------ building

<* A pack built into memory (`take`), or into the file at `path`. *>
fn Builder? build(BuilderOptions options = {}, String path = "")
{
	Builder b;
	check(path.len ? fx_vfs_builder_create_file(path.ptr, path.len, &options, &b) : fx_vfs_builder_create(&options, &b))!;
	return b;
}

fn void? Builder.add(self, String path, char[] bytes, How how = AUTO)
	=> check(fx_vfs_builder_add(self, path.ptr, path.len, bytes.ptr, bytes.len, how));
<* Many at once, deflated and sealed on `jobs`' workers (a fluxion jobs scheduler's core, or null). *>
fn void? Builder.add_all(self, Item[] items, void* jobs = null) => check(fx_vfs_builder_add_all(self, items.ptr, items.len, jobs));
fn void? Builder.remove(self, String path) => check(fx_vfs_builder_remove(self, path.ptr, path.len));
fn void? Builder.finish(self) => check(fx_vfs_builder_finish(self));

<* The pack a builder into memory made (`vfs::free`). *>
fn char[]? Builder.take(self)
{
	char* bytes;
	usz len;
	check(fx_vfs_builder_take(self, &bytes, &len))!;
	return bytes[:len];
}

fn void Builder.destroy(self) => fx_vfs_builder_destroy(self);

// ------------------------------------------------------------------ watching

fn Watch? watch()
{
	Watch w;
	check(fx_vfs_watch_create(&w))!;
	return w;
}

fn void Watch.destroy(self) => fx_vfs_watch_destroy(self);
fn void? Watch.add(self, String path) => check(fx_vfs_watch_add(self, path.ptr, path.len));
fn void? Watch.add_glob(self, String glob) => check(fx_vfs_watch_add_glob(self, glob.ptr, glob.len));
fn void Watch.forget(self, String path) => fx_vfs_watch_forget(self, path.ptr, path.len);
fn void Watch.set_settle(self, long nanoseconds) => fx_vfs_watch_set_settle(self, nanoseconds);
fn void Watch.use_notify(self, Notify n) => fx_vfs_watch_use_notify(self, n);
fn usz Watch.count(self) => fx_vfs_watch_count(self);

<* What changed since the last poll, borrowed until the next one. *>
fn Change[]? Watch.poll(self, Vfs files)
{
	Change* changes;
	usz count;
	check(fx_vfs_watch_poll(self, files, &changes, &count))!;
	return changes[:count];
}

fn String Change.name(&self) => (String)self.path[:self.len];

fn bool notify_supported() => fx_vfs_notify_supported();

fn Notify? notify()
{
	Notify n;
	check(fx_vfs_notify_create(&n))!;
	return n;
}

fn void Notify.destroy(self) => fx_vfs_notify_destroy(self);
fn void? Notify.add(self, String path) => check(fx_vfs_notify_add(self, path.ptr, path.len));
fn bool Notify.drain(self) => fx_vfs_notify_drain(self);
