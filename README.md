# Fluxion VFS

One namespace, whatever is behind it. A C core with a C ABI, a C3 module and a
thin C# layer over it; every language reads a path, a pack and a change the
same way, because there is only one implementation.

| Part | What it is |
| --- | --- |
| `fx_vfs` | The mount table, and the verbs: read, open, list, locate, write, remove. |
| `fx_vfs_dir` | A directory on disk, as a source. The only kind that can be written to. |
| `fx_vfs_pack` | One file holding many, as a source; `fx_vfs_builder` makes or rebuilds one, on every core. |
| `fx_vfs_stream` | An asset read a piece at a time, over whatever it is stored in. |
| `fx_vfs_map` | A file as memory: `mmap`, or a section object on Windows. |
| `fx_vfs_watch` | What changed since you last asked. |
| `fx_vfs_notify` | The kernel's word on whether anything did, so a poll can be skipped. |
| `fx_vfs_source` | What any of the above is, so a game can add its own. |
| `fx_vfs_path_*` | What a virtual path is, and what it is not. |

```c
fx_vfs *files;
fx_vfs_create(&files);
fx_vfs_mount_mapped_pack(files, FX_VFS_STR(""), FX_VFS_STR("assets.fxpk"), NULL, NULL); // what shipped
fx_vfs_mount_dir(files, FX_VFS_STR(""), FX_VFS_STR("patch"), NULL, NULL);                // what was patched
fx_vfs_dir_options save = {.writable = true};
fx_vfs_mount_dir(files, FX_VFS_STR("save"), FX_VFS_STR("saves"), &save, NULL);

uint8_t *bytes;
size_t size;
if (fx_vfs_read(files, FX_VFS_STR("ui/cursor.png"), 1 << 20, &bytes, &size) == FX_VFS_OK) {
    use(bytes, size);
    fx_vfs_free(bytes);
}
fx_vfs_destroy(files);
```

```c3
vfs::Vfs files = vfs::create()!;
defer files.destroy();
files.mount_pack("", "assets.fxpk", mapped: true)!;
files.mount_dir("", "patch")!;
char[] bytes = files.read("ui/cursor.png")!;
defer vfs::free(bytes);
```

```csharp
using var files = new VirtualFileSystem();
files.MountPack("", "assets.fxpk", mapped: true);
files.MountDirectory("", "patch");
byte[] bytes = files.Read("ui/cursor.png");
```

**A game asks for a path, not for a file.** Where the bytes came from is the
mount table's business, and changing it is the whole of what separates a
shipped build from a patched one, a modded one, or the one an artist is
working in. The loader above does not change at all.

**The last mount wins**, so "on top" means what it sounds like. `locate` says
which mount actually answered, for when the question is why.

**A path is one spelling.** `textures//ui/../ui/cursor.png` and
`textures/ui/cursor.png` are the same asset and normalize to the same bytes,
so a cache keyed on one does not miss on the other. Nothing climbs above the
root: `..` that would is an error, not a silent no-op.

**And a name that only works on one machine is refused on all of them.** A
colon, a trailing dot or space, a control byte, `CON` or `COM1` - Windows will
not take them, some of them it silently mangles instead, and Linux takes them
all. Refusing them everywhere means the bug turns up on the machine the asset
was authored on rather than on the machine the game shipped to.

**Case, too, where it is a trap.** Windows and macOS will open
`Textures/Cursor.png` when the file is called `textures/cursor.png`. A debug
build on those systems reads the directory and insists on the spelling asked
for, which is `Dir.Options.verify_case`.

**Nothing here allocates except through the allocator it is handed**, and a
lookup allocates nothing at all: the path is normalized into a stack buffer,
and the mounts are walked in place.

It knows nothing about what is in a file. Decoding a PNG is
[Fluxion Image](https://github.com/kisstp2006/fluxion-image), reading a save
is [Fluxion Data](https://github.com/kisstp2006/fluxion-data); this puts the
bytes in their hands.

## Three ways to read

```c
/* Whole. A texture, a sound, a level: most things. */
fx_vfs_read(files, FX_VFS_STR("ui/cursor.png"), 1 << 20, &bytes, &size);

/* Whole, into a buffer of your own: no allocation, and no copy from a
 * mapped pack but the one into the buffer. */
fx_vfs_read_into(files, FX_VFS_STR("ui/cursor.png"), buffer, sizeof buffer, &size);

/* A piece at a time. A video, a music track, anything that should not have
 * to fit in memory to be played. */
fx_vfs_stream *s;
fx_vfs_open(files, FX_VFS_STR("video/intro.ogv"), &s);
const uint8_t *piece;
size_t len;
while (fx_vfs_stream_next(s, &piece, &len) == FX_VFS_OK && len) play(piece, len);
fx_vfs_stream_close(s);
```

A stream works over whatever the asset is actually stored in: a file, a range
of a pack file, a slice of a mapped pack, or the deflated form of any of those.
`fx_vfs_stream_next` hands over the stream's own pieces with no copy - a
chunk, a mapped entry whole - and `fx_vfs_stream_read` fills a buffer of yours,
decoding straight into it when it has room. In C# a stream is a
`System.IO.Stream`, with `Next` beside it.

## Packs

```bash
zig build pack -- create assets.fxpk assets
zig build pack -- update assets.fxpk patch      # carry everything, replace what patch has
zig build pack -- list assets.fxpk
zig build pack -- extract assets.fxpk out
zig build pack -- create assets.fxpk assets --threads 0   # one thread, for comparison
zig build pack -- create assets.fxpk assets --key 64-hex-digits   # sealed
```

A pack is built once by a tool and read many times by a game, which is what
lets it answer a lookup with a binary search over an index already in memory,
and lets a watch skip it entirely.

```
FXPK                 four bytes, so a file that is not one is noticed at once
version              one byte: the container's own
flags                one byte: sealed, hidden, signed
reserved             two bytes of zero
salt                 sixteen bytes the keys of a sealed pack are drawn with
key check            sixteen bytes that tell a wrong key from a damaged pack
reserved             eight bytes of zero, to keep the blobs sixteen-aligned
blobs                every entry's chunks, in the order they were added
index                a fluxion-data document holding the entries
index tag            sixteen bytes: the index's seal, zero when it is in the clear
signature            sixty-four bytes over header, index and tag, zero when unsigned
index offset         eight bytes, little endian: the last eight in the file
```

**The index is a fluxion-data document**, which is where its schema
fingerprint comes from. Add a field to an entry and every pack written by the
old build says `FX_VFS_UNSUPPORTED_PACK` rather than being read as something it
is not - and the check costs nothing, because it is eight bytes that were
going to be read anyway.

**The offset is at the end, not the front.** A packer that wrote the index
first would have to know every compressed size before compressing anything,
and so would have to hold the whole pack in memory. Blobs as they arrive and
the index after them means a pack of any size is built with one entry in
memory at a time.

**Compression is kept only when it pays.** `FX_VFS_AUTO` deflates an entry and keeps
the result only if it saved at least a sixteenth; below that the decompression
on every load is not worth the bytes, and a stored entry can be read straight
out of a mapped pack. The tool stores `.png`, `.ogg` and the rest of the
already-compressed extensions without trying.

**An entry is stored in chunks of 64 KiB**, each compressed on its own and
each with a check in the index: the first half of the SHA-256 of its stored
bytes, checked on every read unless you turn it off. A stream works one chunk
out at a time, so it holds 64 KiB however large the entry, and a damaged chunk
stops it where it lies.

**A sealed pack keeps its contents from anyone without the key.** Every chunk
is AES-256-GCM, and its tag is its check. The nonce is the entry's number and
the chunk's, and the entry's path is associated data, so a chunk cannot be
moved within an entry or to another one without the seal breaking. The key you
give is never used as it is: the pack draws its own keys from it and the salt
with HKDF, so no two packs share one, and a sixteen-byte key check in the
header tells `FX_VFS_WRONG_KEY` from damage. A **hidden** pack seals its index
too, so not even the names can be read; that is the default, and
`fx_vfs_builder_options.show_index` turns it off.

```c
uint8_t salt[16];
fresh_random(salt, sizeof salt);
fx_vfs_builder_options o = {.seal_key = key, .salt = salt};
fx_vfs_builder_create_file(FX_VFS_STR("assets.fxpk"), &o, &builder);
/* ... */
fx_vfs_pack_options po = {.key = key};
fx_vfs_pack_open(FX_VFS_STR("assets.fxpk"), &po, &pack);
```

**A signed pack can be refused once it has changed.** `sign_seed`
takes an Ed25519 seed and signs the header, the index and the index's tag.
The index holds every chunk's check, so the signature covers every byte, and a
reader given `signed_by` refuses a pack that anyone without the private
key has touched with `FX_VFS_NOT_SIGNED`.

None of this keeps a pack from the program that opens it: the key has to be
wherever the pack is read. Sealing keeps the contents from archive tools and
casual copying, not from someone who takes the key out of that program.

**A pack can be opened three ways.** `fx_vfs_pack_map` maps the file whole and lets the
kernel page it in as it is touched - the fastest open for a large pack, and
the only way an entry stored in the clear and uncompressed can be handed out as
a slice of the file with no copy, which is `fx_vfs_pack_slice`. `fx_vfs_pack_open`
keeps the file open, holds the index, and reads each entry from where it lies,
for a target that cannot map. `fx_vfs_pack_from_bytes` is for a pack already in
memory, embedded or otherwise. `fx_vfs_pack_open_region`, and
`fx_vfs_mount_pack_region`, open a
pack that is only part of a file: one written onto the end of a program, or
stored as it is inside an archive. Every offset in a pack is 64 bits, so a
pack of its own has no size limit.

**A pack is built on every core.** Deflating and sealing are nearly the whole
cost of building one and each entry is independent of every other, so
`fx_vfs_builder_add_all` prepares them on a [Fluxion Jobs](https://github.com/kisstp2006/fluxion-jobs)
scheduler and writes them in order afterwards. The pack is byte for byte the
one `add` in a loop would have written - the tests check exactly that, against
both a threaded scheduler and one with no workers at all.

**Changing a pack is rebuilding it**, and `fx_vfs_builder_options.from` makes that cheap:
it starts a new pack from an old one, carries every entry across as it was
stored - never decompressed and compressed again, and between two seals only
opened and sealed again - and lets you take some out and put some in. What it
will not do is pretend to update in place, because
that would mean moving every blob after the one that changed and rewriting the
index anyway.

## Hot reload

```c
fx_vfs_watch *watch;
fx_vfs_watch_create(&watch);
fx_vfs_watch_add(watch, FX_VFS_STR("textures/ui/cursor.png"));
fx_vfs_watch_add_glob(watch, FX_VFS_STR("shaders/**"));

const fx_vfs_change *changes;
size_t count;
fx_vfs_watch_poll(watch, files, &changes, &count);
for (size_t i = 0; i < count; i++)
    changes[i].kind == FX_VFS_REMOVED ? drop(changes[i].path, changes[i].len) : reload(changes[i].path, changes[i].len);
```

**A change is reported once it has stopped happening.** An editor saving a PNG
truncates the file, writes it, and closes it; a watcher that fired on the first
thing it noticed would hand the loader half a picture. A path that moved is
held back until it has held still for a tenth of a second. The cost is a reload
a tenth of a second late, which nobody notices, against a decoder error every
second or third save, which everybody does.

**Which mount answered is part of what changed.** Mount a patch over a pack and
the bytes behind a path are different bytes, though nothing on either disk was
touched. A watch comparing only timestamps would miss it.

**A pack is never polled**, because it reports no modification time: it has
none.

**The kernel can say when there is nothing to look at.** A poll is a stat per
watched path, which is under a millisecond for hundreds and not for tens of
thousands. Give the watch a notify - `ReadDirectoryChangesW` on Windows,
`inotify` on Linux - and a poll on a quiet frame does nothing at all, and one
after a save looks again only at the paths the kernel named:

```c
fx_vfs_notify *notify;
fx_vfs_notify_create(&notify);
fx_vfs_notify_add(notify, FX_VFS_STR("assets")); /* the same path given to fx_vfs_mount_dir */
fx_vfs_watch_use_notify(watch, notify);
```

The kernel's word is taken only where it is plain: a file written in place is
that file, and anything else - a rename, a new directory, a buffer that
overflowed - is "look at everything". The stats remain the source of truth for
what changed and whether it settled. A mount changing is not something the
kernel can know, and is seen anyway, because the mount table counts its own
changes. On a target with neither API, `fx_vfs_notify_supported` is false and
the watch polls as before.

## Speed

`zig build bench` times every verb. Against the Zig implementation this one
replaced, on one core of a Ryzen 7 3750H, median of the better of two runs:

| | this | before |
| --- | --- | --- |
| 2000 small files from a mapped pack | 12.4 ms | 20.3 ms |
| 16 MiB from a pack, deflated, checked | 18.9 ms | 31.5 ms |
| 16 MiB read whole from a directory | 2.5 ms | 7.1 ms |
| 2000 small files through three mounts | 48.4 ms | 77.5 ms |
| open and close 2000 entries of a mapped pack | 0.93 ms | 4.66 ms |
| list 2016 paths over a pack and two directories | 0.60 ms | 1.02 ms |
| locate a path missing from every mount | 17.9 us | 23.2 us |
| build a pack of 2016 files, deflated | 222 ms | 343 ms |
| a quiet poll of 2000 watched files, with notify | 22 ns | 1.5 us |
| a write seen by a watch, with notify | 0.8 ms | 168 ms |

## Install

```bash
zig build native      # zig-out: fluxion_vfs (shared), fluxion_vfs_static, and fluxion_vfs.h
```

A C or C3 program links `fluxion_vfs_static` with `fluxion_data_static` and
`fluxion_jobs_static`, or the shared `fluxion_vfs` with `FX_VFS_SHARED`
defined. The C# layer, `Fluxion.Vfs`, loads the shared library from beside
the program; its project copies it from `zig-out` there.

Four libraries come with it, fetched by the build and needing nothing from
you: [Fluxion Foundation](https://github.com/kisstp2006/fluxion-foundation)
for SHA-256, AES-GCM, Ed25519 and deflate,
[Fluxion Text](https://github.com/kisstp2006/fluxion-text) for path
normalizing and glob matching,
[Fluxion Data](https://github.com/kisstp2006/fluxion-data) for the pack index
and the schema fingerprint that dates it, and
[Fluxion Jobs](https://github.com/kisstp2006/fluxion-jobs) for building a pack
on more than one core. Nothing but `fx_vfs_builder_add_all` touches the last
one, and a null scheduler makes it a plain loop.

## Where it sits

`MIT OR Apache-2.0`, at your option, as every Fluxion library is.

## The tests

Everything needs a real disk or a real pack: paths a mount table must refuse,
shadowing between mounts, a listing that is a set rather than a
concatenation, a save that has nowhere to go, a stream read 777 bytes at a
time from every kind of place, a rebuilt pack whose carried entry kept its
stored size and checks, a pack of six hundred entries built one at a time and
on every core and compared byte for byte, and a watch that hears about a
write through the kernel.

The pack tests are mostly about what a pack is not - a wrong magic, a version
from the future, a flag this build does not know, an index offset past the end
of the file, a flipped byte caught by the check. The sealed ones are about
what a pack gives away: no contents and no names without the key, a missing
key and a wrong one told apart, a damaged chunk and a damaged index both
refused, a signature that fails for another signer. Reference packs written
by the earlier implementation are in `Data/UnitTests/FileSystem/` and are read
back to the same bytes, plain, sealed, hidden and signed, so a pack shipped
before is a pack read now. The watch tests drive the settle window from both
sides: a change held back for an hour, and the same change reported once when
the wait is over.

| Folder | What is in it |
| --- | --- |
| `Code/Foundation/FileSystem/` | The C header and core (`Implementation/`, with `Win/` and `Posix/`), the C3 module (`C3/`) and the C# layer (`Managed/Fluxion.Vfs/`). |
| `UnitTests/FoundationTest/FileSystem/` | The C, C3 and C# tests. |
| `Data/UnitTests/FileSystem/` | Reference packs. |
| `Tools/Bench/` | The benchmark. |
| `Tools/Pack/` | The packer. |

## Build

```bash
zig build test        # the C tests
zig build pack        # the packer: create, update, list, extract
zig build bench       # reading, finding, packing and watching timed; -- --out vfs.json writes fluxion-bench-v1
zig build native      # the C core as a shared and a static library, with its header
zig build test-c3 -Dc3c=<c3c>   # the C3 module
zig build test-managed         # the C# layer (.NET 10)
```

On an x86-64 computer it is built for processors with AVX2 and FMA (x86-64-v3),
whichever computer that is. `-Dcpu=` names another, `-Dcpu=native` its own; with
`-Dtarget=` alone it is the plainest of that kind.

## Licence

`MIT OR Apache-2.0`, at your option. See [LICENSE-MIT](LICENSE-MIT) and [LICENSE-APACHE](LICENSE-APACHE).
