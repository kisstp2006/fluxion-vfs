// SPDX-License-Identifier: BSD-2-Clause
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace Fluxion.Vfs;

/// <summary>Code/Foundation/FileSystem/fluxion_vfs.h, one for one.</summary>
internal static unsafe partial class Native
{
    private const string Lib = "fluxion_vfs";

    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial uint fx_vfs_abi_version();
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial byte* fx_vfs_status_name(int status);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_path_normalize(byte* output, nuint capacity, byte* path, nuint length, int rules, nuint* written);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])][return: MarshalAs(UnmanagedType.U1)] internal static partial bool fx_vfs_path_is_normal(byte* path, nuint length, int rules);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_pack_check_header(byte* header, byte* flags);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial int fx_vfs_pack_index_offset(byte* footer, ulong packLength, ulong* offset);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial void fx_vfs_pack_write_header(byte* header, byte flags, byte* salt16, byte* keyCheck16);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial ulong fx_vfs_pack_chunk_count(ulong size);
    [LibraryImport(Lib)][UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])] internal static partial uint fx_vfs_pack_chunk_size(ulong size, ulong index);
}
