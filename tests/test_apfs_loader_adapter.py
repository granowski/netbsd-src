import pathlib
import struct
import subprocess
import sys
import tempfile
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]


class GeometryTest(unittest.TestCase):
    def test_adapter_bounds_seek_and_eof(self):
        sys.path.insert(0, str(ROOT / "tests"))
        from test_apfs_boot_checkpoint import container, checkpoint
        from test_apfs_boot_volume import fixture
        from test_apfs_boot_file import key, inode_value
        from test_apfs_boot_path import directory, drec
        from test_apfs_boot_tree import node, seal

        base = ROOT / "sys/lib/libsa"
        source = (base / "apfs.c").read_text().replace('#include "stand.h"', '')
        code = r'''
#include <sys/types.h>
#include <sys/stat.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <errno.h>
#include <assert.h>
#include "saioctl.h"
#define __compactcall
#define FS_DEF(x)
#define F_READ 1
#define DEV_IOCTL(d) ((d)->ioctl)
#define DEV_STRATEGY(d) ((d)->strategy)
struct open_file;
struct devsw { int (*ioctl)(struct open_file *, unsigned long, void *);
    int (*strategy)(void *, int, int64_t, size_t, void *, size_t *); };
struct open_file { int f_flags; struct devsw *f_dev; void *f_devdata, *f_fsdata; };
static const char *fsmod;
static void *alloc(size_t n) { return malloc(n); }
static void dealloc(void *p, size_t n) { (void)n; free(p); }
''' + source + r'''
static unsigned reads;
static unsigned char disk[409600];
static int strategy(void *p, int rw, int64_t sector, size_t n, void *buf, size_t *done) {
    (void)p; (void)rw; reads++;
    if (sector < 0 || (uint64_t)sector * 512 + n > sizeof(disk)) return EIO;
    if (memcpy(buf, disk + sector * 512, n) != buf) return EIO;
    *done = n; return 0;
}
static int no_geometry(struct open_file *f, unsigned long op, void *p) {
    (void)f; (void)op; (void)p; return EIO;
}
static int geometry(struct open_file *f, unsigned long op, void *p) {
    struct saio_geometry *g = p; (void)f;
    if (op != SAIOGEOMETRY) return EINVAL;
    g->sectors = 800; g->sector_size = 512; return 0;
}
int main(int argc, char **argv) {
    struct devsw dev = { no_geometry, strategy };
    struct open_file f = { F_READ, &dev, NULL, NULL };
    struct apfs_file a = { .file = &f, .geometry = { 8, 512 }, .extent = 4096,
        .block_size = 4096, .inode = { 1, 100 } };
    char buf[4096]; size_t resid; struct stat st; FILE *image;
    assert(argc == 3);
    image = fopen(argv[1], "rb"); assert(image != NULL);
    assert(fread(disk, 1, sizeof(disk), image) == sizeof(disk));
    assert(fclose(image) == 0);
    assert(apfs_open("file", &f) == EIO && f.f_fsdata == NULL);
    f.f_flags = 3;
    assert(apfs_open("file", &f) == EINVAL && f.f_fsdata == NULL);
    f.f_flags = F_READ;
    assert(apfs_device_read(&a, 0, buf, sizeof(buf)) == 0 && reads == 1);
    assert(apfs_device_read(&a, 512, buf, sizeof(buf)) == EIO && reads == 1);
    assert(apfs_device_read(&a, 1, buf, 512) == EIO && reads == 1);
    f.f_fsdata = &a;
    assert(apfs_seek(&f, -1, SEEK_END) == 99);
    assert(apfs_seek(&f, 2, SEEK_CUR) == 101);
    assert(apfs_seek(&f, -102, SEEK_CUR) == -1 && a.offset == 101);
    assert(apfs_seek(&f, INT64_MAX, SEEK_CUR) == -1 && a.offset == 101);
    assert(apfs_stat(&f, &st) == 0 && st.st_size == 100 && S_ISREG(st.st_mode));
    assert(apfs_read(&f, buf, 0, &resid) == 0 && resid == 0);
    f.f_fsdata = NULL; dev.ioctl = geometry;
    assert(apfs_open("/root/.Spotlight-V100", &f) == 0);
    assert(apfs_stat(&f, &st) == 0 && st.st_size == 4106);
    assert(apfs_seek(&f, 4090, SEEK_SET) == 4090);
    assert(apfs_read(&f, buf, 20, &resid) == 0 && resid == 4);
    for (int i = 0; i < 6; i++) assert(buf[i] == 17);
    for (int i = 6; i < 16; i++) assert(buf[i] == 34);
    assert(apfs_read(&f, buf, 20, &resid) == 0 && resid == 20);
    assert(apfs_close(&f) == 0 && f.f_fsdata == NULL);
    assert(apfs_open("/missing", &f) == ENOENT && f.f_fsdata == NULL);
    image = fopen(argv[2], "rb"); assert(image != NULL);
    assert(fread(disk, 1, sizeof(disk), image) == sizeof(disk));
    assert(fclose(image) == 0);
    assert(apfs_open("/root/.Spotlight-V100", &f) == EOPNOTSUPP);
    assert(f.f_fsdata == NULL);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(dir=ROOT / "tests") as tmp:
            path = pathlib.Path(tmp)
            (path / "adapter.c").write_text(code)
            blocks = container()
            nx, volume_blocks = fixture()
            nx[104:128] = blocks[0][104:128]
            seal(nx)
            blocks[0] = nx
            checkpoint(blocks, 0, 5, 20)
            for index, block in volume_blocks.items():
                blocks[index] = block
            records = [
                (key(2, 3), directory()),
                (drec(2, b'root', 0xb671e405), struct.pack('<QQH', 256, 0, 4)),
                (key(42, 8, struct.pack('<Q', 0)), struct.pack('<QQQ', 8192, 30, 0)),
                (key(256, 3), directory()),
                (drec(256, b'.Spotlight-V100', 0xb2b7e010), struct.pack('<QQH', 300, 0, 8)),
                (key(300, 3), inode_value()),
            ]
            blocks[15] = node(60, 0, records, True)
            struct.pack_into('<Q', blocks[15], 16, 2)
            seal(blocks[15])
            blocks[30], blocks[31] = bytes([17]) * 4096, bytes([34]) * 4096
            (path / "disk.img").write_bytes(b''.join(blocks))
            struct.pack_into('<Q', blocks[12], 56, 1)
            seal(blocks[12])
            (path / "insensitive.img").write_bytes(b''.join(blocks))
            subprocess.run(["cc", "-std=c99", "-D_DEFAULT_SOURCE", "-Wall", "-Werror",
                            "-I", str(base), str(path / "adapter.c"),
                            *(str(base / (name + ".c")) for name in (
                                "apfs_probe", "apfs_checkpoint", "apfs_boot_omap",
                                "apfs_boot_tree", "apfs_boot_volume", "apfs_boot_file",
                                "apfs_boot_path")), "-o", str(path / "adapter")], check=True)
            subprocess.run([str(path / "adapter"), str(path / "disk.img"),
                            str(path / "insensitive.img")], check=True)

    def test_efi_partition_geometry(self):
        source = (ROOT / "sys/stand/efiboot/efiblock.c").read_text()
        source = source[source.index("int\nefi_block_ioctl("):]
        code = r'''
#include <stdint.h>
#include <stddef.h>
#include <errno.h>
#include <assert.h>
#include "saioctl.h"
typedef unsigned long u_long;
typedef unsigned int u_int;
#define EFI_BLOCK_PART_GPT 1
#define le64toh(x) (x)
struct media { uint64_t LastBlock; uint32_t BlockSize; };
struct bio { struct media *Media; };
struct efi_block_dev { struct bio *bio; };
struct efi_block_part { struct efi_block_dev *bdev; int type;
    struct { struct { uint64_t ent_lba_start, ent_lba_end; } ent; } gpt; };
struct open_file { void *f_devdata; };
''' + source + r'''
int main(void) {
    struct media m = { 999, 512 };
    struct bio bio = { &m };
    struct efi_block_dev dev = { &bio };
    struct efi_block_part part = { &dev, EFI_BLOCK_PART_GPT, {{40, 100}} };
    struct open_file f = { &part };
    struct saio_geometry g = { 7, 9 };
    assert(efi_block_ioctl(&f, SAIOGEOMETRY, &g) == 0);
    assert(g.sectors == 61 && g.sector_size == 512);
    part.gpt.ent.ent_lba_end = 1000;
    assert(efi_block_ioctl(&f, SAIOGEOMETRY, &g) == EINVAL);
    assert(g.sectors == 61 && g.sector_size == 512);
    part.gpt.ent.ent_lba_end = 39;
    assert(efi_block_ioctl(&f, SAIOGEOMETRY, &g) == EINVAL);
    part.gpt.ent.ent_lba_end = 100;
    m.BlockSize = 0;
    assert(efi_block_ioctl(&f, SAIOGEOMETRY, &g) == EINVAL);
    m.BlockSize = 512; m.LastBlock = UINT64_MAX;
    part.gpt.ent.ent_lba_end = UINT64_MAX / 512;
    assert(efi_block_ioctl(&f, SAIOGEOMETRY, &g) == EINVAL);
    part.type = 0;
    assert(efi_block_ioctl(&f, SAIOGEOMETRY, &g) == EINVAL);
    assert(efi_block_ioctl(&f, SAIOGEOMETRY, NULL) == EINVAL);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(dir=ROOT / "tests") as tmp:
            path = pathlib.Path(tmp)
            (path / "geometry.c").write_text(code)
            subprocess.run(["cc", "-std=c99", "-Wall", "-Werror",
                            "-I", str(ROOT / "sys/lib/libsa"),
                            str(path / "geometry.c"), "-o", str(path / "geometry")],
                           check=True)
            subprocess.run([str(path / "geometry")], check=True)


if __name__ == "__main__":
    unittest.main()