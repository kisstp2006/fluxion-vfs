// SPDX-License-Identifier: MIT OR Apache-2.0
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace Fluxion.Vfs;

/// <summary>Code/Foundation/FileSystem/fluxion_vfs.h, one for one. A C bool is a byte here.</summary>
internal static unsafe partial class Native
{
    private const string Lib = "fluxion_vfs";
    internal const uint AbiVersion = 2;

    [StructLayout(LayoutKind.Sequential)] internal struct Stat { internal ulong Size; internal long MtimeNs; internal byte HasMtime; }
    [StructLayout(LayoutKind.Sequential)] internal struct Name { internal byte* Bytes; internal nuint Length; }
    [StructLayout(LayoutKind.Sequential)] internal struct Names { internal nuint Count; internal Name* Items; }
    [StructLayout(LayoutKind.Sequential)] internal struct DirOptions { internal byte Writable, VerifyCase; }
    [StructLayout(LayoutKind.Sequential)] internal struct PackOptions { internal byte SkipVerify; internal byte* Key, SignedBy; }
    [StructLayout(LayoutKind.Sequential)] internal struct Change { internal byte* Path; internal nuint Length; internal int Kind; }
    [StructLayout(LayoutKind.Sequential)] internal struct Source { internal void* Self, Vtable; internal byte Writable; }

    [StructLayout(LayoutKind.Sequential)]
    internal struct PackEntry
    {
        internal byte* Path;
        internal nuint PathLength;
        internal ulong Offset, Stored, Size;
        internal uint Chunks;
        internal int Compression;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct BuilderOptions
    {
        internal byte* SealKey, Salt;
        internal byte ShowIndex;
        internal byte* SignSeed;
        internal void* From, Write, Context;
    }

    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial uint fx_vfs_abi_version();
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial byte* fx_vfs_status_name(int status);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial void fx_vfs_free(void* memory);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_path_normalize(byte* output, nuint capacity, byte* path, nuint length, int rules, nuint* written);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial byte fx_vfs_path_is_normal(byte* path, nuint length, int rules);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial byte fx_vfs_glob_match(byte* glob, nuint globLength, byte* path, nuint length);

    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_stream_from_memory(byte* bytes, nuint length, void** stream);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial ulong fx_vfs_stream_size(void* stream);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_stream_read(void* stream, byte* into, nuint capacity, nuint* got);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_stream_next(void* stream, byte** piece, nuint* length);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial void fx_vfs_stream_close(void* stream);

    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_create(void** vfs);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial void fx_vfs_destroy(void* vfs);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial void fx_vfs_set_rules(void* vfs, int rules);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial ulong fx_vfs_generation(void* vfs);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_mount(void* vfs, byte* prefix, nuint prefixLength, Source* source, uint* id);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_mount_dir(void* vfs, byte* prefix, nuint prefixLength, byte* path, nuint length, DirOptions* options, uint* id);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_mount_pack(void* vfs, byte* prefix, nuint prefixLength, byte* path, nuint length, PackOptions* options, uint* id);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_mount_mapped_pack(void* vfs, byte* prefix, nuint prefixLength, byte* path, nuint length, PackOptions* options, uint* id);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial void fx_vfs_unmount(void* vfs, uint id);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_locate(void* vfs, byte* path, nuint length, uint* mount, Stat* stat, byte* found);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial byte fx_vfs_exists(void* vfs, byte* path, nuint length);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_read(void* vfs, byte* path, nuint length, ulong limit, byte** bytes, nuint* size);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_read_into(void* vfs, byte* path, nuint length, byte* buffer, nuint capacity, nuint* size);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_open(void* vfs, byte* path, nuint length, void** stream);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_list(void* vfs, byte* glob, nuint length, Names** names);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_write(void* vfs, byte* path, nuint length, byte* bytes, nuint size);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_remove(void* vfs, byte* path, nuint length);

    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_pack_check_header(byte* header, byte* flags);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_pack_index_offset(byte* footer, ulong packLength, ulong* offset);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial void fx_vfs_pack_write_header(byte* header, byte flags, byte* salt16, byte* keyCheck16);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial ulong fx_vfs_pack_chunk_count(ulong size);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial uint fx_vfs_pack_chunk_size(ulong size, ulong index);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_pack_from_bytes(byte* bytes, nuint length, PackOptions* options, void** pack);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_pack_map(byte* path, nuint length, PackOptions* options, void** pack);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_pack_open(byte* path, nuint length, PackOptions* options, void** pack);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial void fx_vfs_pack_close(void* pack);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial byte fx_vfs_pack_flags(void* pack);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial nuint fx_vfs_pack_count(void* pack);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial byte fx_vfs_pack_entry_at(void* pack, nuint index, PackEntry* entry);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial byte fx_vfs_pack_find(void* pack, byte* path, nuint length, nuint* index);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial byte fx_vfs_pack_slice(void* pack, byte* path, nuint length, byte** bytes, nuint* size);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial void fx_vfs_pack_source(void* pack, Source* source);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial void fx_vfs_public_key(byte* publicKey, byte* seed);

    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_builder_create(BuilderOptions* options, void** builder);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_builder_create_file(byte* path, nuint length, BuilderOptions* options, void** builder);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_builder_add(void* builder, byte* path, nuint pathLength, byte* bytes, nuint length, int how);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_builder_remove(void* builder, byte* path, nuint pathLength);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_builder_finish(void* builder);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_builder_take(void* builder, byte** bytes, nuint* length);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial void fx_vfs_builder_destroy(void* builder);

    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_watch_create(void** watch);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial void fx_vfs_watch_destroy(void* watch);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_watch_add(void* watch, byte* path, nuint length);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_watch_add_glob(void* watch, byte* glob, nuint length);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial void fx_vfs_watch_forget(void* watch, byte* path, nuint length);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial void fx_vfs_watch_set_settle(void* watch, long nanoseconds);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial void fx_vfs_watch_use_notify(void* watch, void* notify);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial nuint fx_vfs_watch_count(void* watch);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_watch_poll(void* watch, void* vfs, Change** changes, nuint* count);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial byte fx_vfs_notify_supported();
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_notify_create(void** notify);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial void fx_vfs_notify_destroy(void* notify);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_notify_add(void* notify, byte* path, nuint length);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial byte fx_vfs_notify_drain(void* notify);
}
