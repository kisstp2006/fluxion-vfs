// SPDX-License-Identifier: BSD-2-Clause
<*
 Fluxion VFS for C3: virtual paths and a pack's framing, through the C core
 (../fluxion_vfs.h). Link the static library (`zig build native` ->
 fluxion_vfs_static) or the shared one.

 ```c3
 import fluxion::foundation::vfs;

 char[vfs::PATH_MAX] buf;
 String p = vfs::normalize(&buf, "textures//ui/../ui/cursor.png")!; // "textures/ui/cursor.png"
 ```
*>
module fluxion::foundation::vfs;

// ------------------------------------------------------------------- C ABI

const uint ABI_VERSION = 1;
const usz PATH_MAX = 1024;
const char PACK_FORMAT_VERSION = 2;
const usz PACK_HEADER_SIZE = 48;
const usz PACK_FOOTER_SIZE = 88;
const uint PACK_CHUNK_LEN = 64 * 1024;
const char PACK_SEALED = 1;
const char PACK_HIDDEN = 2;
const char PACK_SIGNED = 4;

// fx_vfs_rules
const CInt PORTABLE = 0;
const CInt LAX = 1;

extern fn uint fx_vfs_abi_version();
extern fn ZString fx_vfs_status_name(CInt status);
extern fn CInt fx_vfs_path_normalize(char* out, usz capacity, char* p, usz len, CInt rules, usz* written);
extern fn bool fx_vfs_path_is_normal(char* p, usz len, CInt rules);
extern fn CInt fx_vfs_pack_check_header(char* header, char* flags);
extern fn CInt fx_vfs_pack_index_offset(char* footer, ulong pack_len, ulong* offset);
extern fn void fx_vfs_pack_write_header(char* header, char flags, char* salt16, char* key_check16);
extern fn ulong fx_vfs_pack_chunk_count(ulong size);
extern fn uint fx_vfs_pack_chunk_size(ulong size, ulong index);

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
}

<*
 The excuse for a non-zero fx_vfs_status.
*>
fn fault status_fault(CInt status)
{
	switch (status)
	{
		case 2: return EMPTY_PATH;
		case 3: return ESCAPES_ROOT;
		case 4: return NOT_UTF8;
		case 5: return NOT_PORTABLE;
		case 6: return UNSUPPORTED_PACK;
		case 7: return CORRUPT;
		default: return PATH_TOO_LONG;
	}
}

fn ZString status_name(CInt status) => fx_vfs_status_name(status);

// ------------------------------------------------------------------- paths

<*
 Normalize `p` into `buf`; the result borrows `buf`.
*>
fn String? normalize(char[] buf, String p, CInt rules = PORTABLE)
{
	usz written;
	CInt st = fx_vfs_path_normalize(buf.ptr, buf.len, p.ptr, p.len, rules, &written);
	if (st != 0) return status_fault(st)~;
	return (String)buf[:written];
}

fn bool is_normal(String p, CInt rules = PORTABLE) => fx_vfs_path_is_normal(p.ptr, p.len, rules);

// ------------------------------------------------------------------- packs

<*
 The flags of a pack whose header this is.
*>
fn char? check_header(char[] header)
{
	if (header.len < PACK_HEADER_SIZE) return UNSUPPORTED_PACK~;
	char flags;
	CInt st = fx_vfs_pack_check_header(header.ptr, &flags);
	if (st != 0) return status_fault(st)~;
	return flags;
}

<*
 Where the index of a pack of `pack_len` bytes starts, from its footer.
*>
fn ulong? index_offset(char[] footer, ulong pack_len)
{
	if (footer.len < PACK_FOOTER_SIZE) return CORRUPT~;
	ulong at;
	CInt st = fx_vfs_pack_index_offset(footer.ptr, pack_len, &at);
	if (st != 0) return status_fault(st)~;
	return at;
}

<*
 @require header.len >= PACK_HEADER_SIZE
*>
fn void write_header(char[] header, char flags)
{
	fx_vfs_pack_write_header(header.ptr, flags, null, null);
}

fn ulong chunk_count(ulong size) => fx_vfs_pack_chunk_count(size);
fn uint chunk_size(ulong size, ulong index) => fx_vfs_pack_chunk_size(size, index);
