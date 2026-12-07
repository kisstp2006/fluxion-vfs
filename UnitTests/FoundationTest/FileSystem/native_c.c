/* SPDX-License-Identifier: BSD-2-Clause */
/* The C API from C: paths normalized and refused as the Zig module does, and
   a pack's framing written and read back. */
#include "fluxion_test.h"
#include "fluxion_vfs.h"

#include <string.h>

static fx_vfs_status norm(const char *in, fx_vfs_rules rules, char *out) {
    size_t w = 0;
    fx_vfs_status st = fx_vfs_path_normalize((uint8_t *)out, FX_VFS_PATH_MAX, (const uint8_t *)in, strlen(in), rules, &w);
    out[st == FX_VFS_OK ? w : 0] = 0;
    return st;
}

static int is(const char *in, const char *want) {
    char out[FX_VFS_PATH_MAX + 1];
    return norm(in, FX_VFS_PORTABLE, out) == FX_VFS_OK && strcmp(out, want) == 0;
}

int main(void) {
    char out[FX_VFS_PATH_MAX + 1];
    FX_CHECK(fx_vfs_abi_version() == FX_VFS_ABI_VERSION);

    FX_CHECK(is("textures/ui/cursor.png", "textures/ui/cursor.png"));
    FX_CHECK(is("/textures/ui/cursor.png", "textures/ui/cursor.png"));
    FX_CHECK(is("textures//ui///cursor.png", "textures/ui/cursor.png"));
    FX_CHECK(is("textures/ui/../ui/cursor.png", "textures/ui/cursor.png"));
    FX_CHECK(is("./textures/./ui/cursor.png", "textures/ui/cursor.png"));
    FX_CHECK(is("textures\\ui/cursor.png/", "textures/ui/cursor.png"));
    FX_CHECK(is("ui/CONSOLE.png", "ui/CONSOLE.png"));
    FX_CHECK(is("ui/COM0.png", "ui/COM0.png"));

    FX_CHECK(norm("", FX_VFS_PORTABLE, out) == FX_VFS_EMPTY_PATH);
    FX_CHECK(norm("a/..", FX_VFS_PORTABLE, out) == FX_VFS_EMPTY_PATH);
    FX_CHECK(norm("../etc/passwd", FX_VFS_PORTABLE, out) == FX_VFS_ESCAPES_ROOT);
    FX_CHECK(norm("/../a", FX_VFS_PORTABLE, out) == FX_VFS_ESCAPES_ROOT);
    FX_CHECK(norm("a\xff" "b", FX_VFS_PORTABLE, out) == FX_VFS_NOT_UTF8);
    FX_CHECK(norm("textures/a:b.png", FX_VFS_PORTABLE, out) == FX_VFS_NOT_PORTABLE);
    FX_CHECK(norm("ui/nul.txt", FX_VFS_PORTABLE, out) == FX_VFS_NOT_PORTABLE);
    FX_CHECK(norm("trailing /a.png", FX_VFS_PORTABLE, out) == FX_VFS_NOT_PORTABLE);
    FX_CHECK(norm("ui/CON", FX_VFS_LAX, out) == FX_VFS_OK && strcmp(out, "ui/CON") == 0);

    uint8_t small[8];
    size_t w = 0;
    FX_CHECK(fx_vfs_path_normalize(small, sizeof small, (const uint8_t *)"textures/ui/cursor.png", 22, FX_VFS_PORTABLE, &w) ==
             FX_VFS_PATH_TOO_LONG);

    FX_CHECK(fx_vfs_path_is_normal((const uint8_t *)"a/b", 3, FX_VFS_PORTABLE));
    FX_CHECK(!fx_vfs_path_is_normal((const uint8_t *)"/a/b", 4, FX_VFS_PORTABLE));

    uint8_t head[FX_VFS_PACK_HEADER_SIZE], flags = 0;
    fx_vfs_pack_write_header(head, FX_VFS_PACK_SEALED, NULL, NULL);
    FX_CHECK(memcmp(head, "FXPK\x02\x01", 6) == 0);
    FX_CHECK(fx_vfs_pack_check_header(head, &flags) == FX_VFS_OK && flags == FX_VFS_PACK_SEALED);
    head[5] = 0x80;
    FX_CHECK(fx_vfs_pack_check_header(head, &flags) == FX_VFS_UNSUPPORTED_PACK);

    uint8_t foot[FX_VFS_PACK_FOOTER_SIZE] = {0};
    uint64_t at = 0;
    foot[FX_VFS_PACK_FOOTER_SIZE - 8] = 100;
    FX_CHECK(fx_vfs_pack_index_offset(foot, 300, &at) == FX_VFS_OK && at == 100);
    FX_CHECK(fx_vfs_pack_index_offset(foot, 150, &at) == FX_VFS_CORRUPT);

    FX_CHECK(fx_vfs_pack_chunk_count(0) == 0);
    FX_CHECK(fx_vfs_pack_chunk_count(FX_VFS_PACK_CHUNK_LEN) == 1);
    FX_CHECK(fx_vfs_pack_chunk_count(FX_VFS_PACK_CHUNK_LEN + 1) == 2);
    FX_CHECK(fx_vfs_pack_chunk_size(FX_VFS_PACK_CHUNK_LEN + 5, 1) == 5);
    return fx_test_result("fluxion_vfs C API");
}
