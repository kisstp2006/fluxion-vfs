// SPDX-License-Identifier: MIT OR Apache-2.0
// The C3 module over the C core. Run with `zig build test-c3 -Dc3c=<path to c3c>`.
module fluxion::foundation::vfs::tests;
import fluxion::foundation::vfs;
import std::core::test, std::io::path;

fn void one_path_has_one_spelling() @test
{
	char[vfs::PATH_MAX] buf;
	assert(vfs::normalize(&buf, "textures//ui/../ui/cursor.png")!! == "textures/ui/cursor.png");
	assert(vfs::normalize(&buf, "/textures/./ui/cursor.png/")!! == "textures/ui/cursor.png");
	assert(vfs::normalize(&buf, "ui/CON", LAX)!! == "ui/CON");
	assert(vfs::is_normal("a/b"));
	assert(!vfs::is_normal("a//b"));
	assert(vfs::glob_match("textures/**", "textures/ui/a.png"));
	assert(!vfs::glob_match("*.png", "ui/a.png"));
}

fn void what_is_refused() @test
{
	char[vfs::PATH_MAX] buf;
	test::@error(vfs::normalize(&buf, ""), vfs::EMPTY_PATH);
	test::@error(vfs::normalize(&buf, "../a"), vfs::ESCAPES_ROOT);
	test::@error(vfs::normalize(&buf, "ui/COM1.png"), vfs::NOT_PORTABLE);
	test::@error(vfs::normalize(&buf, "a:b"), vfs::NOT_PORTABLE);
	char[4] small;
	test::@error(vfs::normalize(&small, "textures"), vfs::PATH_TOO_LONG);
}

fn void pack_framing() @test
{
	char[vfs::PACK_HEADER_SIZE] head;
	vfs::write_header(&head, vfs::PACK_SIGNED);
	assert(vfs::check_header(&head)!! == vfs::PACK_SIGNED);
	head[4] = 9;
	test::@error(vfs::check_header(&head), vfs::UNSUPPORTED_PACK);

	char[vfs::PACK_FOOTER_SIZE] foot;
	foot[vfs::PACK_FOOTER_SIZE - 8] = 64;
	assert(vfs::index_offset(&foot, 1000)!! == 64);
	test::@error(vfs::index_offset(&foot, 100), vfs::UNSUPPORTED_PACK);
	foot[vfs::PACK_FOOTER_SIZE - 8] = 10;
	test::@error(vfs::index_offset(&foot, 1000), vfs::CORRUPT);
	assert(vfs::chunk_count(vfs::PACK_CHUNK_LEN * 2 + 1) == 3);
	assert(vfs::chunk_size(vfs::PACK_CHUNK_LEN * 2 + 1, 2) == 1);
}

char[100000] big = { [0..99999] = 'x' };

<* A pack of three, built into memory, sealed when a key is given. *>
fn char[] three(char* key = null)
{
	char[16] salt = { [0..15] = 7 };
	vfs::BuilderOptions o = { .seal_key = key, .salt = key ? &salt : null };
	vfs::Builder b = vfs::build(o)!!;
	defer b.destroy();
	b.add("ui/cursor.png", "pixels", STORE)!!;
	b.add("data/items.json", "{\"items\": []}")!!;
	b.add("levels/big.level", &big, DEFLATE)!!;
	test::@error(b.add("ui/cursor.png", "again"), vfs::DUPLICATE_PATH);
	b.finish()!!;
	return b.take()!!;
}

fn void packs_built_and_read() @test
{
	char[] bytes = three();
	defer vfs::free(bytes.ptr);
	vfs::Pack p = vfs::pack_from(bytes)!!;
	defer p.close();
	assert(p.len() == 3);
	assert(p[0].name() == "data/items.json");
	assert(p[p.find("levels/big.level")!!].size == 100000);
	assert((String)p.slice("ui/cursor.png")!! == "pixels");
	test::@error(p.find("nope"), vfs::NOT_FOUND);

	char[32] key = { [0..31] = 3 };
	char[] sealed = three(&key);
	defer vfs::free(sealed.ptr);
	test::@error(vfs::pack_from(sealed), vfs::KEY_NEEDED);
	vfs::Pack q = vfs::pack_from(sealed, { .key = &key })!!;
	defer q.close();
	assert(q.flags() & vfs::PACK_SEALED);
}

fn void a_table_over_a_pack_and_a_directory() @test
{
	char[] bytes = three();
	defer vfs::free(bytes.ptr);
	String dir = "fluxion-vfs-c3-test";
	// Fresh, whatever an earlier run left.
	@pool() { (void)path::rmtree(path::tnew(dir)); };
	(void)path::mkdir(dir);

	vfs::Vfs files = vfs::create()!!;
	defer files.destroy();
	files.mount_pack_bytes("", bytes)!!;
	files.mount_dir("", dir, { .writable = true })!!;

	char[] got = files.read("data/items.json")!!;
	assert((String)got == "{\"items\": []}");
	vfs::free(got.ptr);
	char[64] into;
	assert((String)files.read_into("ui/cursor.png", &into)!! == "pixels");
	test::@error(files.read("missing"), vfs::NOT_FOUND);

	// Written to the directory, which is on top.
	files.write("ui/cursor.png", "patched")!!;
	assert((String)files.read_into("ui/cursor.png", &into)!! == "patched");
	assert(files.stat("ui/cursor.png")!!.has_mtime);

	vfs::Names* names = files.list("ui/**")!!;
	assert(names.len() == 1 && (*names)[0] == "ui/cursor.png");
	vfs::free(names);
	names = files.list()!!;
	assert(names.len() == 3);
	vfs::free(names);

	vfs::Stream s = files.open("levels/big.level")!!;
	assert(s.size() == 100000);
	usz total;
	for (char[] piece = s.next()!!; piece.len; piece = s.next()!!) total += piece.len;
	assert(total == 100000);
	s.close();

	// What a watch sees: the patch going away shows the pack's file again.
	vfs::Watch w = vfs::watch()!!;
	defer w.destroy();
	w.set_settle(0);
	w.add("ui/cursor.png")!!;
	// The first poll finds it there.
	assert(w.poll(files)!![0].kind == ADDED);
	assert(w.poll(files)!!.len == 0);
	files.remove("ui/cursor.png")!!;
	vfs::Change[] changes;
	for (int i = 0; i < 1000 && !changes.len; i++) changes = w.poll(files)!!;
	assert(changes.len == 1 && changes[0].name() == "ui/cursor.png" && changes[0].kind == CHANGED);
	assert((String)files.read_into("ui/cursor.png", &into)!! == "pixels");
	@pool() { (void)path::rmtree(path::tnew(dir)); };
}
