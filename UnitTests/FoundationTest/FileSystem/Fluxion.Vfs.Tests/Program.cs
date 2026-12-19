// SPDX-License-Identifier: MIT OR Apache-2.0
using Fluxion.Vfs;

static class Program
{
    static int checks;

    static void Check(bool condition, string what)
    {
        checks++;
        if (!condition) throw new Exception("check failed: " + what);
    }

    static void Expect(VfsStatus status, Action action, string what)
    {
        try { action(); }
        catch (VfsException e)
        {
            Check(e.Status == status, $"{what}: {e.Status} != {status}");
            return;
        }
        throw new Exception($"expected {status}: {what}");
    }

    static int Main()
    {
        Check(VirtualPath.AbiVersion == 2, "abi");
        Check(VirtualPath.Normalize("textures//ui/../ui/cursor.png") == "textures/ui/cursor.png", "one spelling");
        Check(VirtualPath.Normalize("/textures\\ui/cursor.png/") == "textures/ui/cursor.png", "separators");
        Check(VirtualPath.Normalize("textúrák/kurzor.png") == "textúrák/kurzor.png", "not ASCII");
        Check(VirtualPath.Normalize("ui/CON", PathRules.Lax) == "ui/CON", "lax");
        Expect(VfsStatus.EmptyPath, () => VirtualPath.Normalize("a/.."), "empty");
        Expect(VfsStatus.EscapesRoot, () => VirtualPath.Normalize("../etc/passwd"), "escape");
        Expect(VfsStatus.NotPortable, () => VirtualPath.Normalize("ui/nul.txt"), "reserved");
        Expect(VfsStatus.NotUtf8, () => VirtualPath.Normalize([(byte)'a', 0xFF], new byte[16]), "utf-8");
        Expect(VfsStatus.PathTooLong, () => VirtualPath.Normalize("textures/ui"u8, new byte[4]), "too long");
        Check(VirtualPath.IsNormal("a/b"u8) && !VirtualPath.IsNormal("/a/b"u8), "is normal");

        var head = new byte[PackFormat.HeaderSize];
        PackFormat.WriteHeader(head, PackFormat.PackFlags.Sealed | PackFormat.PackFlags.Hidden);
        Check(PackFormat.CheckHeader(head) == (PackFormat.PackFlags.Sealed | PackFormat.PackFlags.Hidden), "header");
        head[0] = (byte)'X';
        Expect(VfsStatus.UnsupportedPack, () => PackFormat.CheckHeader(head), "magic");
        var foot = new byte[PackFormat.FooterSize];
        foot[^8] = 48;
        Check(PackFormat.IndexOffset(foot, 500) == 48, "offset");
        Expect(VfsStatus.UnsupportedPack, () => PackFormat.IndexOffset(foot, 100), "too short");
        foot[^8] = 10;
        Expect(VfsStatus.Corrupt, () => PackFormat.IndexOffset(foot, 500), "offset inside the header");
        Check(PackFormat.ChunkCount(PackFormat.ChunkLength + 1) == 2 && PackFormat.ChunkSize(PackFormat.ChunkLength + 1, 1) == 1, "chunks");

        Check(VirtualPath.GlobMatch("textures/**", "textures/ui/a.png") && !VirtualPath.GlobMatch("*.png", "ui/a.png"), "glob");

        Packs();
        Table();
        Console.WriteLine($"Fluxion.Vfs: {checks} checks passed");
        return 0;
    }

    static byte[] Three(PackBuilderOptions? options = null)
    {
        using var b = new PackBuilder(options);
        b.Add("ui/cursor.png", "pixels"u8, PackHow.Store);
        b.Add("data/items.json", "{\"items\": []}"u8);
        b.Add("levels/big.level", new byte[100000], PackHow.Deflate);
        Expect(VfsStatus.DuplicatePath, () => b.Add("ui/cursor.png", "again"u8), "duplicate");
        b.Finish();
        return b.Take();
    }

    static void Packs()
    {
        using var p = Pack.FromBytes(Three());
        Check(p.Count == 3 && p[0].Path == "data/items.json", "entries");
        Check(p[p.Find("levels/big.level")] is { Size: 100000, Deflated: true }, "deflated");
        Check(p.Find("nope") == -1, "missing");
        Check(p.TrySlice("ui/cursor.png", out var slice) && slice.SequenceEqual("pixels"u8), "slice");

        var key = Enumerable.Repeat((byte)3, 32).ToArray();
        var sealedPack = Three(new PackBuilderOptions { SealKey = key, Salt = new byte[16] });
        Expect(VfsStatus.KeyNeeded, () => Pack.FromBytes(sealedPack), "key needed");
        using var q = Pack.FromBytes(sealedPack, new PackOptions { Key = key });
        Check(q.Flags.HasFlag(PackFormat.PackFlags.Sealed), "sealed");
        Check(Pack.PublicKey(new byte[32]).Length == 32, "public key");
    }

    static void Table()
    {
        string dir = Path.Combine(Path.GetTempPath(), "fluxion-vfs-cs-test");
        if (Directory.Exists(dir)) Directory.Delete(dir, true);
        Directory.CreateDirectory(dir);
        using var pack = Pack.FromBytes(Three());
        using var files = new VirtualFileSystem();
        files.Mount("", pack);
        files.MountDirectory("", dir, writable: true);

        Check(System.Text.Encoding.UTF8.GetString(files.Read("data/items.json")) == "{\"items\": []}", "read");
        Span<byte> small = stackalloc byte[4];
        Check(!files.TryReadInto("ui/cursor.png", small, out int size) && size == 6, "too small");
        Expect(VfsStatus.NotFound, () => files.Read("missing"), "not found");

        files.Write("ui/cursor.png", "patched"u8);
        Check(files.Read("ui/cursor.png").AsSpan().SequenceEqual("patched"u8), "patched");
        Check(files.TryStat("ui/cursor.png", out var stat, out _) && stat.Modified is not null, "stat");
        Check(files.List("ui/**").SequenceEqual(["ui/cursor.png"]) && files.List().Length == 3, "list");

        using (var s = files.Open("levels/big.level"))
        {
            long total = 0;
            for (var piece = s.Next(); !piece.IsEmpty; piece = s.Next()) total += piece.Length;
            Check(s.Length == 100000 && total == 100000, "stream");
        }

        using var w = new Watch { Settle = TimeSpan.Zero };
        w.Add("ui/cursor.png");
        Check(w.Poll(files) is [{ Kind: ChangeKind.Added }] && w.Poll(files).Length == 0, "watch quiet");
        files.Remove("ui/cursor.png");
        Change[] changes = [];
        for (int i = 0; i < 1000 && changes.Length == 0; i++) changes = w.Poll(files);
        Check(changes is [{ Path: "ui/cursor.png", Kind: ChangeKind.Changed }], "pack shows through");
        Directory.Delete(dir, true);
    }
}
