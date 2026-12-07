// SPDX-License-Identifier: BSD-2-Clause

//! Reading assets through the mount table, timed: two thousand small files
//! and sixteen large ones, from a directory, a pack kept open, and a mapped
//! pack; opening, finding and listing; building and opening a pack; and a
//! watch, both quiet and noticing a write.
//!
//!   zig build bench                              timings, printed
//!   zig build bench -- --out vfs.json            and written as fluxion-bench-v1
//!   zig build bench -- --only pack               the cases whose name has this in it
//!   zig build bench -- --tmp DIR                 where the assets are written (default: TEMP)
//!   zig build bench -- --rounds 15               more rounds (9 by default)
//!
//! The assets are made by this program from a fixed seed and written under
//! `--tmp`, then removed: half text-like and compressible, half noise like an
//! already-compressed picture or sound. The reads after the first come from
//! the operating system's file cache, which is what a game sees for assets it
//! has touched; a cold read is the disk's speed, not this library's. Each
//! round repeats the operation until it has taken at least 30 ms; the median
//! and the 95th percentile of the rounds are kept, per operation.

const std = @import("std");
const builtin = @import("builtin");
const vfs = @import("fluxion_vfs");

const Allocator = std.mem.Allocator;
const Io = std.Io;

const lib_name = "vfs";

const small_count = 2000;
const large_count = 16;
const large_size = 1 << 20;
const read_limit: Io.Limit = .limited(64 << 20);

const Asset = struct { path: []const u8, bytes: []const u8 };

pub fn main(init: std.process.Init) !void {
    const gpa = init.gpa;
    const io = init.io;
    const arena = init.arena.allocator();
    const args = try init.minimal.args.toSlice(arena);

    var out_path: ?[]const u8 = null;
    var tmp_root: []const u8 = init.environ_map.get("TEMP") orelse init.environ_map.get("TMPDIR") orelse "/tmp";
    var rounds: usize = 9;
    var only: ?[]const u8 = null;
    var i: usize = 1;
    while (i < args.len) : (i += 1) {
        const a = args[i];
        const value = if (i + 1 < args.len) args[i + 1] else "";
        if (std.mem.eql(u8, a, "--out")) {
            out_path = value;
            i += 1;
        } else if (std.mem.eql(u8, a, "--tmp")) {
            tmp_root = value;
            i += 1;
        } else if (std.mem.eql(u8, a, "--only")) {
            only = value;
            i += 1;
        } else if (std.mem.eql(u8, a, "--rounds")) {
            rounds = try std.fmt.parseInt(usize, value, 10);
            i += 1;
        } else if (std.mem.eql(u8, a, "--quick")) {
            rounds = 5;
        } else {
            std.debug.print("unknown argument: {s}\n", .{a});
            return error.BadArgument;
        }
    }

    var stdout_buffer: [4096]u8 = undefined;
    var stdout: Io.File.Writer = .init(.stdout(), io, &stdout_buffer);
    const out = &stdout.interface;
    defer out.flush() catch {};

    // ------------------------------------------------------------- assets
    var prng = std.Random.DefaultPrng.init(0x5eed_f115);
    const random = prng.random();

    const small = try makeSmallAssets(arena, random);
    const large = try makeLargeAssets(arena, random);
    var small_bytes: u64 = 0;
    for (small) |s| small_bytes += s.bytes.len;
    var large_bytes: u64 = 0;
    for (large) |l| large_bytes += l.bytes.len;

    const root_path = try std.fmt.allocPrint(arena, "{s}/fluxion-vfs-bench", .{tmp_root});
    Io.Dir.cwd().deleteTree(io, root_path) catch {};
    try Io.Dir.cwd().createDirPath(io, root_path);
    defer Io.Dir.cwd().deleteTree(io, root_path) catch {};
    var root = try Io.Dir.cwd().openDir(io, root_path, .{});
    defer root.close(io);

    for ([_][]const Asset{ small, large }) |set| for (set) |asset| {
        const sub = try std.fmt.allocPrint(arena, "assets/{s}", .{asset.path});
        if (std.fs.path.dirnamePosix(sub)) |dir| try root.createDirPath(io, dir);
        try root.writeFile(io, .{ .sub_path = sub, .data = asset.bytes });
    };
    try root.createDirPath(io, "patch/textures/ui");
    for (small[0..20]) |asset| {
        const sub = try std.fmt.allocPrint(arena, "patch/{s}", .{asset.path});
        if (std.fs.path.dirnamePosix(sub)) |dir| try root.createDirPath(io, dir);
        try root.writeFile(io, .{ .sub_path = sub, .data = asset.bytes });
    }
    try root.createDirPath(io, "saves");

    // Two packs of the same assets: as the packer would make one, deflating
    // what pays, and one with everything stored.
    const items = try arena.alloc(vfs.Pack.Builder.Item, small.len + large.len);
    const stored_items = try arena.alloc(vfs.Pack.Builder.Item, small.len + large.len);
    for (small, 0..) |s, k| {
        items[k] = .{ .path = s.path, .bytes = s.bytes, .how = howFor(s.path) };
        stored_items[k] = .{ .path = s.path, .bytes = s.bytes, .how = .store };
    }
    for (large, small.len..) |l, k| {
        items[k] = .{ .path = l.path, .bytes = l.bytes, .how = howFor(l.path) };
        stored_items[k] = .{ .path = l.path, .bytes = l.bytes, .how = .store };
    }
    const pack_bytes = try vfs.Pack.build(gpa, items);
    defer gpa.free(pack_bytes);
    const stored_pack_bytes = try vfs.Pack.build(gpa, stored_items);
    defer gpa.free(stored_pack_bytes);
    try root.writeFile(io, .{ .sub_path = "assets.fxpk", .data = pack_bytes });
    try root.writeFile(io, .{ .sub_path = "assets-stored.fxpk", .data = stored_pack_bytes });

    const assets_dir = try std.fmt.allocPrint(arena, "{s}/assets", .{root_path});
    const patch_dir = try std.fmt.allocPrint(arena, "{s}/patch", .{root_path});
    const saves_dir = try std.fmt.allocPrint(arena, "{s}/saves", .{root_path});
    const pack_path = try std.fmt.allocPrint(arena, "{s}/assets.fxpk", .{root_path});
    const stored_pack_path = try std.fmt.allocPrint(arena, "{s}/assets-stored.fxpk", .{root_path});

    var h: Harness = .{ .gpa = gpa, .io = io, .arena = arena, .out = out, .rounds = rounds, .only = only };
    try h.header();

    // ------------------------------------------------------------- reading whole
    {
        var dir_mount: vfs.Vfs = .init(gpa);
        defer dir_mount.deinit(io);
        _ = try dir_mount.mountDir(io, "", assets_dir, .{});
        var pack_mount: vfs.Vfs = .init(gpa);
        defer pack_mount.deinit(io);
        _ = try pack_mount.mountPack(io, "", pack_path, .{});
        var mapped_mount: vfs.Vfs = .init(gpa);
        defer mapped_mount.deinit(io);
        _ = try mapped_mount.mountMappedPack(io, "", pack_path, .{});
        var mapped_unverified: vfs.Vfs = .init(gpa);
        defer mapped_unverified.deinit(io);
        _ = try mapped_unverified.mountMappedPack(io, "", pack_path, .{ .verify = false });
        var mapped_stored: vfs.Vfs = .init(gpa);
        defer mapped_stored.deinit(io);
        _ = try mapped_stored.mountMappedPack(io, "", stored_pack_path, .{});

        try h.run("dir-read-2000-small", small_bytes, small.len, readAll, .{ &dir_mount, io, gpa, small });
        try h.run("pack-read-2000-small", small_bytes, small.len, readAll, .{ &pack_mount, io, gpa, small });
        try h.run("mapped-pack-read-2000-small", small_bytes, small.len, readAll, .{ &mapped_mount, io, gpa, small });
        try h.run("mapped-pack-read-2000-small-no-verify", small_bytes, small.len, readAll, .{ &mapped_unverified, io, gpa, small });
        try h.run("mapped-stored-pack-read-2000-small", small_bytes, small.len, readAll, .{ &mapped_stored, io, gpa, small });

        try h.run("dir-read-16-large", large_bytes, large.len, readAll, .{ &dir_mount, io, gpa, large });
        try h.run("pack-read-16-large", large_bytes, large.len, readAll, .{ &pack_mount, io, gpa, large });
        try h.run("mapped-pack-read-16-large", large_bytes, large.len, readAll, .{ &mapped_mount, io, gpa, large });
        try h.run("mapped-pack-read-16-large-no-verify", large_bytes, large.len, readAll, .{ &mapped_unverified, io, gpa, large });
        try h.run("mapped-stored-pack-read-16-large", large_bytes, large.len, readAll, .{ &mapped_stored, io, gpa, large });

        // A piece at a time, as a video or a music track is played.
        try h.run("dir-stream-16-large-64k", large_bytes, large.len, streamAll, .{ &dir_mount, io, gpa, large });
        try h.run("pack-stream-16-large-64k", large_bytes, large.len, streamAll, .{ &pack_mount, io, gpa, large });
        try h.run("mapped-pack-stream-16-large-64k", large_bytes, large.len, streamAll, .{ &mapped_mount, io, gpa, large });

        // Opening alone: what each asset costs before a byte of it is read.
        try h.run("dir-open-close-2000-small", 0, small.len, openCloseAll, .{ &dir_mount, io, gpa, small });
        try h.run("mapped-pack-open-close-2000-small", 0, small.len, openCloseAll, .{ &mapped_mount, io, gpa, small });
    }
    {
        // An entry stored in the clear, handed out as a slice of the mapping.
        var pack: vfs.Pack = try .map(gpa, io, stored_pack_path, .{});
        defer pack.deinit(io);
        try h.run("mapped-stored-pack-slice-2016", small_bytes + large_bytes, small.len + large.len, sliceAll, .{ &pack, small, large });
    }

    // ------------------------------------------------------------- finding
    {
        // What a game runs with: the pack, a patch over it, saves beside.
        var files: vfs.Vfs = .init(gpa);
        defer files.deinit(io);
        _ = try files.mountMappedPack(io, "", pack_path, .{});
        _ = try files.mountDir(io, "", patch_dir, .{});
        _ = try files.mountDir(io, "save", saves_dir, .{ .writable = true });

        try h.run("locate-in-pack-under-patch-dir", 0, 1, locate, .{ &files, io, small[small.len - 1].path });
        try h.run("locate-in-patch-dir", 0, 1, locate, .{ &files, io, small[0].path });
        try h.run("locate-missing", 0, 1, locateMissing, .{ &files, io });
        try h.run("normalize-2016-paths", 0, small.len + large.len, normalizeAll, .{ small, large });
        try h.run("list-all-2016", 0, small.len + large.len, list, .{ &files, io, gpa, "" });
        try h.run("list-glob-textures", 0, 1, list, .{ &files, io, gpa, "textures/**" });
        try h.run("read-2000-small-through-3-mounts", small_bytes, small.len, readAll, .{ &files, io, gpa, small });
    }

    // ------------------------------------------------------------- packs
    try h.run("pack-build-2016-auto", small_bytes + large_bytes, items.len, buildPack, .{ gpa, items });
    try h.run("pack-build-2016-stored", small_bytes + large_bytes, items.len, buildPack, .{ gpa, stored_items });
    try h.run("pack-open-file-index-2016", 0, items.len, openPack, .{ gpa, io, pack_path, false });
    try h.run("pack-map-index-2016", 0, items.len, openPack, .{ gpa, io, pack_path, true });

    // ------------------------------------------------------------- watching
    {
        var files: vfs.Vfs = .init(gpa);
        defer files.deinit(io);
        _ = try files.mountDir(io, "", assets_dir, .{ .writable = true });

        var watch: vfs.Watch = .init(gpa);
        defer watch.deinit();
        for (small) |s| try watch.add(s.path);
        _ = try watch.poll(&files, io);
        try h.run("watch-poll-quiet-2000-stat", 0, small.len, poll, .{ &watch, &files, io });

        // A write, and polls until it is reported, with nothing held back:
        // how soon a save in an editor reaches the game.
        watch.settle = 0;
        var flip: bool = false;
        try h.run("watch-write-to-report-stat", 0, 1, writeAndWait, .{ &watch, &files, io, small[3].path, &flip });

        if (vfs.Notify.supported) {
            var notify: vfs.Notify = .init(gpa);
            defer notify.deinit();
            try notify.add(io, assets_dir);
            watch.useNotify(&notify);
            watch.settle = 100 * std.time.ns_per_ms;
            _ = try watch.poll(&files, io);
            try h.run("watch-poll-quiet-2000-notify", 0, small.len, poll, .{ &watch, &files, io });
            watch.settle = 0;
            try h.run("watch-write-to-report-notify", 0, 1, writeAndWait, .{ &watch, &files, io, small[3].path, &flip });
        }
    }

    try out.print("\nassets: {d} small, {d} bytes; {d} large, {d} bytes; pack {d} bytes ({d} stored)\n", .{
        small.len, small_bytes, large.len, large_bytes, pack_bytes.len, stored_pack_bytes.len,
    });

    if (out_path) |path| try h.writeJson(path);
}

// -------------------------------------------------------------------------
// The operations
// -------------------------------------------------------------------------

fn readAll(files: *vfs.Vfs, io: Io, gpa: Allocator, assets: []const Asset) !void {
    for (assets) |asset| {
        const bytes = try files.read(io, gpa, asset.path, read_limit);
        std.mem.doNotOptimizeAway(bytes.ptr);
        if (bytes.len != asset.bytes.len) return error.WrongSize;
        gpa.free(bytes);
    }
}

fn streamAll(files: *vfs.Vfs, io: Io, gpa: Allocator, assets: []const Asset) !void {
    for (assets) |asset| {
        var stream = try files.open(io, gpa, asset.path);
        defer stream.close(io);
        var piece: [64 * 1024]u8 = undefined;
        var total: usize = 0;
        while (true) {
            const n = try stream.reader.readSliceShort(&piece);
            if (n == 0) break;
            std.mem.doNotOptimizeAway(&piece);
            total += n;
        }
        if (total != asset.bytes.len) return error.WrongSize;
    }
}

fn openCloseAll(files: *vfs.Vfs, io: Io, gpa: Allocator, assets: []const Asset) !void {
    for (assets) |asset| {
        var stream = try files.open(io, gpa, asset.path);
        std.mem.doNotOptimizeAway(stream.size);
        stream.close(io);
    }
}

fn sliceAll(pack: *const vfs.Pack, small: []const Asset, large: []const Asset) !void {
    var sum: u64 = 0;
    for ([_][]const Asset{ small, large }) |set| for (set) |asset| {
        const bytes = pack.slice(asset.path) orelse return error.NotStored;
        sum +%= bytes[bytes.len / 2];
    };
    std.mem.doNotOptimizeAway(sum);
}

fn locate(files: *vfs.Vfs, io: Io, path: []const u8) !void {
    const found = try files.locate(io, path) orelse return error.FileNotFound;
    std.mem.doNotOptimizeAway(found.mount);
}

fn normalizeAll(small: []const Asset, large: []const Asset) !void {
    var buf: [vfs.vpath.max_len]u8 = undefined;
    var total: usize = 0;
    for (small) |a| total += (try vfs.vpath.normalize(&buf, a.path, .portable)).len;
    for (large) |a| total += (try vfs.vpath.normalize(&buf, a.path, .portable)).len;
    std.mem.doNotOptimizeAway(total);
}

fn locateMissing(files: *vfs.Vfs, io: Io) !void {
    if (try files.exists(io, "textures/ui/no_such_icon.png")) return error.Unexpected;
}

fn list(files: *vfs.Vfs, io: Io, gpa: Allocator, glob: []const u8) !void {
    const names = try files.list(io, gpa, glob);
    std.mem.doNotOptimizeAway(names.len);
    for (names) |name| gpa.free(name);
    gpa.free(names);
}

fn buildPack(gpa: Allocator, items: []const vfs.Pack.Builder.Item) !void {
    const bytes = try vfs.Pack.build(gpa, items);
    std.mem.doNotOptimizeAway(bytes.ptr);
    gpa.free(bytes);
}

fn openPack(gpa: Allocator, io: Io, path: []const u8, mapped: bool) !void {
    var pack: vfs.Pack = if (mapped) try .map(gpa, io, path, .{}) else try .openFile(gpa, io, path, .{});
    std.mem.doNotOptimizeAway(pack.entries().len);
    pack.deinit(io);
}

fn poll(watch: *vfs.Watch, files: *vfs.Vfs, io: Io) !void {
    const changes = try watch.poll(files, io);
    if (changes.len != 0) return error.UnexpectedChange;
}

fn writeAndWait(watch: *vfs.Watch, files: *vfs.Vfs, io: Io, path: []const u8, flip: *bool) !void {
    // Two contents of different lengths in turn, so every write is a change
    // whatever the timestamp's resolution.
    flip.* = !flip.*;
    try files.write(io, path, if (flip.*) "{\"version\": 2}\n" else "{\"version\": 10}\n");
    var polls: usize = 0;
    while (polls < 1_000_000) : (polls += 1) {
        for (try watch.poll(files, io)) |change| {
            if (std.mem.eql(u8, change.path, path)) return;
        }
    }
    return error.NeverReported;
}

// -------------------------------------------------------------------------
// The assets
// -------------------------------------------------------------------------

const kinds = [_]struct { dir: []const u8, ext: []const u8, text: bool }{
    .{ .dir = "textures/ui", .ext = "png", .text = false },
    .{ .dir = "textures/world", .ext = "png", .text = false },
    .{ .dir = "sounds/sfx", .ext = "ogg", .text = false },
    .{ .dir = "data/items", .ext = "json", .text = true },
    .{ .dir = "scripts", .ext = "lua", .text = true },
    .{ .dir = "shaders", .ext = "glsl", .text = true },
    .{ .dir = "levels/props", .ext = "prefab", .text = true },
};

/// What the packer does: already-compressed formats stored, the rest tried.
fn howFor(path: []const u8) vfs.Pack.Builder.How {
    if (std.mem.endsWith(u8, path, ".png") or std.mem.endsWith(u8, path, ".ogg")) return .store;
    return .auto;
}

fn fillText(bytes: []u8, random: std.Random) void {
    const words = [_][]const u8{ "position", "rotation", "\"name\": ", "true", "false", "0.5", "1.0", "texture", "{ ", " }", ",\n  ", "uniform", "vec3", "return", "local", "function", "end\n" };
    var at: usize = 0;
    while (at < bytes.len) {
        const w = words[random.uintLessThan(usize, words.len)];
        const n = @min(w.len, bytes.len - at);
        @memcpy(bytes[at..][0..n], w[0..n]);
        at += n;
    }
}

fn makeSmallAssets(arena: Allocator, random: std.Random) ![]const Asset {
    const assets = try arena.alloc(Asset, small_count);
    for (assets, 0..) |*a, k| {
        const kind = kinds[k % kinds.len];
        // Mostly a few kilobytes, a few up to sixteen.
        const size = 256 + random.uintLessThan(usize, if (random.uintLessThan(u8, 8) == 0) 16 * 1024 else 4 * 1024);
        const bytes = try arena.alloc(u8, size);
        if (kind.text) fillText(bytes, random) else random.bytes(bytes);
        a.* = .{ .path = try std.fmt.allocPrint(arena, "{s}/asset_{d:0>4}.{s}", .{ kind.dir, k, kind.ext }), .bytes = bytes };
    }
    return assets;
}

fn makeLargeAssets(arena: Allocator, random: std.Random) ![]const Asset {
    const assets = try arena.alloc(Asset, large_count);
    for (assets, 0..) |*a, k| {
        const bytes = try arena.alloc(u8, large_size);
        const text = k % 2 == 0;
        if (text) fillText(bytes, random) else random.bytes(bytes);
        a.* = .{ .path = try std.fmt.allocPrint(arena, "{s}/large_{d:0>2}.{s}", .{ if (text) "levels" else "music", k, if (text) "level" else "ogg" }), .bytes = bytes };
    }
    return assets;
}

// -------------------------------------------------------------------------
// Timing, and fluxion-bench-v1
// -------------------------------------------------------------------------

fn millis(ns: u64) f64 {
    return @as(f64, @floatFromInt(ns)) / std.time.ns_per_ms;
}

/// A duration in the unit that suits it, twelve columns wide.
const Duration = struct {
    ns: u64,

    pub fn format(d: Duration, w: *Io.Writer) Io.Writer.Error!void {
        const ns: f64 = @floatFromInt(d.ns);
        if (d.ns < 10_000) {
            try w.print("{d:>9} ns", .{d.ns});
        } else if (d.ns < 10 * std.time.ns_per_ms) {
            try w.print("{d:>9.2} us", .{ns / std.time.ns_per_us});
        } else {
            try w.print("{d:>9.2} ms", .{ns / std.time.ns_per_ms});
        }
    }
};

fn ratio(a: u64, b: u64) f64 {
    return @as(f64, @floatFromInt(a)) / @as(f64, @floatFromInt(@max(b, 1)));
}

const Extra = struct { key: []const u8, value: f64 };

const Result = struct {
    name: []const u8,
    ns_median: u64,
    ns_p95: u64,
    iters: u64,
    /// Bytes read or written per operation, for MB/s; 0 where that means nothing.
    bytes: u64,
    /// Things handled per operation (records, keys, files), for a rate of those.
    items: u64,
    extras: [4]Extra = undefined,
    extra_count: usize = 0,

    fn addExtra(r: *Result, key: []const u8, value: f64) void {
        r.extras[r.extra_count] = .{ .key = key, .value = value };
        r.extra_count += 1;
    }

    fn spreadPercent(r: Result) f64 {
        return 100 * @as(f64, @floatFromInt(r.ns_p95 - r.ns_median)) / @as(f64, @floatFromInt(@max(r.ns_median, 1)));
    }

    fn mbPerSecond(r: Result) f64 {
        return @as(f64, @floatFromInt(r.bytes)) / (1024 * 1024) / (@as(f64, @floatFromInt(@max(r.ns_median, 1))) / std.time.ns_per_s);
    }

    fn perSecond(r: Result, count: u64) f64 {
        return @as(f64, @floatFromInt(count)) / (@as(f64, @floatFromInt(@max(r.ns_median, 1))) / std.time.ns_per_s);
    }
};

const Harness = struct {
    gpa: Allocator,
    io: Io,
    arena: Allocator,
    out: *Io.Writer,
    rounds: usize,
    only: ?[]const u8,
    results: std.ArrayList(Result) = .empty,

    const min_round_ns = 30 * std.time.ns_per_ms;
    const max_rounds = 64;

    fn header(h: *Harness) !void {
        try h.out.print("{s:<40}{s:>12}{s:>12}{s:>10}{s:>8}\n", .{ "case", "median", "p95", "MB/s", "spread" });
        try h.out.flush();
    }

    fn find(h: *Harness, name: []const u8) ?Result {
        for (h.results.items) |r| if (std.mem.eql(u8, r.name, name)) return r;
        return null;
    }

    /// Times `f(args...)`, which is one operation. Each round repeats it
    /// until the round has taken at least 30 ms.
    fn run(h: *Harness, name: []const u8, bytes: u64, items: u64, comptime f: anytype, args: anytype) !void {
        if (h.only) |o| if (std.mem.indexOf(u8, name, o) == null) return;
        const rounds = @min(h.rounds, max_rounds);

        // Warm up, then find how many operations fill a round.
        try @call(.auto, f, args);
        var reps: u64 = 1;
        while (true) {
            const t = Io.Timestamp.now(h.io, .awake);
            for (0..reps) |_| try @call(.auto, f, args);
            const took = nanosSince(h.io, t);
            if (took >= min_round_ns) break;
            reps = if (took == 0) reps * 16 else @max(reps + 1, reps * min_round_ns / took + reps / 8);
        }

        var samples: [max_rounds]u64 = undefined;
        for (samples[0..rounds]) |*s| {
            const t = Io.Timestamp.now(h.io, .awake);
            for (0..reps) |_| try @call(.auto, f, args);
            s.* = nanosSince(h.io, t) / reps;
        }
        const sorted = samples[0..rounds];
        std.mem.sort(u64, sorted, {}, std.sort.asc(u64));
        const p95_index = @min(sorted.len - 1, (sorted.len * 95 + 99) / 100 - 1);
        const r: Result = .{
            .name = name,
            .ns_median = sorted[sorted.len / 2],
            .ns_p95 = sorted[p95_index],
            .iters = reps * rounds,
            .bytes = bytes,
            .items = items,
        };
        try h.results.append(h.arena, r);
        try h.out.print("{s:<40}{f}{f}{d:>10.1}{d:>7.1}%\n", .{ name, Duration{ .ns = r.ns_median }, Duration{ .ns = r.ns_p95 }, r.mbPerSecond(), r.spreadPercent() });
        try h.out.flush();
    }

    fn writeJson(h: *Harness, path: []const u8) !void {
        var j: Io.Writer.Allocating = .init(h.gpa);
        defer j.deinit();
        const w = &j.writer;
        try w.print("{{\"schema\": \"fluxion-bench-v1\", \"lib\": \"{s}\", \"machine\": {{\"cpu\": \"{s}\", \"arch\": \"{s}\", \"os\": \"{s}\"}}, \"optimize\": \"{s}\", \"rounds\": {d},\n \"results\": [\n", .{
            lib_name, builtin.cpu.model.name, @tagName(builtin.cpu.arch), @tagName(builtin.os.tag), @tagName(builtin.mode), @min(h.rounds, max_rounds),
        });
        for (h.results.items, 0..) |r, k| {
            try w.print("  {{\"lib\": \"{s}\", \"case\": \"{s}\", \"better\": \"lower\", \"ns_median\": {d}, \"ns_p95\": {d}, \"bytes\": {d}, \"iters\": {d}, \"extra\": {{\"spread_pct\": {d:.2}, \"ops_s\": {d:.2}", .{
                lib_name, r.name, r.ns_median, r.ns_p95, r.bytes, r.iters, r.spreadPercent(), r.perSecond(1),
            });
            if (r.bytes > 0) try w.print(", \"mb_s\": {d:.2}", .{r.mbPerSecond()});
            if (r.items > 0) try w.print(", \"items\": {d}, \"items_s\": {d:.2}", .{ r.items, r.perSecond(r.items) });
            for (r.extras[0..r.extra_count]) |e| try w.print(", \"{s}\": {d:.3}", .{ e.key, e.value });
            try w.print("}}}}{s}\n", .{if (k + 1 < h.results.items.len) "," else ""});
        }
        try w.writeAll(" ]}\n");
        try Io.Dir.cwd().writeFile(h.io, .{ .sub_path = path, .data = j.written() });
        try h.out.print("wrote {s}\n", .{path});
    }
};

fn nanosSince(io: Io, start: Io.Timestamp) u64 {
    const elapsed = start.durationTo(Io.Timestamp.now(io, .awake));
    return @intCast(elapsed.nanoseconds);
}
