// SPDX-License-Identifier: BSD-2-Clause

const std = @import("std");

const c_flags = &.{ "-std=c11", "-Wall", "-Wextra", "-Werror" };
const c_shared_flags = &.{ "-std=c11", "-Wall", "-Wextra", "-Werror", "-DFX_VFS_SHARED", "-DFX_VFS_BUILD" };
const core_dir = "Code/Foundation/FileSystem/";
const test_dir = "UnitTests/FoundationTest/FileSystem/";

pub fn build(b: *std.Build) void {
    const target = b.standardTargetOptions(.{});
    const optimize = b.standardOptimizeOption(.{});

    const text = b.dependency("fluxion_text", .{ .target = target, .optimize = optimize });
    const data = b.dependency("fluxion_data", .{ .target = target, .optimize = optimize });
    const jobs = b.dependency("fluxion_jobs", .{ .target = target, .optimize = optimize });

    // The C core, always optimised: path checks sit on every lookup.
    const core_optimize: std.lang.Optimize = if (optimize == .small) .small else .fast;
    const core = coreLibrary(b, target, core_optimize, "fluxion_vfs_static", .static);

    // The importable module. Consumers do:
    //   const vfs = @import("fluxion_vfs");
    const mod = b.addModule("fluxion_vfs", .{
        .root_source_file = b.path("src/root.zig"),
        .target = target,
        .optimize = optimize,
        .imports = &.{
            .{ .name = "fluxion_text", .module = text.module("fluxion_text") },
            .{ .name = "fluxion_data", .module = data.module("fluxion_data") },
            .{ .name = "fluxion_jobs", .module = jobs.module("fluxion_jobs") },
            .{ .name = "c_api", .module = cApi(b, target, optimize) },
        },
    });
    mod.linkLibrary(core);

    // zig build test
    const tests = b.addTest(.{
        .name = "fluxion-vfs-tests",
        .root_module = mod,
    });
    const run_tests = b.addRunArtifact(tests);
    const test_step = b.step("test", "Run the library test suite");
    test_step.dependOn(&run_tests.step);

    // The examples, each a program of its own.
    const examples = [_]struct { name: []const u8, file: []const u8, step: []const u8, help: []const u8 }{
        .{
            .name = "fluxion-vfs-demo",
            .file = "Data/Samples/demo.zig",
            .step = "example",
            .help = "Build and run the demo program",
        },
        .{
            .name = "fluxion-pack",
            .file = "Data/Samples/pack.zig",
            .step = "pack",
            .help = "Build and run the pack tool",
        },
    };

    for (examples) |example| {
        const example_mod = b.createModule(.{
            .root_source_file = b.path(example.file),
            .target = target,
            .optimize = optimize,
            .imports = &.{.{ .name = "fluxion_vfs", .module = mod }},
        });
        const exe = b.addExecutable(.{ .name = example.name, .root_module = example_mod });
        b.installArtifact(exe);

        const run = b.addRunArtifact(exe);
        run.step.dependOn(b.getInstallStep());
        run.addPassthruArgs();
        b.step(example.step, example.help).dependOn(&run.step);

        const example_tests = b.addTest(.{
            .name = b.fmt("{s}-tests", .{example.name}),
            .root_module = example_mod,
        });
        test_step.dependOn(&b.addRunArtifact(example_tests).step);
    }

    // zig build bench [-- --out vfs.json --tmp DIR]: reading through
    // directories and packs, finding, building packs and watching, timed and
    // written as fluxion-bench-v1 when asked. Always optimised, the library
    // and its dependencies too: an imported module keeps its own mode, so
    // they are built again the bench's way.
    const bench_optimize: std.lang.Optimize = if (optimize == .debug) .fast else optimize;
    const bench_text = b.dependency("fluxion_text", .{ .target = target, .optimize = bench_optimize });
    const bench_data = b.dependency("fluxion_data", .{ .target = target, .optimize = bench_optimize });
    const bench_jobs = b.dependency("fluxion_jobs", .{ .target = target, .optimize = bench_optimize });
    const bench_lib = b.createModule(.{
        .root_source_file = b.path("src/root.zig"),
        .target = target,
        .optimize = bench_optimize,
        .imports = &.{
            .{ .name = "fluxion_text", .module = bench_text.module("fluxion_text") },
            .{ .name = "fluxion_data", .module = bench_data.module("fluxion_data") },
            .{ .name = "fluxion_jobs", .module = bench_jobs.module("fluxion_jobs") },
            .{ .name = "c_api", .module = cApi(b, target, bench_optimize) },
        },
    });
    bench_lib.linkLibrary(core);
    const bench = b.addExecutable(.{ .name = "fluxion-vfs-bench", .root_module = b.createModule(.{
        .root_source_file = b.path("Tools/Bench/bench.zig"),
        .target = target,
        .optimize = bench_optimize,
        .imports = &.{.{ .name = "fluxion_vfs", .module = bench_lib }},
    }) });
    const run_bench = b.addRunArtifact(bench);
    run_bench.addPassthruArgs();
    b.step("bench", "Time reading, finding, packing and watching").dependOn(&run_bench.step);

    // zig build docs -> zig-out/docs
    const docs_lib = b.addLibrary(.{ .name = "fluxion-vfs", .root_module = mod });
    const install_docs = b.addInstallDirectory(.{
        .source_dir = docs_lib.getEmittedDocs(),
        .install_dir = .prefix,
        .install_subdir = "docs",
    });
    b.step("docs", "Generate API documentation into zig-out/docs").dependOn(&install_docs.step);

    addNative(b, target, optimize, core_optimize, core, test_step);
}

/// The C core as a library of its own, so it keeps its optimisation
/// whatever the module that links it is built as. It needs no C library.
fn coreLibrary(
    b: *std.Build,
    target: std.Build.ResolvedTarget,
    optimize: std.lang.Optimize,
    name: []const u8,
    linkage: std.builtin.LinkMode,
) *std.Build.Step.Compile {
    const static = linkage == .static;
    const m = b.createModule(.{
        .target = target,
        .optimize = optimize,
        .link_libc = !static and target.result.os.tag != .freestanding,
        .pic = true,
    });
    m.addIncludePath(b.path(core_dir));
    useFoundation(b, m);
    if (static or target.result.os.tag == .freestanding) m.addIncludePath(b.dependency("fluxion_foundation", .{}).path("Code/Foundation/Basics/freestanding"));
    m.addCSourceFile(.{ .file = b.path(core_dir ++ "Implementation/fluxion_vfs.c"), .flags = if (linkage == .dynamic) c_shared_flags else c_flags });
    const lib = b.addLibrary(.{ .name = name, .linkage = linkage, .root_module = m });
    lib.installHeader(b.path(core_dir ++ "fluxion_vfs.h"), "fluxion_vfs.h");
    lib.installHeader(b.dependency("fluxion_foundation", .{}).path("Code/Foundation/Basics/fluxion_basics.h"), "fluxion_basics.h");
    return lib;
}

/// The library's C API as Zig sees it: its header translated.
fn cApi(b: *std.Build, target: std.Build.ResolvedTarget, optimize: std.lang.Optimize) *std.Build.Module {
    const translate = b.addTranslateC(.{
        .root_source_file = b.path(core_dir ++ "fluxion_vfs.h"),
        .target = target,
        .optimize = optimize,
        .link_libc = target.result.os.tag != .freestanding,
    });
    translate.addIncludePath(b.path(core_dir));
    useFoundation(b, translate);
    return translate.createModule();
}

/// The C core for everything that is not Zig: a shared library (C#, C3,
/// anything with a C ABI), a static one, and the tests that use them.
fn addNative(
    b: *std.Build,
    target: std.Build.ResolvedTarget,
    optimize: std.lang.Optimize,
    core_optimize: std.lang.Optimize,
    static: *std.Build.Step.Compile,
    test_step: *std.Build.Step,
) void {
    const shared = coreLibrary(b, target, core_optimize, "fluxion_vfs", .dynamic);
    const native = b.step("native", "Build the C core as a shared and a static library, with its header");
    native.dependOn(&b.addInstallArtifact(static, .{}).step);
    native.dependOn(&b.addInstallArtifact(shared, .{}).step);
    b.getInstallStep().dependOn(native);

    // zig build test-native: the C API from C.
    const c_test_mod = b.createModule(.{ .target = target, .optimize = optimize, .link_libc = true });
    c_test_mod.addIncludePath(b.path(core_dir));
    useFoundation(b, c_test_mod);
    c_test_mod.addCSourceFile(.{ .file = b.path(test_dir ++ "native_c.c"), .flags = c_flags });
    c_test_mod.linkLibrary(static);
    const c_test = b.addExecutable(.{ .name = "fluxion-vfs-c-tests", .root_module = c_test_mod });
    const run_c_test = b.addRunArtifact(c_test);
    run_c_test.expectExitCode(0);
    const native_tests = b.step("test-native", "Run the C API tests");
    native_tests.dependOn(&run_c_test.step);
    test_step.dependOn(native_tests);

    // zig build test-managed: the C# layer against the shared library.
    const dotnet = b.option([]const u8, "dotnet", "Path to the .NET SDK's dotnet") orelse "dotnet";
    const managed = b.addSystemCommand(&.{ dotnet, "run", "--project" });
    managed.addFileArg(b.path(test_dir ++ "Fluxion.Vfs.Tests/Fluxion.Vfs.Tests.csproj"));
    managed.addArgs(&.{ "--configuration", "Release" });
    managed.addDirectoryArg2(shared.getEmittedBin().dirname(), .{ .prefix = "--property:FluxionVfsNativeDir=", .make_absolute = true });
    b.step("test-managed", "Run the C# layer's tests (.NET 10)").dependOn(&managed.step);

    // zig build test-c3: the C3 module's tests, against the static library.
    const c3c = b.option([]const u8, "c3c", "Path to the C3 compiler (c3c)") orelse "c3c";
    const c3 = b.addSystemCommand(&.{ c3c, "compile-test", "--test-quiet" });
    c3.addFileArg2(b.path(core_dir ++ "C3/fluxion_vfs.c3"), .{ .make_absolute = true });
    c3.addFileArg2(b.path(test_dir ++ "fluxion_vfs_test.c3"), .{ .make_absolute = true });
    c3.addArg("-l");
    c3.addFileArg2(static.getEmittedBin(), .{ .make_absolute = true });
    c3.addArg("--obj-out");
    _ = c3.addOutputDirectoryArg2("c3-obj", .{ .make_absolute = true });
    c3.addArg("-o");
    _ = c3.addOutputFileArg2("fluxion-vfs-c3-tests", .{ .make_absolute = true });
    const c3_scratch = b.addWriteFiles();
    _ = c3_scratch.add("README", "c3c working directory");
    c3.setCwd(c3_scratch.getDirectory());
    b.step("test-c3", "Run the C3 module's tests").dependOn(&c3.step);
}

/// fluxion_basics.h and fluxion_test.h from the Fluxion Foundation, and
/// fluxion_text.h, whose UTF-8 and path functions the C core uses inline.
fn useFoundation(b: *std.Build, m: anytype) void {
    const foundation = b.dependency("fluxion_foundation", .{});
    m.addIncludePath(foundation.path("Code/Foundation/Basics"));
    m.addIncludePath(foundation.path("Code/Foundation/Testing"));
    m.addIncludePath(b.dependency("fluxion_text", .{}).path("Code/Foundation/Strings"));
}
