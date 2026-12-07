// SPDX-License-Identifier: BSD-2-Clause
using System.Runtime.InteropServices;

namespace Fluxion.Vfs;

/// <summary>fx_vfs_status, without OK.</summary>
public enum VfsStatus
{
    PathTooLong = 1,
    EmptyPath = 2,
    EscapesRoot = 3,
    NotUtf8 = 4,
    NotPortable = 5,
    UnsupportedPack = 6,
    Corrupt = 7,
}

/// <summary>How strict to be about names that only work on some platforms.</summary>
public enum PathRules
{
    /// <summary>Refuse what Windows would refuse or mangle, everywhere.</summary>
    Portable = 0,
    /// <summary>Refuse only a NUL byte and bytes that are not UTF-8.</summary>
    Lax = 1,
}

/// <summary>What the C core said when it refused.</summary>
public sealed class VfsException(VfsStatus status) : Exception(Describe(status))
{
    public VfsStatus Status { get; } = status;

    private static unsafe string Describe(VfsStatus status) =>
        Marshal.PtrToStringUTF8((nint)Native.fx_vfs_status_name((int)status)) ?? status.ToString();
}

/// <summary>Virtual paths: one spelling for each, the same in every language.</summary>
public static unsafe class VirtualPath
{
    public const int MaxLength = 1024;

    public static uint AbiVersion => Native.fx_vfs_abi_version();

    /// <summary>Normalize UTF-8 <paramref name="path"/> into <paramref name="output"/>; the bytes written.</summary>
    public static int Normalize(ReadOnlySpan<byte> path, Span<byte> output, PathRules rules = PathRules.Portable)
    {
        nuint written;
        int status;
        fixed (byte* p = path)
        fixed (byte* o = output)
            status = Native.fx_vfs_path_normalize(o, (nuint)output.Length, p, (nuint)path.Length, (int)rules, &written);
        if (status != 0) throw new VfsException((VfsStatus)status);
        return (int)written;
    }

    /// <summary>The normalized spelling of <paramref name="path"/>.</summary>
    public static string Normalize(string path, PathRules rules = PathRules.Portable)
    {
        int max = System.Text.Encoding.UTF8.GetMaxByteCount(path.Length);
        Span<byte> input = max <= 2048 ? stackalloc byte[max] : new byte[max];
        int length = System.Text.Encoding.UTF8.GetBytes(path, input);
        Span<byte> output = stackalloc byte[MaxLength];
        int written = Normalize(input[..length], output, rules);
        return System.Text.Encoding.UTF8.GetString(output[..written]);
    }

    public static bool IsNormal(ReadOnlySpan<byte> path, PathRules rules = PathRules.Portable)
    {
        fixed (byte* p = path) return Native.fx_vfs_path_is_normal(p, (nuint)path.Length, (int)rules);
    }
}

/// <summary>A pack file's fixed framing.</summary>
public static unsafe class PackFormat
{
    public const byte FormatVersion = 2;
    public const int HeaderSize = 48;
    public const int FooterSize = 88;
    public const int ChunkLength = 64 * 1024;

    [Flags]
    public enum PackFlags : byte { None = 0, Sealed = 1, Hidden = 2, Signed = 4 }

    public static PackFlags CheckHeader(ReadOnlySpan<byte> header)
    {
        if (header.Length < HeaderSize) throw new VfsException(VfsStatus.UnsupportedPack);
        byte flags;
        int status;
        fixed (byte* h = header) status = Native.fx_vfs_pack_check_header(h, &flags);
        if (status != 0) throw new VfsException((VfsStatus)status);
        return (PackFlags)flags;
    }

    public static ulong IndexOffset(ReadOnlySpan<byte> footer, ulong packLength)
    {
        if (footer.Length < FooterSize) throw new VfsException(VfsStatus.Corrupt);
        ulong at;
        int status;
        fixed (byte* f = footer) status = Native.fx_vfs_pack_index_offset(f, packLength, &at);
        if (status != 0) throw new VfsException((VfsStatus)status);
        return at;
    }

    public static void WriteHeader(Span<byte> header, PackFlags flags)
    {
        if (header.Length < HeaderSize) throw new ArgumentException("too short", nameof(header));
        fixed (byte* h = header) Native.fx_vfs_pack_write_header(h, (byte)flags, null, null);
    }

    public static ulong ChunkCount(ulong size) => Native.fx_vfs_pack_chunk_count(size);
    public static uint ChunkSize(ulong size, ulong index) => Native.fx_vfs_pack_chunk_size(size, index);
}
