// SPDX-License-Identifier: MIT OR Apache-2.0
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;

namespace Fluxion.Vfs;

/// <summary>fx_vfs_status, without OK.</summary>
public enum VfsStatus
{
    PathTooLong = 1, EmptyPath, EscapesRoot, NotUtf8, NotPortable, UnsupportedPack, Corrupt, NotFound, ReadOnly, TooLarge,
    KeyNeeded, WrongKey, NotSigned, OutOfMemory, IoError, AccessDenied, Unsupported, DuplicatePath, InvalidArgument,
}

/// <summary>How strict to be about names that only work on some platforms.</summary>
public enum PathRules
{
    /// <summary>Refuse what Windows would refuse or mangle, everywhere.</summary>
    Portable,
    /// <summary>Refuse only a NUL byte and bytes that are not UTF-8.</summary>
    Lax,
}

/// <summary>How an entry goes into a pack.</summary>
public enum PackHow
{
    /// <summary>Deflated, and kept only if that saved at least a sixteenth.</summary>
    Auto,
    /// <summary>As it is: for what is compressed already.</summary>
    Store,
    /// <summary>Deflated, whatever it saves.</summary>
    Deflate,
}

public enum ChangeKind { Added, Changed, Removed }

/// <summary>What a mount says about a path. A pack has no modification time.</summary>
public readonly record struct FileStat(ulong Size, DateTimeOffset? Modified);
public readonly record struct Change(string Path, ChangeKind Kind);
public readonly record struct PackEntry(string Path, ulong Offset, ulong Stored, ulong Size, uint Chunks, bool Deflated);

/// <summary>What the C core said when it refused.</summary>
public sealed class VfsException(VfsStatus status) : Exception(Describe(status))
{
    public VfsStatus Status { get; } = status;

    private static unsafe string Describe(VfsStatus status) =>
        Marshal.PtrToStringUTF8((nint)Native.fx_vfs_status_name((int)status)) ?? status.ToString();

    internal static void Check(int status)
    {
        if (status != 0) throw new VfsException((VfsStatus)status);
    }
}

/// <summary>A path or a glob as the C core takes it: UTF-8, on the stack when it fits.</summary>
[InlineArray(512)]
internal struct Utf8Buffer
{
    private byte first;

    internal static ReadOnlySpan<byte> Of(string text, ref Utf8Buffer buffer) =>
        Encoding.UTF8.TryGetBytes(text, buffer, out int n) ? ((Span<byte>)buffer)[..n] : Encoding.UTF8.GetBytes(text);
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
        fixed (byte* p = path)
        fixed (byte* o = output)
            VfsException.Check(Native.fx_vfs_path_normalize(o, (nuint)output.Length, p, (nuint)path.Length, (int)rules, &written));
        return (int)written;
    }

    /// <summary>The normalized spelling of <paramref name="path"/>.</summary>
    public static string Normalize(string path, PathRules rules = PathRules.Portable)
    {
        Utf8Buffer b = default;
        Span<byte> output = stackalloc byte[MaxLength];
        return Encoding.UTF8.GetString(output[..Normalize(Utf8Buffer.Of(path, ref b), output, rules)]);
    }

    public static bool IsNormal(ReadOnlySpan<byte> path, PathRules rules = PathRules.Portable)
    {
        fixed (byte* p = path) return Native.fx_vfs_path_is_normal(p, (nuint)path.Length, (int)rules) != 0;
    }

    /// <summary>Does <paramref name="path"/> match <paramref name="glob"/> as listings match it.</summary>
    public static bool GlobMatch(string glob, string path)
    {
        Utf8Buffer gb = default, pb = default;
        ReadOnlySpan<byte> g = Utf8Buffer.Of(glob, ref gb), p = Utf8Buffer.Of(path, ref pb);
        fixed (byte* gp = g)
        fixed (byte* pp = p)
            return Native.fx_vfs_glob_match(gp, (nuint)g.Length, pp, (nuint)p.Length) != 0;
    }
}

/// <summary>An object the C core made, given back once.</summary>
public abstract unsafe class NativeObject : IDisposable
{
    internal void* Handle;

    protected abstract void Release(void* handle);

    public void Dispose()
    {
        if (Handle != null) Release(Handle);
        Handle = null;
        GC.SuppressFinalize(this);
    }

    ~NativeObject() => Dispose();

    internal void* Live => Handle != null ? Handle : throw new ObjectDisposedException(GetType().Name);
}

/// <summary>
/// One namespace over directories and packs: the last mount wins. Paths are
/// normalized on the way in.
/// </summary>
public sealed unsafe class VirtualFileSystem : NativeObject
{
    public VirtualFileSystem()
    {
        if (Native.fx_vfs_abi_version() != Native.AbiVersion) throw new VfsException(VfsStatus.Unsupported);
        void* v;
        VfsException.Check(Native.fx_vfs_create(&v));
        Handle = v;
    }

    protected override void Release(void* handle) => Native.fx_vfs_destroy(handle);

    public PathRules Rules { set => Native.fx_vfs_set_rules(Live, (int)value); }
    /// <summary>Counts every mount and unmount.</summary>
    public ulong Generation => Native.fx_vfs_generation(Live);

    public uint MountDirectory(string prefix, string directory, bool writable = false, bool verifyCase = false)
    {
        Utf8Buffer a = default, b = default;
        ReadOnlySpan<byte> x = Utf8Buffer.Of(prefix, ref a), d = Utf8Buffer.Of(directory, ref b);
        var o = new Native.DirOptions { Writable = writable ? (byte)1 : (byte)0, VerifyCase = verifyCase ? (byte)1 : (byte)0 };
        uint id;
        fixed (byte* xp = x)
        fixed (byte* dp = d)
            VfsException.Check(Native.fx_vfs_mount_dir(Live, xp, (nuint)x.Length, dp, (nuint)d.Length, &o, &id));
        return id;
    }

    /// <summary>A pack file, read as it is asked for, or mapped into memory.</summary>
    public uint MountPack(string prefix, string file, PackOptions? options = null, bool mapped = false)
    {
        Utf8Buffer a = default, b = default;
        ReadOnlySpan<byte> x = Utf8Buffer.Of(prefix, ref a), f = Utf8Buffer.Of(file, ref b);
        uint id;
        fixed (byte* xp = x)
        fixed (byte* fp = f)
        fixed (byte* key = options?.Key)
        fixed (byte* signer = options?.SignedBy)
        {
            var o = PackOptions.ToNative(options, key, signer);
            VfsException.Check(mapped ? Native.fx_vfs_mount_mapped_pack(Live, xp, (nuint)x.Length, fp, (nuint)f.Length, &o, &id)
                                      : Native.fx_vfs_mount_pack(Live, xp, (nuint)x.Length, fp, (nuint)f.Length, &o, &id));
        }
        return id;
    }

    /// <summary>An open pack, which must outlive the mount; the table does not close it.</summary>
    public uint Mount(string prefix, Pack pack)
    {
        Utf8Buffer a = default;
        ReadOnlySpan<byte> x = Utf8Buffer.Of(prefix, ref a);
        Native.Source s;
        Native.fx_vfs_pack_source(pack.Live, &s);
        uint id;
        fixed (byte* xp = x) VfsException.Check(Native.fx_vfs_mount(Live, xp, (nuint)x.Length, &s, &id));
        return id;
    }

    public void Unmount(uint id) => Native.fx_vfs_unmount(Live, id);

    public bool Exists(string path)
    {
        Utf8Buffer b = default;
        ReadOnlySpan<byte> p = Utf8Buffer.Of(path, ref b);
        fixed (byte* pp = p) return Native.fx_vfs_exists(Live, pp, (nuint)p.Length) != 0;
    }

    /// <summary>What the mount that answers for <paramref name="path"/> says, and which it is.</summary>
    public bool TryStat(string path, out FileStat stat, out uint mount)
    {
        Utf8Buffer b = default;
        ReadOnlySpan<byte> p = Utf8Buffer.Of(path, ref b);
        Native.Stat s;
        byte found;
        uint m;
        fixed (byte* pp = p) VfsException.Check(Native.fx_vfs_locate(Live, pp, (nuint)p.Length, &m, &s, &found));
        stat = new FileStat(s.Size, s.HasMtime != 0 ? DateTimeOffset.UnixEpoch.AddTicks(s.MtimeNs / 100) : null);
        mount = m;
        return found != 0;
    }

    /// <summary>The whole file, no larger than <paramref name="limit"/>.</summary>
    public byte[] Read(string path, ulong limit = ulong.MaxValue)
    {
        Utf8Buffer b = default;
        ReadOnlySpan<byte> p = Utf8Buffer.Of(path, ref b);
        byte* bytes;
        nuint size;
        fixed (byte* pp = p) VfsException.Check(Native.fx_vfs_read(Live, pp, (nuint)p.Length, limit, &bytes, &size));
        try { return new ReadOnlySpan<byte>(bytes, checked((int)size)).ToArray(); }
        finally { Native.fx_vfs_free(bytes); }
    }

    /// <summary>The whole file into <paramref name="buffer"/>, no copy between: false, with the size, when it does not fit.</summary>
    public bool TryReadInto(string path, Span<byte> buffer, out int size)
    {
        Utf8Buffer b = default;
        ReadOnlySpan<byte> p = Utf8Buffer.Of(path, ref b);
        nuint n;
        int status;
        fixed (byte* pp = p)
        fixed (byte* bp = buffer)
            status = Native.fx_vfs_read_into(Live, pp, (nuint)p.Length, bp, (nuint)buffer.Length, &n);
        size = checked((int)n);
        if (status == (int)VfsStatus.TooLarge) return false;
        VfsException.Check(status);
        return true;
    }

    public VfsStream Open(string path)
    {
        Utf8Buffer b = default;
        ReadOnlySpan<byte> p = Utf8Buffer.Of(path, ref b);
        void* s;
        fixed (byte* pp = p) VfsException.Check(Native.fx_vfs_open(Live, pp, (nuint)p.Length, &s));
        return new VfsStream(s);
    }

    /// <summary>Every path under every mount that matches <paramref name="glob"/>, sorted, each once.</summary>
    public string[] List(string glob = "")
    {
        Utf8Buffer b = default;
        ReadOnlySpan<byte> g = Utf8Buffer.Of(glob, ref b);
        Native.Names* names;
        fixed (byte* gp = g) VfsException.Check(Native.fx_vfs_list(Live, gp, (nuint)g.Length, &names));
        try
        {
            var all = new string[(int)names->Count];
            for (int i = 0; i < all.Length; i++) all[i] = Encoding.UTF8.GetString(names->Items[i].Bytes, (int)names->Items[i].Length);
            return all;
        }
        finally { Native.fx_vfs_free(names); }
    }

    /// <summary>Into the topmost writable mount that takes the path.</summary>
    public void Write(string path, ReadOnlySpan<byte> bytes)
    {
        Utf8Buffer b = default;
        ReadOnlySpan<byte> p = Utf8Buffer.Of(path, ref b);
        fixed (byte* pp = p)
        fixed (byte* bp = bytes)
            VfsException.Check(Native.fx_vfs_write(Live, pp, (nuint)p.Length, bp, (nuint)bytes.Length));
    }

    public void Remove(string path)
    {
        Utf8Buffer b = default;
        ReadOnlySpan<byte> p = Utf8Buffer.Of(path, ref b);
        fixed (byte* pp = p) VfsException.Check(Native.fx_vfs_remove(Live, pp, (nuint)p.Length));
    }
}

/// <summary>A file read a piece at a time. <see cref="Next"/> hands over pieces with no copy.</summary>
public sealed unsafe class VfsStream : Stream
{
    private void* handle;
    private long position;

    internal VfsStream(void* handle)
    {
        this.handle = handle;
        Length = (long)Native.fx_vfs_stream_size(handle);
    }

    /// <summary>Over bytes in native memory that outlive the stream.</summary>
    public static VfsStream FromMemory(byte* bytes, nuint length)
    {
        void* s;
        VfsException.Check(Native.fx_vfs_stream_from_memory(bytes, length, &s));
        return new VfsStream(s);
    }

    private void* Live => handle != null ? handle : throw new ObjectDisposedException(nameof(VfsStream));

    public override long Length { get; }
    public override bool CanRead => handle != null;
    public override bool CanSeek => false;
    public override bool CanWrite => false;
    public override long Position { get => position; set => throw new NotSupportedException(); }

    public override int Read(Span<byte> buffer)
    {
        nuint got;
        fixed (byte* b = buffer) VfsException.Check(Native.fx_vfs_stream_read(Live, b, (nuint)buffer.Length, &got));
        position += (long)got;
        return (int)got;
    }

    public override int Read(byte[] buffer, int offset, int count) => Read(buffer.AsSpan(offset, count));

    /// <summary>The next piece as the stream holds it, valid until the next call; empty at the end.</summary>
    public ReadOnlySpan<byte> Next()
    {
        byte* piece;
        nuint length;
        VfsException.Check(Native.fx_vfs_stream_next(Live, &piece, &length));
        position += (long)length;
        return new ReadOnlySpan<byte>(piece, checked((int)length));
    }

    protected override void Dispose(bool disposing)
    {
        if (handle != null) Native.fx_vfs_stream_close(handle);
        handle = null;
        base.Dispose(disposing);
    }

    public override void Flush() { }
    public override long Seek(long offset, SeekOrigin origin) => throw new NotSupportedException();
    public override void SetLength(long value) => throw new NotSupportedException();
    public override void Write(byte[] buffer, int offset, int count) => throw new NotSupportedException();
}

/// <summary>What opening a pack needs: its key if sealed, the key it must be signed with.</summary>
public sealed class PackOptions
{
    public bool SkipVerify { get; init; }
    /// <summary>32 bytes.</summary>
    public byte[]? Key { get; init; }
    /// <summary>32 bytes: an Ed25519 public key.</summary>
    public byte[]? SignedBy { get; init; }

    internal static unsafe Native.PackOptions ToNative(PackOptions? o, byte* key, byte* signer) =>
        new() { SkipVerify = o?.SkipVerify == true ? (byte)1 : (byte)0, Key = key, SignedBy = signer };
}

/// <summary>A pack file, opened or mapped, or a pack in memory.</summary>
public sealed unsafe class Pack : NativeObject
{
    private void* owned;

    private Pack() { }

    protected override void Release(void* handle)
    {
        Native.fx_vfs_pack_close(handle);
        NativeMemory.Free(owned);
        owned = null;
    }

    public static Pack Open(string file, PackOptions? options = null, bool mapped = false)
    {
        Utf8Buffer b = default;
        ReadOnlySpan<byte> f = Utf8Buffer.Of(file, ref b);
        void* p;
        fixed (byte* fp = f)
        fixed (byte* key = options?.Key)
        fixed (byte* signer = options?.SignedBy)
        {
            var o = PackOptions.ToNative(options, key, signer);
            VfsException.Check(mapped ? Native.fx_vfs_pack_map(fp, (nuint)f.Length, &o, &p) : Native.fx_vfs_pack_open(fp, (nuint)f.Length, &o, &p));
        }
        return new Pack { Handle = p };
    }

    /// <summary>A pack from bytes, copied into memory the pack keeps.</summary>
    public static Pack FromBytes(ReadOnlySpan<byte> bytes, PackOptions? options = null)
    {
        byte* copy = (byte*)NativeMemory.Alloc((nuint)Math.Max(bytes.Length, 1));
        bytes.CopyTo(new Span<byte>(copy, bytes.Length));
        void* p;
        int status;
        fixed (byte* key = options?.Key)
        fixed (byte* signer = options?.SignedBy)
        {
            var o = PackOptions.ToNative(options, key, signer);
            status = Native.fx_vfs_pack_from_bytes(copy, (nuint)bytes.Length, &o, &p);
        }
        if (status != 0) NativeMemory.Free(copy);
        VfsException.Check(status);
        return new Pack { Handle = p, owned = copy };
    }

    public PackFormat.PackFlags Flags => (PackFormat.PackFlags)Native.fx_vfs_pack_flags(Live);
    public int Count => (int)Native.fx_vfs_pack_count(Live);

    /// <summary>The entries, sorted by path.</summary>
    public PackEntry this[int index]
    {
        get
        {
            Native.PackEntry e;
            if (Native.fx_vfs_pack_entry_at(Live, (nuint)index, &e) == 0) throw new ArgumentOutOfRangeException(nameof(index));
            return new PackEntry(Encoding.UTF8.GetString(e.Path, (int)e.PathLength), e.Offset, e.Stored, e.Size, e.Chunks, e.Compression != 0);
        }
    }

    /// <summary>The index of the entry at <paramref name="path"/>, or -1.</summary>
    public int Find(string path)
    {
        Utf8Buffer b = default;
        ReadOnlySpan<byte> p = Utf8Buffer.Of(path, ref b);
        nuint index;
        fixed (byte* pp = p) return Native.fx_vfs_pack_find(Live, pp, (nuint)p.Length, &index) != 0 ? (int)index : -1;
    }

    /// <summary>An unsealed, stored entry of a pack in memory as the pack's own bytes, unchecked; valid while the pack is open.</summary>
    public bool TrySlice(string path, out ReadOnlySpan<byte> bytes)
    {
        Utf8Buffer b = default;
        ReadOnlySpan<byte> p = Utf8Buffer.Of(path, ref b);
        byte* at;
        nuint size;
        bool found;
        fixed (byte* pp = p) found = Native.fx_vfs_pack_slice(Live, pp, (nuint)p.Length, &at, &size) != 0;
        bytes = found ? new ReadOnlySpan<byte>(at, checked((int)size)) : default;
        return found;
    }

    /// <summary>The Ed25519 public key a signing seed stands for.</summary>
    public static byte[] PublicKey(ReadOnlySpan<byte> seed)
    {
        if (seed.Length != 32) throw new ArgumentException("32 bytes", nameof(seed));
        var key = new byte[32];
        fixed (byte* k = key)
        fixed (byte* s = seed)
            Native.fx_vfs_public_key(k, s);
        return key;
    }
}

/// <summary>What a pack is built with.</summary>
public sealed class PackBuilderOptions
{
    /// <summary>32 bytes: seal every chunk with keys drawn from this.</summary>
    public byte[]? SealKey { get; init; }
    /// <summary>16 fresh random bytes, never the same twice for one key.</summary>
    public byte[]? Salt { get; init; }
    /// <summary>With a seal key: leave the index readable.</summary>
    public bool ShowIndex { get; init; }
    /// <summary>32 bytes: an Ed25519 seed to sign with.</summary>
    public byte[]? SignSeed { get; init; }
    /// <summary>Carry this pack's entries over, as they are stored.</summary>
    public Pack? From { get; init; }
}

/// <summary>Builds a pack into memory (<see cref="Take"/>) or into a file.</summary>
public sealed unsafe class PackBuilder : NativeObject
{
    public PackBuilder(PackBuilderOptions? options = null, string? file = null)
    {
        Utf8Buffer b = default;
        ReadOnlySpan<byte> f = file is null ? default : Utf8Buffer.Of(file, ref b);
        void* builder;
        fixed (byte* fp = f)
        fixed (byte* key = options?.SealKey)
        fixed (byte* salt = options?.Salt)
        fixed (byte* seed = options?.SignSeed)
        {
            var o = new Native.BuilderOptions
            {
                SealKey = key, Salt = salt, ShowIndex = options?.ShowIndex == true ? (byte)1 : (byte)0, SignSeed = seed,
                From = options?.From is { } from ? from.Live : null,
            };
            VfsException.Check(file is null ? Native.fx_vfs_builder_create(&o, &builder)
                                             : Native.fx_vfs_builder_create_file(fp, (nuint)f.Length, &o, &builder));
        }
        Handle = builder;
    }

    protected override void Release(void* handle) => Native.fx_vfs_builder_destroy(handle);

    public void Add(string path, ReadOnlySpan<byte> bytes, PackHow how = PackHow.Auto)
    {
        Utf8Buffer b = default;
        ReadOnlySpan<byte> p = Utf8Buffer.Of(path, ref b);
        fixed (byte* pp = p)
        fixed (byte* bp = bytes)
            VfsException.Check(Native.fx_vfs_builder_add(Live, pp, (nuint)p.Length, bp, (nuint)bytes.Length, (int)how));
    }

    public void Remove(string path)
    {
        Utf8Buffer b = default;
        ReadOnlySpan<byte> p = Utf8Buffer.Of(path, ref b);
        fixed (byte* pp = p) VfsException.Check(Native.fx_vfs_builder_remove(Live, pp, (nuint)p.Length));
    }

    public void Finish() => VfsException.Check(Native.fx_vfs_builder_finish(Live));

    /// <summary>The pack a builder into memory made.</summary>
    public byte[] Take()
    {
        byte* bytes;
        nuint length;
        VfsException.Check(Native.fx_vfs_builder_take(Live, &bytes, &length));
        try { return new ReadOnlySpan<byte>(bytes, checked((int)length)).ToArray(); }
        finally { Native.fx_vfs_free(bytes); }
    }
}

/// <summary>What changed since the last poll.</summary>
public sealed unsafe class Watch : NativeObject
{
    public Watch()
    {
        void* w;
        VfsException.Check(Native.fx_vfs_watch_create(&w));
        Handle = w;
    }

    protected override void Release(void* handle) => Native.fx_vfs_watch_destroy(handle);

    public void Add(string path) => Call(path, &Native.fx_vfs_watch_add);
    public void AddGlob(string glob) => Call(glob, &Native.fx_vfs_watch_add_glob);

    public void Forget(string path)
    {
        Utf8Buffer b = default;
        ReadOnlySpan<byte> p = Utf8Buffer.Of(path, ref b);
        fixed (byte* pp = p) Native.fx_vfs_watch_forget(Live, pp, (nuint)p.Length);
    }

    /// <summary>How long a change must hold still before it is reported (100 ms).</summary>
    public TimeSpan Settle { set => Native.fx_vfs_watch_set_settle(Live, value.Ticks * 100); }
    public int Count => (int)Native.fx_vfs_watch_count(Live);

    /// <summary>Ask <paramref name="notify"/> first, and skip a poll when nothing moved.</summary>
    public void UseNotify(Notify? notify) => Native.fx_vfs_watch_use_notify(Live, notify is null ? null : notify.Live);

    public Change[] Poll(VirtualFileSystem files)
    {
        Native.Change* changes;
        nuint count;
        VfsException.Check(Native.fx_vfs_watch_poll(Live, files.Live, &changes, &count));
        var all = new Change[(int)count];
        for (int i = 0; i < all.Length; i++) all[i] = new Change(Encoding.UTF8.GetString(changes[i].Path, (int)changes[i].Length), (ChangeKind)changes[i].Kind);
        return all;
    }

    private void Call(string text, delegate*<void*, byte*, nuint, int> fn)
    {
        Utf8Buffer b = default;
        ReadOnlySpan<byte> p = Utf8Buffer.Of(text, ref b);
        fixed (byte* pp = p) VfsException.Check(fn(Live, pp, (nuint)p.Length));
    }
}

/// <summary>The system's word on whether anything under a tree moved: Windows and Linux.</summary>
public sealed unsafe class Notify : NativeObject
{
    public static bool Supported => Native.fx_vfs_notify_supported() != 0;

    public Notify()
    {
        void* n;
        VfsException.Check(Native.fx_vfs_notify_create(&n));
        Handle = n;
    }

    protected override void Release(void* handle) => Native.fx_vfs_notify_destroy(handle);

    /// <summary>Watch the tree at <paramref name="directory"/>, the path a directory was mounted from.</summary>
    public void Add(string directory)
    {
        Utf8Buffer b = default;
        ReadOnlySpan<byte> p = Utf8Buffer.Of(directory, ref b);
        fixed (byte* pp = p) VfsException.Check(Native.fx_vfs_notify_add(Live, pp, (nuint)p.Length));
    }

    /// <summary>Whether anything moved since the last drain.</summary>
    public bool Drain() => Native.fx_vfs_notify_drain(Live) != 0;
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
        fixed (byte* h = header) VfsException.Check(Native.fx_vfs_pack_check_header(h, &flags));
        return (PackFlags)flags;
    }

    public static ulong IndexOffset(ReadOnlySpan<byte> footer, ulong packLength)
    {
        if (footer.Length < FooterSize) throw new VfsException(VfsStatus.Corrupt);
        ulong at;
        fixed (byte* f = footer) VfsException.Check(Native.fx_vfs_pack_index_offset(f, packLength, &at));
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
