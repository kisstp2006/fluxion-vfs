// SPDX-License-Identifier: BSD-2-Clause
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
        Check(VirtualPath.AbiVersion == 1, "abi");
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

        Console.WriteLine($"Fluxion.Vfs: {checks} checks passed");
        return 0;
    }
}
