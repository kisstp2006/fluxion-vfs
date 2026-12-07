// SPDX-License-Identifier: BSD-2-Clause
// The C3 module: paths as the Zig module normalizes them, and a pack's
// framing. Run with `zig build test-c3 -Dc3c=<path to c3c>`.
module fluxion::foundation::vfs::tests;
import fluxion::foundation::vfs;
import std::core::test;

fn void one_path_has_one_spelling() @test
{
	char[vfs::PATH_MAX] buf;
	assert(vfs::normalize(&buf, "textures//ui/../ui/cursor.png")!! == "textures/ui/cursor.png");
	assert(vfs::normalize(&buf, "/textures/./ui/cursor.png/")!! == "textures/ui/cursor.png");
	assert(vfs::normalize(&buf, "ui/CON", vfs::LAX)!! == "ui/CON");
	assert(vfs::is_normal("a/b"));
	assert(!vfs::is_normal("a//b"));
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
