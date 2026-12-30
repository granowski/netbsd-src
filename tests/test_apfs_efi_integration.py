import pathlib
import subprocess
import tempfile
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]
EFI = ROOT / "sys/stand/efiboot"


class IntegrationTest(unittest.TestCase):
    def test_partition_discovery(self):
        source = (EFI / "efiblock.c").read_text()
        start = source.index("static const struct {\n\tstruct uuid guid;")
        end = source.index("\nstatic int\nefi_block_find_partitions_gpt(", start)
        code = r'''
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <sys/queue.h>
typedef uint32_t UINT32;
struct uuid { uint32_t a; uint16_t b, c; uint8_t d, e, f[6]; };
#define GPT_ENT_TYPE_APPLE_APFS {0x7c3457ef,0,0x11aa,0xaa,0x11,{0,0x30,0x65,0x43,0xec,0xac}}
#define GPT_ENT_TYPE_NETBSD_FFS {1}
#define GPT_ENT_TYPE_NETBSD_LFS {2}
#define GPT_ENT_TYPE_NETBSD_RAIDFRAME {3}
#define GPT_ENT_TYPE_NETBSD_CCD {4}
#define GPT_ENT_TYPE_NETBSD_CGD {5}
#define GPT_ENT_TYPE_MS_BASIC_DATA {6}
#define GPT_ENT_TYPE_EFI {7}
enum { FS_UNUSED, FS_BSDFFS, FS_BSDLFS, FS_RAID, FS_CCD, FS_CGD, FS_MSDOS };
#define MAXPARTITIONS 16
#define RF_PROTECTED_SECTORS 64
#define EFI_BLOCK_PART_GPT 1
#define le64toh(x) (x)
#define __arraycount(x) (sizeof(x) / sizeof((x)[0]))
typedef struct gpt_ent { uint8_t ent_type[16], ent_guid[16]; uint64_t ent_lba_start, ent_lba_end; } gpt_ent;
struct gpt_hdr { uint64_t hdr_lba_start, hdr_lba_end; };
struct media { uint64_t LastBlock; };
struct bio { struct media *Media; };
struct efi_block_part;
struct efi_block_dev { struct bio *bio; TAILQ_HEAD(, efi_block_part) partitions; };
struct efi_block_part { int index, type; struct efi_block_dev *bdev; struct { int fstype; struct gpt_ent ent; } gpt; uint8_t hash[16]; TAILQ_ENTRY(efi_block_part) entries; };
static void *alloc(size_t n) { void *p = calloc(1, n); assert(p); return p; }
'''
        code += source[start:end]
        code += r'''
int main(void) {
    struct media m = { 999 }; struct bio bio = { &m };
    struct efi_block_dev dev = { .bio = &bio };
    struct gpt_hdr hdr = { 34, 966 };
    struct gpt_ent ent = { .ent_lba_start = 40, .ent_lba_end = 100 };
    const uint8_t apfs[16] = { 0xef, 0x57, 0x34, 0x7c, 0, 0, 0xaa, 0x11,
        0xaa, 0x11, 0, 0x30, 0x65, 0x43, 0xec, 0xac };
    TAILQ_INIT(&dev.partitions);
    memcpy(ent.ent_type, apfs, 16);
    assert(efi_block_find_partitions_gpt_entry(&dev, &hdr, &ent, 2) == 0);
    struct efi_block_part *p = TAILQ_FIRST(&dev.partitions);
    assert(p && p->index == 2 && p->gpt.fstype == FS_UNUSED);
    assert(efi_block_gpt_is_apfs(&p->gpt.ent));
    assert(efi_block_find_partitions_gpt_entry(&dev, &hdr, &ent, 16) == 0);
    ent.ent_lba_end = 1000;
    assert(efi_block_find_partitions_gpt_entry(&dev, &hdr, &ent, 3) == 0);
    ent.ent_lba_end = 39;
    assert(efi_block_find_partitions_gpt_entry(&dev, &hdr, &ent, 3) == 0);
    ent.ent_lba_end = 100; ent.ent_type[0] ^= 1;
    assert(efi_block_find_partitions_gpt_entry(&dev, &hdr, &ent, 3) == 0);
    assert(TAILQ_NEXT(p, entries) == NULL);
    free(p);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(dir=ROOT / "tests") as tmp:
            path = pathlib.Path(tmp)
            (path / "test.c").write_text(code)
            subprocess.run(["cc", "-std=c99", str(path / "test.c"), "-o", str(path / "test")], check=True)
            subprocess.run([str(path / "test")], check=True)

    def test_registration_order(self):
        conf = (EFI / "conf.c").read_text()
        table = conf.split("struct fs_ops file_system[] = {", 1)[1].split("};", 1)[0]
        names = [line.strip() for line in table.splitlines() if "FS_OPS(" in line]
        self.assertEqual(names, ["FS_OPS(null),", "FS_OPS(ffsv1),", "FS_OPS(ffsv2),", "FS_OPS(dosfs),", "FS_OPS(cd9660),", "FS_OPS(apfs),"])
        self.assertIn("#ifdef EFIBOOT_APFS", table)


if __name__ == "__main__":
    unittest.main()