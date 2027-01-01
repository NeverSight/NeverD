"""Exercise Android logical partitions without mounting filesystems or running tools."""
from contextlib import redirect_stderr, redirect_stdout
import hashlib
import io
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import linux_module_package as package
from linux_sparse import SparseImage
from linux_super import SuperImage
import prepare_linux_modules as cli


PAGE = 4096


def checked(raw, offset):
    return raw[:offset] + hashlib.sha256(raw).digest() + raw[offset + 32:]


def super_image(minor=2, *, edit=None):
    """Two slots. The primary has reversed, nonadjacent ranges and a zero extent."""
    geom = checked(struct.pack("<II32sIII", 0x616C4467, 52, b"", PAGE, 2, PAGE), 8)
    size = 14 * PAGE
    raw = bytearray(size)
    for index in (1, 2):
        raw[index * PAGE:index * PAGE + len(geom)] = geom

    for slot in range(2):
        part = struct.Struct("<36s4I")
        linear = struct.Struct("<QIQI")
        rows = [
            [part.pack(b"system_dlkm_a", 1, 0, 3, 0),
             part.pack(b"vendor_dlkm", 3, 3, 1, 0),
             part.pack(b"empty", 0, 4, 0, 0),
             part.pack(b"offline", 8 if minor else 1, 4, 1, 0)],
            [linear.pack(8, 0, 80, 0), linear.pack(8, 1, 0, 0), linear.pack(8, 0, 64, 0),
             linear.pack(8, 0, 88, 0), linear.pack(8, 0, 96, 0)],
            [struct.pack("<36sIQ", b"main", 1, 0)],
            [struct.pack("<QIIQ36sI", 64, PAGE, 0, size, b"super", 0)]]
        if edit:
            edit(rows)
        data = descriptors = b""
        for table in rows:
            descriptors += struct.pack("<3I", len(data), len(table), len(table[0]))
            data += b"".join(table)
        length = 256 if minor >= 2 else 128
        prefix = struct.pack("<IHHI32sI32s", 0x414C5030, 10, minor, length, b"", len(data),
                             hashlib.sha256(data).digest())
        meta = checked((prefix + descriptors).ljust(length, b"\0"), 12) + data
        for page in (3 + slot, 5 + slot):
            raw[page * PAGE:page * PAGE + len(meta)] = meta
    raw[10 * PAGE + 1080:10 * PAGE + 1082] = b"\x53\xef"
    raw[11 * PAGE + 1024:11 * PAGE + 1028] = b"\xe2\xe1\xf5\xe0"
    raw[8 * PAGE:9 * PAGE] = b"abcd" * (PAGE // 4)
    return raw


def sparse(raw):
    chunks = []
    crc = 0
    for off in range(0, len(raw), PAGE):
        page = raw[off:off + PAGE]
        crc = zlib.crc32(page, crc)
        kind, payload = 0xCAC1, page
        if not any(page):
            kind, payload = 0xCAC3, b""
        elif page == page[:4] * (PAGE // 4):
            kind, payload = 0xCAC2, page[:4]
        chunks.append(struct.pack("<HHII", kind, 0, 1, 12 + len(payload)) + payload)
        if off == 3 * PAGE:
            chunks.append(struct.pack("<HHIII", 0xCAC4, 0, 0, 16, crc))
    return (struct.pack("<I4H4I", 0xED26FF3A, 1, 0, 28, 12, PAGE, len(raw) // PAGE,
                        len(chunks), crc) + b"".join(chunks))


class SuperImageTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.source = self.root / "super.img"
        self.stage = self.root / "stage"

    def open(self, *names, **options):
        return package.module_package(self.source, "lib/modules", self.stage, 8,
                                      partitions=names, **options)

    def test_slot_suffixes_are_applied_only_to_marked_names(self):
        for minor in (0, 1, 2):
            for slot, suffix in enumerate(("_a", "_b")):
                for backup in (False, True):
                    info = SuperImage(io.BytesIO(super_image(minor)), slot, backup).manifest()
                    self.assertEqual(info["version"], f"10.{minor}")
                    self.assertEqual(info["metadata_slot"], slot)
                    self.assertEqual(info["metadata_copy"], "backup" if backup else "primary")
                    self.assertEqual(info["partitions"][0],
                                     {"name": "system_dlkm_a", "group": "main" + suffix,
                                      "attributes": 1, "size": 3 * PAGE, "extents": 3})
                    self.assertEqual(info["partitions"][1]["name"], "vendor_dlkm" + suffix)

    def test_raw_and_sparse_only_stage_requested_sources(self):
        raw = super_image()
        for index, image in enumerate((raw, sparse(raw))):
            self.source.write_bytes(image)
            with patch.object(package, "Partition") as reader:
                reader.return_value.entries.side_effect = [
                    [("core.ko", 4)], [("leaf.ko", 5)]]
                with self.open("system_dlkm_a", "vendor_dlkm_a") as files:
                    self.assertEqual(set(files.index), {"core", "leaf"})
                    self.assertEqual(set(files.primary), {"core"})
                    (system, ext, timeout), (vendor, erofs, _) = [call.args for call in reader.call_args_list]
                    self.assertEqual((ext, erofs, timeout), (False, True, 8))
                    self.assertEqual(system.read_bytes(),
                                     raw[10 * PAGE:11 * PAGE] + bytes(PAGE) + raw[8 * PAGE:9 * PAGE])
                    self.assertEqual(vendor.read_bytes(), raw[11 * PAGE:12 * PAGE])
                self.assertFalse(system.exists() or vendor.exists())
                self.assertEqual(self.source.read_bytes(), image)
                self.assertEqual(SuperImage(io.BytesIO(image)).manifest()["sparse"], bool(index))
                self.stage.rmdir()

    def test_sparse_reads_unaligned_fill_and_cross_chunk_boundaries(self):
        raw = super_image()
        image = SparseImage(io.BytesIO(sparse(raw)), len(raw), 32)
        for offset, length in ((0, 0), (PAGE - 1, 5), (8 * PAGE + 1, 317),
                               (7 * PAGE + 23, 6 * PAGE), (len(raw), 0)):
            self.assertEqual(image.read_at(offset, length), raw[offset:offset + length])
        for offset, length in ((-1, 4), (0, -1), (len(raw) - 1, 2)):
            with self.assertRaisesRegex(ValueError, "range"):
                image.read_at(offset, length)
        broken = bytearray(sparse(raw))
        # This byte is in a partition outside the selected metadata prefix.
        broken[broken.index(b"abcd")] ^= 1
        with self.assertRaisesRegex(ValueError, "checksum"):
            SuperImage(io.BytesIO(broken))

    def test_unrelated_sparse_hole_needs_no_full_image_expansion(self):
        # Extend the device with a 4 GiB sparse hole. Geometry and partition
        # data fit in a few pages. The block device record covers both.
        image_bytes = (4 << 30) + 14 * PAGE

        def extend(rows):
            device = bytearray(rows[3][0])
            struct.pack_into("<Q", device, 16, image_bytes)
            rows[3][0] = device

        raw = super_image(edit=extend)
        header = struct.pack("<I4H4I", 0xED26FF3A, 1, 0, 28, 12, PAGE, image_bytes // PAGE, 2, 0)
        stored = struct.pack("<HHII", 0xCAC1, 0, 14, 12 + len(raw)) + raw
        hole = struct.pack("<HHII", 0xCAC3, 0, (4 << 30) // PAGE, 12)
        self.source.write_bytes(header + stored + hole)
        with patch.object(package, "Partition") as reader, patch.object(package.linux_sparse, "expand") as expand:
            reader.return_value.entries.return_value = []
            with self.open("vendor_dlkm_a"):
                staged = reader.call_args.args[0]
                self.assertEqual(staged.read_bytes(), raw[11 * PAGE:12 * PAGE])
            self.assertFalse(staged.exists())
            expand.assert_not_called()

    def test_no_implicit_fallback_to_backup_or_other_slot(self):
        for pos, message in ((PAGE + 8, "geometry"), (3 * PAGE + 13, "header"),
                             (3 * PAGE + 256, "tables")):
            raw = super_image()
            raw[pos] ^= 1
            with self.assertRaisesRegex(ValueError, message):
                SuperImage(io.BytesIO(raw))
            self.assertEqual(SuperImage(io.BytesIO(raw), backup=True).device, "super")
        for slot in (-1, 2):
            with self.assertRaisesRegex(ValueError, "slot"):
                SuperImage(io.BytesIO(super_image()), slot)
        with self.assertRaisesRegex(ValueError, "version"):
            SuperImage(io.BytesIO(super_image(3)))

    def test_invalid_rows_reject_even_when_their_checksums_agree(self):
        for table, index, start, fmt, value, message in (
                (0, 1, 0, "36s", b"system_dlkm", "duplicate"),
                (0, 2, 0, "36s", b"../elsewhere", "name"),
                (0, 1, 36, "I", 0x80, "attributes"),
                (0, 0, 40, "I", 2, "shared"),
                (0, 0, 44, "I", 6, "extents"),
                (0, 0, 48, "I", 1, "group"),
                (1, 2, 0, "Q", 7, "size"),
                (1, 1, 8, "I", 3, "target"),
                (1, 1, 12, "Q", 1, "target"),
                (1, 2, 12, "Q", 80, "overlapping"),
                (1, 2, 12, "Q", 0, "outside"),
                (1, 2, 12, "Q", 112, "outside"),
                (1, 4, 20, "I", 1, "source"),
                (2, 0, 36, "I", 2, "group"),
                (3, 0, 0, "Q", 1, "physical"),
                (3, 0, 16, "Q", 13 * PAGE, "physical")):
            def edit(rows):
                row = bytearray(rows[table][index])
                struct.pack_into("<" + fmt, row, start, value)
                rows[table][index] = row

            with self.subTest(table=table, index=index, start=start, value=value):
                with self.assertRaisesRegex(ValueError, message):
                    SuperImage(io.BytesIO(super_image(edit=edit)))

    def test_damaged_descriptors_and_metadata_bounds(self):
        for offset, value, expected in ((80, 4096, "descriptor"), (84, 65537, "descriptor"),
                                        (88, 50, "descriptor"), (92, 8, "overlapping"),
                                        (44, PAGE, "header")):
            raw = super_image()
            at = 3 * PAGE
            header = raw[at:at + 256]
            struct.pack_into("<I", header, offset, value)
            header[12:44] = bytes(32)
            raw[at:at + 256] = checked(header, 12)
            with self.subTest(offset=offset), self.assertRaisesRegex(ValueError, expected):
                SuperImage(io.BytesIO(raw))
        for offset, value in ((40, 0), (40, 1025), (40, 8 << 20), (44, 0), (48, 513)):
            raw = super_image()
            geometry = raw[PAGE:PAGE + 52]
            struct.pack_into("<I", geometry, offset, value)
            geometry[8:40] = bytes(32)
            raw[PAGE:PAGE + 52] = checked(geometry, 8)
            with self.subTest(offset=offset, value=value), self.assertRaisesRegex(ValueError, "super"):
                SuperImage(io.BytesIO(raw))
        for end in (0, PAGE + 51, PAGE * 5, PAGE * 12):
            with self.assertRaisesRegex(ValueError, "super"):
                SuperImage(io.BytesIO(super_image()[:end]))

    def test_failed_provider_preparation_cleans_private_files(self):
        raw = super_image()
        raw[11 * PAGE:12 * PAGE] = bytes(PAGE)
        self.source.write_bytes(raw)
        with patch.object(package, "Partition") as reader:
            reader.return_value.entries.return_value = [("core.ko", 4)]
            with self.assertRaisesRegex(ValueError, "ext4 or EROFS"):
                with self.open("system_dlkm_a", "vendor_dlkm_a"):
                    self.fail()
            reader.assert_called_once()
            self.assertFalse(reader.call_args.args[0].parent.exists())
            self.assertFalse(self.stage.exists())
        self.assertEqual(self.source.read_bytes(), raw)

    def test_invalid_selection_precedes_staging(self):
        self.source.write_bytes(super_image())
        with patch.object(package, "Partition") as reader:
            for names in (["system_dlkm"], ["vendor_dlkm_b"], ["empty"], ["offline"],
                          ["system_dlkm_a"] * 2, ["unknown"] * 5):
                with self.assertRaises(ValueError):
                    with self.open(*names):
                        self.fail()
            with patch.object(package, "MAX_BYTES", 3 * PAGE):
                with self.assertRaisesRegex(ValueError, "byte limit"):
                    with self.open("system_dlkm_a", "vendor_dlkm_a"):
                        self.fail()
            self.assertFalse(self.stage.exists())
            reader.assert_not_called()

    def test_cli_lists_without_neverd_or_stage_and_rejects_ambiguous_requests(self):
        self.source.write_bytes(sparse(super_image()))
        base = ["prepare_linux_modules.py", "--package", str(self.source),
                "--neverd", "no-such-engine", "--list-partitions"]
        out = io.StringIO()
        with patch.object(sys, "argv", base + ["--metadata-slot", "1", "--backup-metadata"]), redirect_stdout(out):
            self.assertEqual(cli.main(), 0)
        info = json.loads(out.getvalue())
        self.assertEqual(info["metadata_copy"], "backup")
        self.assertEqual(info["partitions"][1]["name"], "vendor_dlkm_b")
        for args in (["--list-ramdisks"], ["--stage-dir", str(self.stage)],
                     ["--ramdisk-index", "0"], ["--partition", "system_dlkm_a"], ["--metadata-slot", "-1"]):
            with patch.object(sys, "argv", base + args), redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit) as error:
                    cli.main()
                self.assertEqual(error.exception.code, 2)
        self.assertFalse(self.stage.exists())


if __name__ == "__main__":
    unittest.main()
