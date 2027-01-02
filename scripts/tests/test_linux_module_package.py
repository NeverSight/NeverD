"""Test offline DLKM selection without requiring a host module tree."""
import argparse
import bz2
from contextlib import redirect_stderr, redirect_stdout
import gzip
import hashlib
import io
import json
import lzma
from pathlib import Path
import struct
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch
import zipfile
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import linux_image_zip as image_zip
import linux_module_package as package
import match_linux_drivers as match
import prepare_linux_modules as cli
from linux_device_tree import read_tree
from linux_module_catalogue import catalogue, select_driver, select_modalias
from linux_module_symbols import check_module_symbols


def module(name, *depends, arch="aarch64"):
    return json.dumps({"arch": arch, "linux_module": {
        "name": name, "depends": depends}}).encode()


def newc(path, data=b"", mode=0o100644, links=1, crc=False):
    name = path.encode() + b"\0"
    words = (1, mode, 0, 0, links, 0, len(data), 0, 0, 0, 0,
             len(name), sum(data) & 0xffffffff if crc else 0)
    header = b"070702" if crc else b"070701"
    header += b"".join(f"{word:08x}".encode() for word in words) + name
    return header + bytes(-len(header) % 4) + data + bytes(-len(data) % 4)


def sparse_partition(superblock):
    # Extra header bytes exercise the v1 minor version extension rules.
    def chunk(tag, blocks, payload=b""):
        return struct.pack("<HHII", tag, 0, blocks, 16 + len(payload)) + b"more" + payload

    size = 4096
    seed = b"\xaa\x55\xbb\x66"
    first = superblock.ljust(size, b"\0")
    second = seed * (size // 4)
    expanded = first + second + bytes(size)
    crc = zlib.crc32(expanded)
    header = struct.pack("<I4H4I", 0xED26FF3A, 1, 1, 32, 16, size, 3, 5, crc) + b"more"
    data = (header + chunk(0xCAC1, 1, first) +
            chunk(0xCAC4, 0, struct.pack("<I", zlib.crc32(first))) +
            chunk(0xCAC2, 1, seed) + chunk(0xCAC3, 1) +
            chunk(0xCAC4, 0, struct.pack("<I", crc)))
    return data, expanded


def with_bootconfig(ramdisk, text, padding=0):
    tail = text + struct.pack("<II", len(text), sum(text)) + b"#BOOTCONFIG\n"
    return ramdisk + tail + bytes(padding)


def vendor_boot(version, fragments, page=4096, dtb=b"dtb"):
    def padded(data):
        return data + bytes(-len(data) % page)

    content = b""
    table = b""
    for name, kind, data in fragments:
        table += struct.pack("<3I32s64x", len(data), len(content), kind, name)
        content += data
    header = bytearray(2112 if version == 3 else 2128)
    struct.pack_into("<8s5I", header, 0, b"VNDRBOOT", version, page, 0, 0, len(content))
    struct.pack_into("<2I", header, 2096, len(header), len(dtb))
    if version == 4:
        struct.pack_into("<4I", header, 2112, len(table), len(fragments), 108, 4)
    image = padded(header) + padded(content) + padded(dtb)
    if version == 4:
        image += padded(table) + padded(b"cfg\n")
    return image


def varint(value):
    encoded = bytearray()
    while value >= 128:
        encoded.append((value & 127) | 128)
        value >>= 7
    encoded.append(value)
    return bytes(encoded)


def field(number, value):
    if isinstance(value, int):
        return varint(number << 3) + varint(value)
    return varint(number << 3 | 2) + varint(len(value)) + value


def ota_partition(name, image, operations, extra=b""):
    info = field(1, len(image)) + field(2, hashlib.sha256(image).digest())
    return field(13, field(1, name) + field(7, info) + operations + extra)


def ota_operation(kind, start, data, blocks, extra=b""):
    body = field(1, kind) + field(2, start) + field(3, len(data))
    for pos, count in blocks:
        body += field(6, field(1, pos) + field(2, count))
    if data:
        body += field(8, hashlib.sha256(data).digest())
    return field(8, body + extra)


def ota_file(partitions, blobs, minor=0, extra=b""):
    signature = b"metadata"
    manifest = (field(4, len(blobs)) + field(5, 8) + field(12, minor) + partitions + extra)
    header = struct.pack(">4sQQI", b"CrAU", 2, len(manifest), len(signature))
    return header + manifest + signature + blobs + b"trailing"


class LinuxModulePackageTests(unittest.TestCase):
    def setUp(self):
        root = tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        # The package reports canonical paths; macOS TMPDIR can use /var.
        self.root = Path(root.name).resolve()
        self.stage = self.root / "staged"
        self.source = self.root / "package"
        self.read = []

    def archive(self, entries, mode="w:gz"):
        with tarfile.open(self.source, mode) as out:
            for path, data in entries:
                info = tarfile.TarInfo(path)
                if data is None:
                    info.type = tarfile.SYMTYPE
                    info.linkname = "../../outside.ko"
                    out.addfile(info)
                else:
                    info.size = len(data)
                    out.addfile(info, io.BytesIO(data))

    def headers(self, path):
        self.read.append(path.name)
        return json.loads(path.read_text())

    def select(self, primary="leaf.ko", root="lib/modules", extras=(), index=None):
        with package.module_package(self.source, root, self.stage, 30, index) as files:
            return catalogue(Path(primary), None, extras, self.headers, files)

    def load_command(self, *args, failure=None, no_cli=False):
        program = "no-neverd-needed-to-list" if no_cli else sys.executable
        argv = ["prepare_linux_modules.py", "--neverd", program, "--package", str(self.source),
                *map(str, args)]
        out, err = io.StringIO(), io.StringIO()
        with (patch.object(sys, "argv", argv), redirect_stdout(out), redirect_stderr(err),
              patch.object(cli, "image_headers", side_effect=lambda _, path, t: self.headers(path))):
            self.assertEqual(cli.main(), int(failure is not None), err.getvalue())
        if failure:
            self.assertIn(failure, err.getvalue())
            self.assertFalse(out.getvalue())
            self.assertFalse(self.stage.exists())
        else:
            return json.loads(out.getvalue())

    def match_package(self, *args, failure=None):
        argv = ["match_linux_drivers.py", "--neverd", "missing-neverd", "--package",
                str(self.source), *map(str, args)]
        out, err = io.StringIO(), io.StringIO()
        with patch.object(sys, "argv", argv), redirect_stdout(out), redirect_stderr(err):
            self.assertEqual(match.main(), int(failure is not None), err.getvalue())
        if failure:
            self.assertIn(failure, err.getvalue())
            self.assertFalse(out.getvalue())
        else:
            return json.loads(out.getvalue())

    def test_ota_scatter_and_zero_match_raw_and_stored_zip(self):
        first = bytes(range(256)) * 16
        last = b"B" * 4096
        original = first + bytes(4096) + last + first
        xz = lzma.compress(last + first)
        bz = bz2.compress(first)
        ops = (ota_operation(8, len(bz), xz, [(2, 1), (0, 1)]) +
               ota_operation(6, 0, b"", [(1, 1)]) +
               ota_operation(1, 0, bz, [(3, 1)]))
        payload = ota_file(ota_partition(b"boot", original, ops), bz + xz,
                           extra=field(99, b"unused") + varint(100 << 3 | 5) + b"1234")
        for prefix in ("", "payload.bin/"):
            with self.subTest(prefix=prefix):
                if prefix:
                    with zipfile.ZipFile(self.source, "w") as archive:
                        archive.writestr("META/info", b"example")
                        with archive.open("payload.bin", "w", force_zip64=True) as stream:
                            stream.write(payload)
                else:
                    self.source.write_bytes(payload)
                name = prefix + "boot.img"
                item, = self.load_command("--list-images", no_cli=True)["images"]
                self.assertEqual(item, dict(name=name, operations=3, size=len(original),
                                            sha256=hashlib.sha256(original).hexdigest(),
                                            block_size=4096, minor_version=0, source_required=False))
                with patch.object(image_zip.linux_ota, "_CHUNK", 131):
                    with image_zip.package_images(self.source, [name], name) as (path, others, kernel):
                        self.assertEqual(path, kernel)
                        self.assertEqual(others, [])
                        self.assertEqual(path.read_bytes(), original)
                self.assertFalse(path.exists())

    def test_vendor_boot_tree_and_module_share_one_package_image(self):
        names = b"compatible\0"
        body = struct.pack(">3I", 1, 0, 1) + b"key@4\0\0\0"
        body += struct.pack(">3I", 3, 9, 0) + b"demo,key\0\0\0\0" + struct.pack(">3I", 2, 2, 9)
        dtb = (struct.pack(">10I", 0xd00dfeed, 56 + len(body + names), 56, 56 + len(body),
                           40, 17, 16, 0, len(names), len(body)) + bytes(16) + body + names)
        target = module("key")
        pattern = "of:N*T*Cdemo,key"
        index = self.root / "modules.alias"
        index.write_text(f"alias {pattern} key\n")
        ramdisk = (newc("lib/modules/key.ko", target) +
                   newc("lib/modules/modules.alias", index.read_bytes()) + newc("TRAILER!!!"))
        vendor = vendor_boot(4, [(b"dlkm", 3, ramdisk)], dtb=dtb * 2)
        records = [{"key": "name", "value": "key"}, {"key": "alias", "value": pattern}]
        program = [sys.executable, str(Path(cli.__file__).with_name("linux_device_tree.py"))]
        for suffix, name in (("payload", "vendor_boot.img"), ("zip", "IMAGES/vendor_boot.img")):
            if suffix == "payload":
                op = ota_operation(0, 0, vendor, [(0, len(vendor) // 4096)])
                self.source.write_bytes(ota_file(ota_partition(b"vendor_boot", vendor, op), vendor))
            else:
                with zipfile.ZipFile(self.source, "w", zipfile.ZIP_DEFLATED) as archive:
                    archive.writestr(name, vendor)
            with patch.object(image_zip, "MAX_IMAGE_BYTES", len(vendor)):
                matched = self.match_package("--image", name, "--dtb-image", name, "--dtb-index", 1,
                                             "--node", "/key@4")
            self.assertEqual(matched["package_alias"], "modules.alias")
            self.assertEqual(matched["nodes"][0]["candidates"],
                             [{"name": "key", "aliases": [pattern], "package_matches": 1}])
            self.assertFalse(self.stage.exists())
            aliases = ["--package-alias"] if suffix == "payload" else ["--modules-alias", index]
            args = ["--image", name, "--stage-dir", self.stage, *aliases,
                    "--node", "/key@4", "--dtb-image", name]
            self.load_command(*args, failure="--dtb-index")
            args.extend(["--dtb-index", 1])
            self.load_command(*args, "--dtbo-image", "other.img", failure="missing Android")
            self.load_command(*args, "--dtbo-image", name, "--dtbo-index", 0, failure="expected a DTBO")
            with (patch.object(image_zip, "MAX_IMAGE_BYTES", len(vendor)),
                  patch.object(cli, "module_records", return_value=records)):
                modules = self.load_command(*args)["modules"]
            self.assertEqual(len(modules), 1)
            self.assertEqual(Path(modules[0]["image"]).read_bytes(), target)
            listing = subprocess.run([*program, self.source, "--dtb-image", name, "--list-dtbs"],
                                     text=True, capture_output=True, timeout=60, check=True)
            rows = json.loads(listing.stdout)["entries"]
            self.assertEqual([row["offset"] for row in rows], [8192, 8192 + len(dtb)])
            self.stage = self.root / ("next-" + suffix)

    def test_package_tree_names_require_explicit_archive_selection(self):
        base = ["--node", "/key", "--modules-alias", "index"]
        for program, args in ((cli, ["--dtb-image", "vendor_boot.img", *base]),
                              (cli, ["--package", "a.zip", "--image", "a.img", "--dtb", "raw",
                                     "--dtb-image", "vendor_boot.img", *base]),
                              (match, ["--modalias", "pci:v0000", "--dtb-image", "a.img",
                                       "--modules-alias", "index"])):
            with (patch.object(sys, "argv", ["program", *args]), redirect_stderr(io.StringIO()),
                  self.assertRaises(SystemExit) as raised):
                program.main()
            self.assertEqual(raised.exception.code, 2)
        parser = argparse.ArgumentParser()
        cli.add_overlay_arguments(parser)
        with self.assertRaisesRegex(ValueError, "--dtbo-image requires --dtb-image"):
            cli.tree_image_names(parser.parse_args(["--dtbo-image", "board.img"]))

    def test_ota_checks_selected_images_before_staging(self):
        target = module("leaf")
        drivers = (newc("lib/modules/modules.load", b"leaf.ko\n") +
                   newc("lib/modules/leaf.ko", target) + newc("TRAILER!!!")).ljust(4096, b"\0")
        boot = json.dumps(dict(arch="aarch64", target_profile=dict(domain="kernel"))).encode().ljust(4096)
        parts = (ota_partition(b"vendor_boot", drivers, ota_operation(0, 0, drivers, [(0, 1)])) +
                 ota_partition(b"boot", boot, ota_operation(0, len(drivers), boot, [(0, 1)])) +
                 ota_partition(b"other", boot, ota_operation(7, 0, b"", [(0, 1)])))
        self.source.write_bytes(ota_file(parts, drivers + boot[:-1] + b"!"))
        select = ["--image", "vendor_boot.img"]
        self.assertEqual(len(self.load_command("--list-images", no_cli=True)["images"]), 3)
        self.load_command(*select, "--list-loads", no_cli=True)
        args = [*select, "--kernel-image", "boot.img", "--stage-dir", self.stage, "--load-index", 0]
        self.load_command(*args, failure="operation hash mismatch")
        self.source.write_bytes(ota_file(parts, drivers + boot))
        with patch.object(image_zip, "MAX_IMAGE_BYTES", len(drivers) + len(boot) - 1):
            self.load_command(*args, failure="image size")
        rows = self.load_command(*args)["modules"]
        self.assertEqual([Path(item["image"]).read_bytes() for item in rows], [target, boot])

    def test_ota_rejects_unconfirmed_ranges_and_unsupported_operations(self):
        data = b"X" * 4096
        bz = bz2.compress(data)
        args = ["--image", "boot.img", "--list-loads"]
        for kind, raw, spans, expected, failure in (
                (4, b"", [(0, 1)], data, "unsupported Android OTA operation"),
                (7, b"", [(0, 1)], data, "unsupported Android OTA operation"),
                (6, data, [(0, 1)], data, "unexpected data"),
                (6, b"", [(0, 1)], data, "partition hash mismatch"),
                (6, b"", [(1, 1)], data, "destination extent"),
                (6, b"", [(0, 1)], data * 2, "incomplete"),
                (6, b"", [(0, 1), (0, 1)], data * 2, "overlapping"),
                (0, data[:-1], [(0, 1)], data, "data extent"),
                (1, bz + bz, [(0, 1)], data, "trailing"),
                (1, bz[:-2], [(0, 1)], data, "truncated"),
                (8, bz, [(0, 1)], data, "compressed data"),
                (8, lzma.compress(data * 2), [(0, 1)], data, "oversized"),
                (1, bz, [(0, 2)], data * 2, "short")):
            with self.subTest(kind=kind, failure=failure):
                op = ota_operation(kind, 0, raw, spans)
                self.source.write_bytes(ota_file(ota_partition(b"boot", expected, op), raw))
                self.load_command(*args, failure=failure)
        op = ota_operation(0, 0, data, [(0, 1)])
        part = ota_partition(b"boot", data, op)
        self.source.write_bytes(ota_file(part, data, minor=6))
        self.assertTrue(self.load_command("--list-images")["images"][0]["source_required"])
        self.load_command(*args, failure="incremental")
        self.source.write_bytes(ota_file(part, data[:-1]))
        self.load_command(*args, failure="data extent")

    def test_ota_bounds_manifest_and_prevents_ambiguous_selections(self):
        part = ota_partition(b"boot", bytes(4096), ota_operation(6, 0, b"", [(0, 1)]))
        payload = ota_file(part, b"")
        for raw, error in (
                (b"CrAU", "truncated"),
                (payload[:11] + b"\1" + payload[12:], "version 2"),
                (payload[:12] + b"\xff" * 8 + payload[20:], "metadata extent"),
                (payload[:-1], "signature extent"),
                (ota_file(part * 2, b""), "duplicate Android OTA"),
                (ota_file(ota_partition(b"../boot", bytes(4096), b""), b""), "partition name"),
                (ota_file(part, b"", extra=field(3, 4095)), "block size"),
                (ota_file(part, b"", extra=field(12, 0)), "duplicate OTA protobuf"),
                (ota_file(part, b"", extra=b"\x80" * 10), "protobuf integer"),
                (ota_file(part, b"", extra=b"\x12\x7f"), "truncated OTA protobuf")):
            with self.subTest(error=error):
                self.source.write_bytes(raw)
                self.load_command("--list-images", failure=error)
        with zipfile.ZipFile(self.source, "w") as archive:
            archive.writestr("payload.bin", payload, zipfile.ZIP_DEFLATED)
        self.load_command("--list-images", failure="unencrypted stored")
        with zipfile.ZipFile(self.source, "w") as archive:
            archive.writestr("payload.bin", payload)
            archive.writestr("payload.bin/boot.img", b"ambiguous")
        self.load_command("--list-images", failure="ambiguous")

    def test_zip_selects_exact_images_and_keeps_only_the_reachable_catalogue(self):
        primary = "IMAGES/vendor_boot.img"
        provider = "IMAGES/system_dlkm.img"
        kernel = "IMAGES/boot.img"
        target = module("leaf", "bus")
        bus = module("bus")
        linked = json.dumps(dict(arch="aarch64", target_profile=dict(domain="kernel"))).encode()
        initrd = (newc("lib/modules/modules.load", b"leaf.ko\n") + newc("lib/modules/leaf.ko", target) +
                  newc("TRAILER!!!"))
        image = vendor_boot(4, [(b"first", 1, newc("TRAILER!!!")), (b"drivers", 2, initrd)])
        with zipfile.ZipFile(self.source, "w") as archive:
            archive.writestr("META/misc_info.txt", b"build")
            archive.writestr("boot.img", b"unselected", zipfile.ZIP_BZIP2)
            archive.writestr(primary, image, zipfile.ZIP_DEFLATED)
            archive.writestr(provider, newc("lib/modules/bus.ko", bus) + newc("TRAILER!!!"))
            with archive.open(kernel, "w", force_zip64=True) as output:
                output.write(linked)
        with patch.object(zipfile.ZipFile, "open", side_effect=AssertionError("metadata only")):
            manifest = self.load_command("--list-images", no_cli=True)
        self.assertEqual([m["name"] for m in manifest["images"]], sorted([primary, provider, kernel, "boot.img"]))
        entry = next(m for m in manifest["images"] if m["name"] == primary)
        self.assertEqual(entry["size"], len(image))
        self.assertEqual(entry["method"], zipfile.ZIP_DEFLATED)
        self.assertEqual(entry["crc32"], f"{zlib.crc32(image):08x}")
        select = ["--image", primary]
        manifest = self.load_command("--list-ramdisks", *select, no_cli=True)
        self.assertEqual(len(manifest["fragments"]), 2)
        select += ["--ramdisk-index", 1]
        loads = self.load_command("--list-loads", *select, no_cli=True)
        self.assertEqual([row["path"] for row in loads["load_lists"]], ["modules.load"])
        self.assertFalse(self.stage.exists())
        args = [*select, "--kernel-image", kernel, "--stage-dir", self.stage, "--load-index", 0]
        self.load_command(*args, failure="missing bus")
        args.extend(["--image", provider])
        with patch.object(cli, "kernel_exports", side_effect=ValueError("inconsistent kernel")):
            self.load_command("--check-symbols", *args, failure="inconsistent kernel")
        result = self.load_command(*args)
        rows = result["modules"]
        self.assertEqual([row["id"] for row in rows], ["linux.target", "linux.core", "bus"])
        paths = [Path(row["image"]) for row in rows]
        self.assertEqual([p.read_bytes() for p in paths], [target, linked, bus])
        self.assertEqual(set(paths), set(self.stage.iterdir()))

    def test_zip_bootconfig_and_kernel_can_share_a_selected_image(self):
        target = module("single")
        payload = newc("lib/modules/single.ko", target) + newc("TRAILER!!!")
        data = with_bootconfig(payload, b"androidboot.test = yes\n")
        with zipfile.ZipFile(self.source, "w") as archive:
            archive.writestr("init_boot.img", data, zipfile.ZIP_DEFLATED)
        args = ["--image", "init_boot.img"]
        view = self.load_command(*args, "--list-bootconfig", no_cli=True)
        self.assertIn("androidboot.test", json.dumps(view))
        with image_zip.package_images(self.source, ["init_boot.img"], "init_boot.img") as (path, extra, core):
            self.assertEqual(path, core)
            self.assertFalse(extra)
            self.assertEqual(path.read_bytes(), data)
        self.assertFalse(path.exists())

    def test_zip_rejects_ambiguous_or_unusable_entries_and_rolls_back(self):
        args = ["--image", "one.img", "--stage-dir", self.stage, "leaf.ko"]
        for name in ("../bad.img", "/bad.img", "sub//bad.img", "a\\b.img", "x/./b.img"):
            with zipfile.ZipFile(self.source, "w") as archive:
                archive.writestr(name, b"x")
            self.load_command("--list-images", failure="invalid Android ZIP image name")
        with zipfile.ZipFile(self.source, "w") as archive:
            archive.writestr("one.img", b"x")
            with self.assertWarns(UserWarning):
                archive.writestr("one.img", b"x")
        self.load_command(*args, failure="duplicate Android ZIP image")
        entry = zipfile.ZipInfo("one.img")
        entry.create_system = 3
        entry.external_attr = 0o120777 << 16
        with zipfile.ZipFile(self.source, "w") as archive:
            archive.writestr(entry, b"somewhere")
        self.load_command(*args, failure="regular Android ZIP")
        with zipfile.ZipFile(self.source, "w") as archive:
            archive.writestr("one.img", b"example-data")
            archive.writestr("two.img", b"another", zipfile.ZIP_BZIP2)
        self.load_command(*args, "--image", "one.img", failure="duplicate --image")
        self.load_command(*args, "--image", "absent.img", failure="missing Android ZIP image")
        self.load_command(*args, "--image", "two.img", failure="stored or deflated")
        with patch.object(image_zip, "MAX_IMAGE_BYTES", 4):
            self.load_command(*args, failure="oversized")
        with patch.object(image_zip, "MAX_IMAGES", 1):
            self.load_command("--list-images", failure="too many images")
        with patch.object(image_zip, "MAX_DIRECTORY", 64):
            self.load_command("--list-images", failure="directory too large")
        self.source.write_bytes(self.source.read_bytes().replace(b"example-data", b"changed-data"))
        self.load_command(*args, failure="CRC")
        self.source.write_bytes(b"not an archive")
        self.load_command("--list-images", failure="invalid Android image ZIP")

    def test_zip_requires_explicit_image_and_staging_choices(self):
        for args in (["--list-images", "--image", "a.img"],
                     ["--list-ramdisks", "--image", "a.img", "--image", "b.img"],
                     ["--list-loads", "--image", "a.img", "--kernel-image", "b.img"],
                     ["--list-images", "--kernel", "boot"],
                     ["--kernel-image", "boot.img", "test.ko"],
                     ["--image", "a.img", "--kernel", "boot", "--kernel-image", "boot.img", "test.ko"],
                     ["--list-images", "--load-index", "0"]):
            with self.subTest(args=args), self.assertRaises(SystemExit):
                self.load_command(*args)

    def test_module_load_list_preserves_requests_without_opening_module_files(self):
        self.archive([("./lib/modules/6.12/modules.load", b"# early\r\n\nkernel/a-b.ko\r\n"
                      b" a_b \t# repeated\n/system/lib/modules/absent.ko\nother.ko\n"),
                      ("lib/modules/6.12/modules.load.recovery", b""),
                      ("lib/modules/6.12/kernel/a-b.ko.zst", b"unreadable"),
                      ("lib/modules/6.12/kernel/other.ko", b"data"),
                      ("lib/modules/6.12/extra/other.ko", b"data"),
                      ("lib/modules/6.12/modules.load.link", None),
                      ("unrelated/modules.load", b"ignored")])
        self.assertEqual(self.load_command("--list-loads", no_cli=True), {"load_lists": [
            {"path": "6.12/modules.load", "requests": [
                {"index": 0, "line": 3, "name": "a_b", "entry": "kernel/a-b.ko", "matches": 1},
                {"index": 1, "line": 4, "name": "a_b", "entry": "a_b", "matches": 1},
                {"index": 2, "line": 5, "name": "absent",
                 "entry": "/system/lib/modules/absent.ko", "matches": 0},
                {"index": 3, "line": 6, "name": "other", "entry": "other.ko", "matches": 2}]},
            {"path": "6.12/modules.load.recovery", "requests": []}]})
        self.assertFalse(self.read)
        self.assertFalse(self.stage.exists())
        for i, failure in [(2, "missing absent"), (3, "ambiguous"), (4, "outside")]:
            self.load_command("--stage-dir", self.stage, "--load-index", i, failure=failure)

    def test_load_index_uses_modinfo_and_the_normal_dependency_checks(self):
        self.archive([("lib/modules/modules.load", b"a-b.ko\nfaulty\n"),
                      ("lib/modules/modules.load.recovery", b"wrong.ko"),
                      ("lib/modules/a-b.ko", module("a_b", "bus")),
                      ("lib/modules/faulty.ko", module("different")),
                      ("lib/modules/bus.ko", module("bus"))])
        self.load_command("--load-index", 1, "--stage-dir", self.stage, failure="provides different")
        self.read.clear()
        result = self.load_command("--load-index", 0, "--stage-dir", self.stage)
        self.assertEqual([r["id"] for r in result["modules"]], ["linux.target", "bus"])
        self.assertEqual(self.read, ["00-a-b.ko", "01-bus.ko"])

    def test_load_list_requires_an_unambiguous_source_and_stays_in_the_primary(self):
        self.archive([("lib/modules/a/modules.load", b"a-b.ko\n"),
                      ("lib/modules/b/modules.load", b"wrong\n"),
                      ("lib/modules/a/a-b.ko", module("a_b"))])
        self.load_command("--load-index", 0, "--stage-dir", self.stage, failure="expected one")
        self.load_command("--load-index", 0, "--load-list", "../modules.load",
                          "--stage-dir", self.stage, failure="missing module load list")
        index = "a/modules.load"
        data = self.load_command("--list-loads", "--load-list", index)
        self.assertEqual([f["path"] for f in data["load_lists"]], [index])
        self.load_command("--load-index", 0, "--load-list", index, "--stage-dir", self.stage)
        self.assertEqual(self.read, ["00-a-b.ko"])

    def test_load_list_does_not_borrow_a_module_from_a_sibling_kernel(self):
        self.archive([("lib/modules/v1/modules.load", b"leaf\nmissing\n"),
                      ("lib/modules/v1/leaf.ko", module("leaf", "bus", "external")),
                      ("lib/modules/v1/kernel/bus.ko", module("bus")),
                      ("lib/modules/v10/modules.load", b"other"),
                      ("lib/modules/v10/missing.ko", module("missing")),
                      ("lib/modules/v10/leaf.ko", b"other release"),
                      ("lib/modules/v10/bus.ko", b"other release"),
                      ("lib/modules/v10/external.ko", b"other release")])
        provider = self.root / "external.tar"
        with tarfile.open(provider, mode="w") as stream:
            for name, data in (("modules.load", b"external"), ("external.ko", module("external"))):
                member = tarfile.TarInfo("lib/modules/" + name)
                member.size = len(data)
                stream.addfile(member, io.BytesIO(data))
        data = self.load_command("--list-loads")
        rows = data["load_lists"][0]["requests"]
        self.assertEqual([r["matches"] for r in rows], [1, 0])
        args = ["--stage-dir", self.stage, "--load-list", "v1/modules.load"]
        self.load_command(*args, "--load-index", 1, failure="missing missing")
        self.load_command(*args, "--load-index", 0, failure="external")
        self.read.clear()
        result = self.load_command(*args, "--load-index", 0, "--provider-package", provider)
        self.assertEqual([r["id"] for r in result["modules"]], ["linux.target", "bus", "external"])
        self.assertEqual(self.read, ["00-leaf.ko", "01-bus.ko", "02-external.ko"])

    def test_vendor_load_lists_use_only_selected_fragments(self):
        normal = newc("lib/modules/modules.load", b"normal\n") + newc("TRAILER!!!")
        rescue = (newc("lib/modules/modules.load.recovery", b"rescue-driver\n") +
                  newc("lib/modules/rescue-driver.ko", module("rescue_driver")) + newc("TRAILER!!!"))
        self.source.write_bytes(vendor_boot(4, [(b"normal", 1, normal), (b"rescue", 2, rescue)]))
        args = ["--ramdisk-index", 1]
        data = self.load_command("--list-loads", *args)
        self.assertEqual([f["path"] for f in data["load_lists"]], ["modules.load.recovery"])
        self.load_command("--load-index", 0, "--load-list", "modules.load.recovery",
                          "--stage-dir", self.stage, *args)
        self.assertEqual(self.read, ["00-rescue-driver.ko"])

    def test_invalid_module_load_lists_and_empty_modules_leave_nothing_staged(self):
        path = "lib/modules/modules.load"
        for data in (b"bad.ko\x00", b"\xff\n", b"foo bar\n", b".ko", b"a" * 4097):
            self.archive([(path, data)])
            self.load_command("--list-loads", failure="line 1")
        self.archive([(path, b"one"), (path, b"two")])
        self.load_command("--list-loads", failure="duplicate")
        self.archive([(path, b"empty"), ("lib/modules/empty.ko", b"")])
        self.load_command("--load-index", 0, "--stage-dir", self.stage, failure="empty module")
        self.assertFalse(self.read)

    def test_load_arguments_exclude_other_targets_and_writes_while_listing(self):
        for extra in (["--load-index", "0", "leaf.ko"], ["--load-index", "-1"],
                      ["--list-loads", "--stage-dir", str(self.stage)],
                      ["--list-loads", "--ramdisk-index", "-1"],
                      ["--load-list", "modules.load"], ["--load-index", "1", "--list-loads"],
                      ["--list-partitions", "--load-index", "0"]):
            with (self.subTest(extra=extra), patch.object(sys, "argv",
                  ["prepare", "--package", str(self.source), *extra]),
                  redirect_stderr(io.StringIO()), self.assertRaises(SystemExit)):
                cli.main()

    def test_strict_symbol_check_is_optional_and_rolls_back_the_whole_package(self):
        kernel = self.root / "Image"
        kernel.write_text(json.dumps({"arch": "aarch64", "target_profile": {"domain": "kernel"}}))
        self.archive([("lib/modules/leaf.ko", module("leaf", "sensor-bus")),
                      ("lib/modules/sensor-bus.ko", module("sensor_bus")),
                      ("lib/modules/unused.ko", b"unreadable")])
        exports = {"arch": "aarch64", "exports": [{"name": "module_layout", "crc": 0x80000001}]}
        provider = {"arch": "aarch64", "imports": [], "versions": [],
                    "exports": [{"name": "sample", "crc": 42, "namespace": "SENSOR"}]}
        consumer = {"arch": "aarch64", "imports": [{"name": "sample", "binding": "global"}],
                    "versions": [{"name": "sample", "crc": 42},
                                 {"name": "module_layout", "crc": 0x80000001}]}

        def run(*flags):
            argv = ["prepare_linux_modules.py", "--neverd", sys.executable, "--kernel", str(kernel),
                    "--package", str(self.source), "--stage-dir", str(self.stage), *flags, "leaf.ko"]
            out, err = io.StringIO(), io.StringIO()
            with patch.object(sys, "argv", argv), redirect_stdout(out), redirect_stderr(err):
                status = cli.main()
            if status:
                self.assertEqual(out.getvalue(), "")
                self.assertFalse(self.stage.exists())
            return status, out.getvalue(), err.getvalue()

        with (patch.object(cli, "image_headers", side_effect=lambda _, p, t: self.headers(p)),
              patch.object(cli, "kernel_exports", return_value=exports) as read,
              patch.object(cli, "module_imports", side_effect=[provider, consumer] * 3),
              patch.object(cli, "module_records", return_value=[]) as records):
            status, out, err = run("--check-symbols")
            self.assertEqual(status, 1)
            self.assertIn("leaf: sample from sensor_bus requires import_ns", err)
            records.return_value = [{"key": "import_ns", "value": "SENSOR"}]
            exports["exports"][0]["crc"] = 1
            status, out, err = run("--check-symbols")
            self.assertEqual(status, 1)
            self.assertIn("module_layout from vmlinux requires CRC 0x80000001, got 0x00000001", err)
            exports["exports"][0]["crc"] = 0x80000001
            status, out, err = run("--check-symbols")
            self.assertEqual(status, 0, err)
            self.assertIn("crcs=2 namespaces=1", err)
            self.assertEqual([r["id"] for r in json.loads(out)["modules"]],
                             ["linux.target", "linux.core", "sensor_bus"])
            self.assertTrue(self.stage.is_dir())
            self.assertEqual(read.call_count, 3)
            self.assertNotIn("Image", self.read)
            read.reset_mock()
            self.stage = self.root / "ordinary"
            self.assertEqual(run()[0], 0)
            self.assertEqual(self.read.count("Image"), 1)
            read.assert_not_called()

    def test_symbol_check_needs_an_explicit_kernel(self):
        with (patch.object(sys, "argv", ["prepare_linux_modules.py", "--check-symbols", "a.ko"]),
              redirect_stderr(io.StringIO()) as err, self.assertRaises(SystemExit)):
            cli.main()
        self.assertIn("--check-symbols requires --kernel", err.getvalue())

    def test_device_alias_selection_rechecks_the_actual_packaged_module(self):
        tree = {"/k@4": {"compatible": b"demo,main\0demo,key\0"}}
        driver = select_driver(tree, "/k@4", io.BytesIO(
            b"alias of:N*T*Cdemo,key k-bus\nalias of:N*T*Cdemo,mainC* k_bus\n"))
        self.assertEqual(driver, ("k_bus", "of:NkT(null)Cdemo,mainCdemo,key"))
        self.archive([("lib/modules/k-bus.ko", module("k_bus", "base")),
                      ("lib/modules/base.ko", module("base")),
                      ("lib/modules/other.ko", module("other"))])
        records = [{"key": "name", "value": "k_bus"}, {"key": "alias", "value": "of:N*T*Cdemo,key"}]
        with package.module_package(self.source, "lib/modules", self.stage, 30) as files:
            result = catalogue(None, None, [], self.headers, files,
                               driver=driver, records=lambda path: records)
        self.assertEqual([x["id"] for x in result["modules"]], ["linux.target", "base"])
        self.assertEqual(self.read, ["00-k-bus.ko", "01-base.ko"])

    def test_cli_matches_multiple_device_aliases_without_a_tree_or_cli_binary(self):
        index = self.root / "modules.alias"
        index.write_text("alias acpi*:DEMO1234:* acpi-demo\nalias usb:v0123pABCDd0[2-5]* usb_demo\n")
        out = io.StringIO()
        argv = ["match_linux_drivers.py", "--modules-alias", str(index), "--neverd", "missing",
                "--modalias", "acpi:DEMO1234:", "--modalias", "usb:v0123pABCDd0300", "--modalias", "pci:v00"]
        with patch.object(sys, "argv", argv), redirect_stdout(out):
            self.assertEqual(match.main(), 0)
        rows = json.loads(out.getvalue())["aliases"]
        self.assertEqual([r["modalias"] for r in rows], argv[6::2])
        self.assertEqual([[c["name"] for c in r["candidates"]] for r in rows],
                         [["acpi_demo"], ["usb_demo"], []])

    def test_pci_selection_checks_the_packaged_module_and_rolls_back_stale_lookups(self):
        index = self.root / "modules.alias"
        index.write_text("alias pci:v00001234d00005678sv*sd*bc*sc*i* demo-bus\n")
        key = "pci:v00001234d00005678sv00000001sd00000002bc02sc00i00"
        self.archive([("lib/modules/demo-bus.ko", module("demo_bus", "core", arch="x86_64")),
                      ("lib/modules/core.ko", module("core", arch="x86_64")),
                      ("lib/modules/other.ko", b"unreadable")])
        argv = ["prepare_linux_modules.py", "--neverd", sys.executable,
                "--package", str(self.source), "--stage-dir", str(self.stage),
                "--modules-alias", str(index), "--modalias", key]
        for pattern, expected in (("pci:v00000000*", 1), ("pci:v00001234d00005678*", 0)):
            records = [{"key": "name", "value": "demo_bus"}, {"key": "alias", "value": pattern}]
            out, err = io.StringIO(), io.StringIO()
            with (patch.object(sys, "argv", argv), redirect_stdout(out), redirect_stderr(err),
                  patch.object(cli, "image_headers", side_effect=lambda _, path, t: self.headers(path)),
                  patch.object(cli, "module_records", return_value=records)):
                self.assertEqual(cli.main(), expected, err.getvalue())
            if expected:
                self.assertIn("expected PCI alias", err.getvalue())
                self.assertFalse(out.getvalue())
                self.assertFalse(self.stage.exists())
            else:
                self.assertEqual([r["id"] for r in json.loads(out.getvalue())["modules"]], ["linux.target", "core"])
                self.assertTrue(self.stage.is_dir())

    def test_packaged_alias_selects_the_index_release_and_keeps_explicit_providers(self):
        target = module("k_bus", "core", "extra")
        aliases = b"alias i2c:demo k-bus\n"
        self.archive([("lib/modules/v1/modules.alias", aliases),
                      ("lib/modules/v1/k_bus.ko", b"wrong target"),
                      ("lib/modules/v1/core.ko", b"wrong dependency"),
                      ("lib/modules/v2/modules.alias", aliases),
                      ("lib/modules/v2/kernel/k-bus.ko", target),
                      ("lib/modules/v2/core.ko", module("core"))])
        provider = self.root / "vendor.cpio"
        provider.write_bytes(newc("lib/modules/extra.ko", module("extra")) +
                             newc("lib/modules/modules.alias", b"invalid provider index") + newc("TRAILER!!!"))
        args = ["--stage-dir", self.stage, "--provider-package", provider,
                "--modalias", "i2c:demo", "--package-alias"]
        self.load_command(*args, failure="expected one modules.alias")
        self.load_command(*args, "../v1/modules.alias", failure="missing modules.alias")
        records = [{"key": "name", "value": "k_bus"}, {"key": "alias", "value": "i2c:demo"}]
        with patch.object(cli, "module_records", return_value=records):
            rows = self.load_command(*args, "v2/modules.alias")["modules"]
        self.assertEqual([x["id"] for x in rows], ["linux.target", "core", "extra"])
        self.assertEqual(Path(rows[0]["image"]).read_bytes(), target)
        self.assertEqual(len(list(self.stage.iterdir())), 3)

    def test_packaged_alias_requires_an_exact_bounded_file_and_matching_target(self):
        aliases = ("lib/modules/modules.alias", b"alias i2c:demo leaf\n")
        target = ("lib/modules/leaf.ko", module("leaf"))
        args = ["--stage-dir", self.stage, "--package-alias", "--modalias", "i2c:demo"]
        for entries, error in (([target, (aliases[0], None)], "expected one modules.alias"),
                               ([target, aliases, aliases], "duplicate modules.alias"),
                               ([target, (aliases[0], b"alias broken")], "expected modules.alias records")):
            self.archive(entries)
            self.load_command(*args, failure=error)
        self.archive([target, aliases])
        with patch.object(cli, "MAX_INDEX", len(aliases[1]) - 1):
            self.load_command(*args, failure="oversized")
        records = [{"key": "name", "value": "leaf"}, {"key": "alias", "value": "i2c:other"}]
        with patch.object(cli, "module_records", return_value=records):
            self.load_command(*args, failure="expected I2C alias")

    def test_builtin_aliases_are_separate_from_loadable_drivers(self):
        data = (b"xhci_plat_hcd.alias=platform:xhci-hcd\0xhci_plat_hcd.file=drivers/usb/host/xhci-plat-hcd\0"
                b"xhci_plat_hcd.firmware=vendor/usb.bin\0debugfs.alias=fs-debugfs\0")
        self.archive([("lib/modules/modules.builtin.modinfo", data),
                      ("lib/modules/modules.alias", b"alias platform:xhci-hcd other\n"),
                      ("lib/modules/xhci-plat-hcd.ko", b"not a valid module")])
        query = ["--modalias", "platform:xhci-hcd"]
        providers = self.match_package(*query)["aliases"][0]["candidates"]
        self.assertEqual(providers, [dict(name="other", aliases=["platform:xhci-hcd"], package_matches=0)])
        result = self.match_package("--package-builtin", *query)
        self.assertEqual(result.pop("package_builtin"), "modules.builtin.modinfo")
        self.assertEqual(result["aliases"][0]["candidates"],
                         [dict(name="xhci_plat_hcd", aliases=["platform:xhci-hcd"], builtin=True,
                               module_files=["drivers/usb/host/xhci-plat-hcd"], firmware=["vendor/usb.bin"])])
        local = self.root / "modules.builtin.modinfo"
        local.write_bytes(data)
        argv = ["match_linux_drivers.py", "--builtin-modinfo", str(local), "--neverd", "missing", *query]
        out = io.StringIO()
        with patch.object(sys, "argv", argv), redirect_stdout(out):
            self.assertEqual(match.main(), 0)
        self.assertEqual(result, json.loads(out.getvalue()))
        requests = self.match_package("--package-builtin", "--request-name", "fs-debugfs",
                                      "--request-name", "xhci-plat-hcd", "--request-name", "other")["requests"]
        self.assertEqual(requests[0]["candidates"][0]["name"], "debugfs")
        self.assertTrue(requests[1]["candidates"][0]["by_name"])
        self.assertEqual(requests[2]["candidates"], [])
        self.assertFalse(self.stage.exists())

    def test_builtin_metadata_stays_in_the_chosen_release(self):
        a = "lib/modules/a/modules.builtin.modinfo"
        b = "lib/modules/b/modules.builtin.modinfo"
        data = b"display.alias=platform:display\0"
        query = ["--modalias", "platform:display"]
        self.archive([(a, b"other.alias=platform:display\0"), (b, data)])
        self.match_package("--package-builtin", *query, failure="expected one modules.builtin.modinfo")
        result = self.match_package("--package-builtin", "b/modules.builtin.modinfo", *query)
        self.assertEqual(result["package_builtin"], "b/modules.builtin.modinfo")
        self.assertEqual(result["aliases"][0]["candidates"],
                         [dict(name="display", aliases=["platform:display"], builtin=True, module_files=[], firmware=[])])
        self.match_package("--package-builtin", "x", *query, failure="missing modules.builtin.modinfo")
        self.archive([(a, data), (a, data)])
        self.match_package("--package-builtin", *query, failure="duplicate modules.builtin.modinfo")
        self.archive([(a, b"missing prefix\0")])
        self.match_package("--package-builtin", *query, failure="invalid module-prefixed")
        with patch.object(match, "MAX_INDEX", 1):
            self.match_package("--package-builtin", *query, failure="oversized module archive file")
        self.assertFalse(self.stage.exists())

    def test_matching_a_package_counts_missing_and_ambiguous_files_without_loading_modules(self):
        aliases = (b"alias platform:demo driver-a\nalias platform:demo driver-b\n"
                   b"alias platform:demo driver-c\n")
        self.archive([("lib/modules/kernel-a/modules.alias", b"alias platform:demo other\n"),
                      ("lib/modules/kernel-a/driver-a.ko", b"belongs to another release"),
                      ("lib/modules/kernel-b/modules.alias", aliases),
                      ("lib/modules/kernel-b/driver-b.ko", b"invalid ELF"),
                      ("lib/modules/kernel-b/driver_b.ko.xz", b"invalid XZ"),
                      ("lib/modules/kernel-b/driver-c.ko", b"no headers")])
        query = ["--modalias", "platform:demo", "--modalias", "spi:unknown"]
        self.match_package(*query, failure="expected one modules.alias")
        result = self.match_package("--package-alias", "kernel-b/modules.alias", *query)
        found, missing = result["aliases"]
        self.assertEqual(result["package_alias"], "kernel-b/modules.alias")
        self.assertEqual([(r["name"], r["package_matches"]) for r in found["candidates"]],
                         [("driver_a", 0), ("driver_b", 2), ("driver_c", 1)])
        self.assertEqual(missing["candidates"], [])
        self.assertEqual(list(self.root.iterdir()), [self.source])

    def test_request_names_prefer_real_modules_and_verify_alias_only_selections(self):
        aliases = b"alias char-major-108-* ppp-generic\nalias demo_net other\nalias tty-ldisc-? absent\n"
        self.archive([("lib/modules/modules.alias", aliases),
                      ("lib/modules/demo-net.ko", module("demo_net")),
                      ("lib/modules/other.ko", module("other")),
                      ("lib/modules/ppp_generic.ko", module("ppp_generic", "core")),
                      ("lib/modules/core.ko", module("core"))])
        names = ["char-major-108-0", "demo_net", "demo-net", "tty-ldisc-7", "core", "missing"]
        result = self.match_package(*(arg for name in names for arg in ("--request-name", name)))
        self.assertEqual([row["name"] for row in result["requests"]], names)
        self.assertEqual([[(c["name"], c["package_matches"], c.get("by_name", False))
                           for c in row["candidates"]] for row in result["requests"]],
                         [[("ppp_generic", 1, False)], [("demo_net", 1, True)], [("demo_net", 1, True)],
                          [("absent", 0, False)], [("core", 1, True)], []])
        args = ["--package-alias", "--request-name", "char-major-108-0", "--stage-dir", self.stage]
        for pattern, failure in (("char-major-107-*", "expected REQUEST alias"), ("char_major_108_*", None)):
            rows = [{"key": "name", "value": "ppp_generic"}, {"key": "alias", "value": pattern}]
            with patch.object(cli, "module_records", return_value=rows):
                chosen = self.load_command(*args, failure=failure)
        self.assertEqual([r["id"] for r in chosen["modules"]], ["linux.target", "core"])

    def test_request_name_conflicts_and_literal_limits(self):
        index = ("lib/modules/modules.alias", b"alias rtnl-link-* generic\nalias rtnl-link-can other\n")
        args = ["--stage-dir", self.stage, "--package-alias", "--request-name"]
        self.archive([index, ("lib/modules/net-demo.ko", module("wrong"))])
        self.load_command(*args, "net_demo", failure="provides wrong")
        self.load_command(*args, "rtnl-link-can", failure="ambiguous REQUEST")
        self.load_command(*args, "other", failure="no REQUEST module")
        for name in ("", "   ", "too\nlong", "x" * 60, "pci:demo", "net*", "a?", "demo[0]", "a/b", "a\\b", "é"):
            self.match_package("--request-name", name, failure="literal module request")
        self.assertEqual(self.match_package("--request-name", "x" * 59)["requests"][0]["candidates"], [])
        self.archive([index, ("lib/modules/v1/net-demo.ko", module("net_demo")),
                      ("lib/modules/v2/net_demo.ko", module("net_demo"))])
        self.assertEqual(self.match_package("--request-name", "net-demo")["requests"][0]
                         ["candidates"][0]["package_matches"], 2)
        self.load_command(*args, "net-demo", failure="ambiguous files")

    def test_request_name_uses_only_explicit_directories_and_module_records(self):
        local = self.root / "demo-net.ko"
        local.write_bytes(module("demo_net"))
        alias = self.root / "modules.alias"
        alias.write_text("alias demo-net alternate\n")
        base = ["--modules-alias", str(alias)]
        directory = ["--module-dir", str(self.root)]
        for flags, expected in ((base, "alternate"), (base + directory, "demo_net"),
                                (["--module", str(local)], "demo_net")):
            argv = ["program", "--neverd", sys.executable, "--request-name", "demo-net", *flags]
            rows = [{"key": "name", "value": "demo-net"}, {"key": "firmware", "value": "demo.bin"}]
            out = io.StringIO()
            with (patch.object(sys, "argv", argv), redirect_stdout(out),
                  patch.object(match, "module_records", return_value=rows)):
                self.assertEqual(match.main(), 0)
            candidate, = json.loads(out.getvalue())["requests"][0]["candidates"]
            self.assertEqual(candidate["name"], expected)
            if "--module-dir" in flags:
                self.assertEqual(candidate["directory_matches"], 1)
            if "--module" in flags:
                self.assertEqual(candidate["firmware"], ["demo.bin"])
        argv = ["program", "--neverd", sys.executable, "--request-name", "demo-net", *base, *directory]
        out = io.StringIO()
        with (patch.object(sys, "argv", argv), redirect_stdout(out),
              patch.object(cli, "image_headers", side_effect=lambda _, path, t: self.headers(path)),
              patch.object(cli, "module_records", side_effect=AssertionError("direct record lookup"))):
            self.assertEqual(cli.main(), 0)
        self.assertEqual(json.loads(out.getvalue())["modules"][0]["image"], str(local))

    def test_modalias_requires_one_match_and_one_mode(self):
        for text, reason in ((b"alias spi:demo other\n", "no I2C module"),
                             (b"alias i2c:demo first\nalias i2c:d* second\n", "ambiguous I2C")):
            with self.assertRaisesRegex(ValueError, reason):
                select_modalias("i2c:demo", io.BytesIO(text))
        for entry, args in ((match, ["--modalias", "pci:v00", "--modules-alias", "index", "board.dtb"]),
                            (match, ["--node", "/soc", "--modules-alias", "index"]),
                            (match, ["--node", "/soc", "--modules-alias", "index", "--request-name", "foo"]),
                            (match, ["--request-name", "foo", "--module-dir", ".", "--package", "a"]),
                            (match, ["--request-name", "foo", "--modules-alias", "index", "board.dtb"]),
                            (cli, ["--request-name", "foo", "--modalias", "spi:bar"]),
                            (cli, ["--request-name", "foo", "--dtb", "board.dtb", "--node", "/"]),
                            (cli, ["--request-name", "foo", "--package", "a", "--list-loads"]),
                            (match, ["--modalias", "spi:x", "--modules-alias", "a", "--package", "b"]),
                            (match, ["--modalias", "spi:x", "--module", "a.ko", "--package-alias", "x"]),
                            (match, ["--modalias", "spi:x", "--package", "x", "--image", "a", "--image", "b"]),
                            (match, ["--modalias", "spi:x", "--package", "x", "--partition", "a", "--partition", "b"]),
                            (match, ["--modalias", "spi:x", "--package", "x", "--backup-metadata"]),
                            (cli, ["--modalias", "pci:v00", "driver.ko"]),
                            (cli, ["--package-alias", "--modalias", "pci:v00", "--module-dir", "."]),
                            (cli, ["--package", "a", "--package-alias", "--modules-alias", "local"]),
                            (cli, ["--package", "a", "--package-alias", "--list-loads"]),
                            (cli, ["--modalias", "pci:v00", "--dtb", "board.dtb"]),
                            (cli, ["--modalias", "pci:v00", "--module-dir", "."]),
                            (cli, ["--modalias", "pci:v00", "--package", "super", "--list-partitions"])):
            with (patch.object(sys, "argv", ["program", *args]), redirect_stderr(io.StringIO()),
                  self.assertRaises(SystemExit) as error):
                entry.main()
            self.assertEqual(error.exception.code, 2)

    def test_driver_lookup_rejects_disabled_missing_and_ambiguous_nodes(self):
        tree = {"/": {"compatible": b"demo,key\0"}}
        alias = b"alias of:N*T*Cdemo,key first\n"
        with self.assertRaisesRegex(ValueError, "no OF module"):
            select_driver(tree, "/", io.BytesIO(b"alias platform:other foo\n"))
        with self.assertRaisesRegex(ValueError, "ambiguous"):
            select_driver(tree, "/", io.BytesIO(alias + b"alias of:N*T*Cdemo,key second\n"))
        tree["/"]["status"] = b"disabled\0"
        with self.assertRaisesRegex(ValueError, "unavailable"):
            select_driver(tree, "/", io.BytesIO(alias))

    def test_stale_alias_rolls_back_staging_and_duplicate_directory_candidates_fail(self):
        driver = ("demo", "of:NkeyT(null)Cdemo,key")
        self.archive([("lib/modules/demo.ko", module("demo"))])
        records = [{"key": "name", "value": "demo"}, {"key": "alias", "value": "of:N*T*Cother"}]
        with self.assertRaisesRegex(ValueError, "expected OF alias"):
            with package.module_package(self.source, "lib/modules", self.stage, 30) as files:
                catalogue(None, None, [], self.headers, files, driver=driver,
                          records=lambda path: records)
        self.assertFalse(self.stage.exists())
        local = self.root / "demo.ko"
        local.write_bytes(module("demo"))
        records[1]["value"] = "of:N*T*Cdemo,key"
        result = catalogue(None, None, [self.root], self.headers, driver=driver,
                           records=lambda path: records)
        self.assertEqual(result["modules"][0]["image"], str(local))
        (self.root / "demo.ko.xz").write_bytes(b"duplicate")
        with self.assertRaisesRegex(ValueError, "exactly one"):
            catalogue(None, None, [self.root], self.headers, driver=driver,
                      records=lambda path: records)

    def test_vendor_module_uses_only_reachable_cross_partition_dependencies(self):
        self.archive([("unstripped/leaf.ko", module("leaf", "sensor_bus"))])
        vendor = self.root / "vendor_dlkm"
        vendor.write_bytes(newc("lib/modules/sensor-bus.ko", module("sensor_bus", "common")))
        system = self.root / "system_dlkm"
        system.write_bytes(gzip.compress(
            newc("lib/modules/6.12/common.ko.xz", module("common")) +
            newc("lib/modules/unused.ko", b"ignored") +
            newc("lib/modules/leaf.ko", b"not the selected target")))
        with package.module_package(self.source, "unstripped", self.stage, 30,
                                    providers=[system, vendor]) as files:
            result = catalogue(Path("leaf.ko"), None, [], self.headers, files)
        self.assertEqual([item["id"] for item in result["modules"]],
                         ["linux.target", "sensor_bus", "common"])
        self.assertEqual(self.read, ["00-leaf.ko", "01-sensor-bus.ko", "02-common.ko.xz"])
        self.assertEqual(sorted(p.name for p in self.stage.iterdir()), self.read)

    def test_local_target_and_packed_providers_share_one_staging_budget(self):
        local = self.root / "target.ko"
        local.write_bytes(module("target", "first"))
        first = module("first", "next")
        self.source.write_bytes(newc("lib/modules/first.ko", first))
        other = self.root / "other"
        other.write_bytes(newc("lib/modules/next.ko", module("next")))
        for enough in (False, True):
            with self.subTest(enough=enough):
                def prepare():
                    with package.module_package(None, "lib/modules", self.stage, 30,
                                                providers=[self.source, other]) as files:
                        if not enough:
                            files.remaining = len(first)
                        return catalogue(local, None, [], self.headers, files)
                if enough:
                    result = prepare()
                    self.assertEqual(result["modules"][0]["image"], str(local.resolve()))
                    self.assertEqual(len(list(self.stage.iterdir())), 2)
                else:
                    with self.assertRaises(ValueError):
                        prepare()
                    self.assertFalse(self.stage.exists())
                self.assertEqual(local.read_bytes(), module("target", "first"))

    def test_duplicate_provider_names_across_partitions_roll_back(self):
        self.source.write_bytes(newc("lib/modules/leaf.ko", module("leaf", "bus_io")) +
                                newc("lib/modules/bus_io.ko", module("bus_io")))
        other = self.root / "other"
        other.write_bytes(newc("lib/modules/bus-io.ko.zst", module("bus_io")))
        with self.assertRaisesRegex(ValueError, "ambiguous files for bus_io"):
            with package.module_package(self.source, "lib/modules", self.stage, 30,
                                        providers=[other]) as files:
                catalogue(Path("leaf.ko"), None, [], self.headers, files)
        self.assertFalse(self.stage.exists())
        self.assertEqual(self.read, ["00-leaf.ko"])

    def test_target_is_never_selected_from_a_provider_partition(self):
        self.source.write_bytes(newc("lib/modules/other.ko", module("other")))
        provider = self.root / "provider"
        provider.write_bytes(newc("lib/modules/leaf.ko", module("leaf")))
        with self.assertRaisesRegex(ValueError, "missing leaf"):
            with package.module_package(self.source, "lib/modules", self.stage, 30,
                                        providers=[provider]) as files:
                catalogue(Path("leaf.ko"), None, [], self.headers, files)
        self.assertFalse(self.stage.exists())
        with self.assertRaisesRegex(ValueError, "at most"):
            with package.module_package(self.source, "lib/modules", self.stage, 30,
                                        providers=[provider] * package.MAX_PACKAGES):
                self.fail("opened too many packages")
        self.assertFalse(self.stage.exists())

    def test_combined_newc_members_and_checksum(self):
        early = newc("kernel/early", b"data") + newc("TRAILER!!!")
        first = newc("./lib/modules/leaf.ko", module("leaf", "late"), crc=True)
        late = newc("lib/modules/6.12/late.ko.zst", module("late"))
        data = early + bytes(64) + gzip.compress(first) + lzma.compress(late)
        self.source.write_bytes(data)
        result = self.select()
        self.assertEqual([item["id"] for item in result["modules"]], ["linux.target", "late"])
        self.assertEqual(len(list(self.stage.iterdir())), 2)

    def test_bzip2_and_lzma_alone_are_separate_bounded_members(self):
        leaf = newc("lib/modules/leaf.ko", module("leaf", "core"), crc=True)
        core = newc("lib/modules/core.ko", module("core"))
        first = bz2.compress(leaf + newc("TRAILER!!!"))
        second = lzma.compress(core, format=lzma.FORMAT_ALONE)
        self.source.write_bytes(first + bytes(11) + second)
        result = self.select()
        self.assertEqual([row["id"] for row in result["modules"]], ["linux.target", "core"])
        self.assertEqual(len(self.read), 2)

    def test_lzma_alone_accepts_a_following_uncompressed_member(self):
        leaf = newc("lib/modules/leaf.ko", module("leaf", "core"))
        core = newc("lib/modules/core.ko", module("core"))
        data = lzma.compress(leaf, format=lzma.FORMAT_ALONE) + core
        self.source.write_bytes(data)
        self.assertEqual(len(self.select()["modules"]), 2)

    def test_ramdisk_limits_include_bzip2_and_lzma_alone(self):
        raw = newc("lib/modules/leaf.ko", module("leaf"))
        for compress in (bz2.compress, lambda b: lzma.compress(b, format=lzma.FORMAT_ALONE)):
            with self.subTest(magic=compress(b"")[:3]):
                valid = compress(raw)
                self.source.write_bytes(valid[:-1])
                with self.assertRaisesRegex(ValueError, "compressed ramdisk"):
                    self.select()
                self.source.write_bytes(compress(raw + bytes(65536)))
                with patch.object(package, "MAX_BYTES", 1024), self.assertRaisesRegex(ValueError, "limit"):
                    self.select()
                self.assertFalse(self.stage.exists())
        # Fail on a bad trailing stream even when the first file is usable.
        broken = bytearray(bz2.compress(raw))
        broken[5] ^= 1
        self.source.write_bytes(raw + broken)
        with self.assertRaisesRegex(ValueError, "invalid compressed ramdisk"):
            self.select()
        self.assertFalse(self.stage.exists())
        self.assertFalse(self.read)

    def test_leading_ramdisk_padding_does_not_hide_the_first_member(self):
        leaf = newc("lib/modules/leaf.ko", module("leaf"))
        for i, data in enumerate((leaf, gzip.compress(leaf), bz2.compress(leaf))):
            self.source.write_bytes(bytes(65539) + data)
            stage = self.root / f"padded-{i}"
            with package.module_package(self.source, "lib/modules", stage, 30) as files:
                self.assertEqual(files.materialize("leaf").read_bytes(), module("leaf"))

    def test_cpio_links_are_never_providers(self):
        name = "lib/modules/leaf.ko"
        self.source.write_bytes(newc(name, b"../other.ko", mode=0o120777) +
                                newc(name, b"hardlink", links=2) +
                                newc(name, module("leaf")))
        self.assertEqual(len(self.select()["modules"]), 1)
        self.assertEqual(len(self.read), 1)

    def test_uki_uses_only_verified_initrd_bytes(self):
        tree = "usr/lib/modules/"
        name = tree + "leaf.ko"
        # Span the digest reader's chunk boundary, with decoys on both sides.
        start = (1 << 20) - 64
        first = newc(name, module("leaf", "provider"), crc=True)
        second = newc(tree + "provider.ko", module("provider"))
        installed = first + gzip.compress(second)
        decoy = newc(name, b"outside .initrd")
        image = (b"MZ" + decoy).ljust(start, b"\0") + installed + decoy
        self.source.write_bytes(image)
        header = {"unified_kernel_image": True,
                  "initrd_offset": start, "initrd_size": len(installed),
                  "input_sha256": hashlib.sha256(image).hexdigest()}

        def prepare(**changes):
            def observe(path):
                self.assertEqual(path, self.source.resolve())
                return {"linux_boot": dict(header, **changes)}
            with package.module_package(self.source, "usr/lib/modules", self.stage,
                                        30, headers=observe) as files:
                return catalogue(Path("leaf.ko"), None, [], self.headers, files)

        for changes in ({"unified_kernel_image": False}, {"initrd_offset": -1},
                        {"initrd_offset": True}, {"initrd_size": None},
                        {"initrd_size": 0}, {"initrd_size": len(image)},
                        {"input_sha256": "0" * 64}):
            with self.subTest(changes=changes), self.assertRaisesRegex(ValueError, "UKI|unified"):
                prepare(**changes)
            self.assertFalse(self.stage.exists())
        self.source.write_bytes(image[:-1] + b"!")
        with self.assertRaisesRegex(ValueError, "digest"):
            prepare()
        self.assertFalse(self.stage.exists())
        self.source.write_bytes(image)
        result = prepare()
        self.assertEqual([item["id"] for item in result["modules"]],
                         ["linux.target", "provider"])
        self.assertEqual(len(list(self.stage.iterdir())), 2)

    def test_newc_malformed_members_never_stage_a_prefix(self):
        good = newc("lib/modules/leaf.ko", module("leaf"), crc=True)
        for data in (good[:-5], good + b"broken", good + newc("lib/modules/../bad.ko"),
                     good[:80] + b"Q" + good[81:], good.replace(b"leaf.ko\0", b"leaf.ko!"),
                     good.replace(b"aarch64", b"AARCH64"), gzip.compress(good)[:-1],
                     lzma.compress(good)[:-1], good + gzip.compress(gzip.compress(good))):
            with self.subTest(size=len(data)):
                self.source.write_bytes(data)
                with self.assertRaises((ValueError, EOFError)):
                    self.select()
                self.assertFalse(self.stage.exists())
        self.source.write_bytes(gzip.compress(good + bytes(65536)))
        with patch.object(package, "MAX_BYTES", 1024), self.assertRaisesRegex(ValueError, "limit"):
            self.select()
        self.source.write_bytes(good + newc("TRAILER!!!"))
        with patch.object(package, "MAX_ENTRIES", 1), self.assertRaisesRegex(ValueError, "entries"):
            self.select()
        self.assertFalse(self.stage.exists())

    def test_bootconfig_checksum_and_grub_padding_preserve_the_module_archive(self):
        payload = newc("lib/modules/leaf.ko", module("leaf")) + newc("TRAILER!!!")
        config = b'kernel.printk_devkmsg = on\n# note\n\0\0'
        for name, body in (("raw", payload), ("gzip", gzip.compress(payload)),
                           ("xz", lzma.compress(payload))):
            for padding in range(4):
                with self.subTest(name=name, padding=padding):
                    self.stage = self.root / f"stage-{name}-{padding}"
                    self.source.write_bytes(with_bootconfig(body, config, padding))
                    data = self.load_command("--list-bootconfig", no_cli=True)
                    self.assertEqual(data, {"source": "initramfs", "bootconfig": {
                        "offset": len(body), "size": len(config), "trailing_nuls": 2,
                        "checksum": sum(config), "padding": padding, "text": config[:-2].decode()}})
                    self.assertFalse(self.stage.exists())
                    self.assertEqual(len(self.select()["modules"]), 1)

    def test_corrupt_footer_is_not_a_compressed_member_or_a_partial_catalogue(self):
        body = newc("lib/modules/leaf.ko", module("leaf"))
        good = with_bootconfig(body, b"key = value\n")
        wrong = bytearray(good)
        wrong[len(body)] ^= 1
        for data, diagnostic in (
                (wrong, "checksum"),
                (good[:-20] + struct.pack("<I", len(good)) + good[-16:], "length"),
                (with_bootconfig(body, b""), "length"),
                (with_bootconfig(body, b"x" * 32769), "length")):
            with self.subTest(diagnostic=diagnostic):
                self.source.write_bytes(data)
                self.load_command("--list-bootconfig", failure=diagnostic)
                with self.assertRaisesRegex(ValueError, diagnostic):
                    self.select()
                self.assertFalse(self.stage.exists())
                self.assertFalse(self.read)
        self.source.write_bytes(body)
        self.assertIsNone(self.load_command("--list-bootconfig")["bootconfig"])

    def test_vendor_configuration_is_separate_from_the_fragment_table(self):
        img = vendor_boot(4, [(b"base", 1, newc("lib/modules/leaf.ko", module("leaf")))])
        base = len(img) - 4096
        for raw in (b"board = one\n", with_bootconfig(b"", b"board = one\n")):
            data = bytearray(img[:base] + raw + bytes(127))
            struct.pack_into("<I", data, 2124, len(raw))
            self.source.write_bytes(data)
            layout = self.load_command("--list-ramdisks", no_cli=True)
            self.assertEqual((layout["bootconfig_offset"], layout["bootconfig_size"]), (base, len(raw)))
            view = self.load_command("--list-bootconfig", no_cli=True)
            self.assertEqual(view["source"], "vendor_boot")
            self.assertEqual(view["bootconfig"]["text"], "board = one\n")
            self.assertEqual(view["bootconfig"]["offset"], base)
        data[base] ^= 1
        self.source.write_bytes(data)
        self.load_command("--list-bootconfig", failure="checksum")
        self.source.write_bytes(vendor_boot(3, [(b"", 0, b"none")]))
        self.assertIsNone(self.load_command("--list-bootconfig")["bootconfig"])

    def test_uki_bootconfig_uses_digest_bound_offsets(self):
        archive = gzip.compress(newc("TRAILER!!!"))
        section = with_bootconfig(archive, b"demo = \xff\n")
        start = 512
        data = b"MZ".ljust(start, b"\0") + section + with_bootconfig(b"", b"decoy")
        header = {"unified_kernel_image": True, "initrd_offset": start, "initrd_size": len(section),
                  "input_sha256": hashlib.sha256(data).hexdigest()}

        def read():
            return package.package_bootconfig(io.BytesIO(data), lambda: {"linux_boot": header})

        result = read()
        self.assertEqual(result["source"], "uki")
        self.assertEqual(result["bootconfig"]["offset"], start + len(archive))
        self.assertEqual(bytes.fromhex(result["bootconfig"]["text_hex"]), b"demo = \xff\n")
        header["input_sha256"] = "0" * 64
        with self.assertRaisesRegex(ValueError, "digest"):
            read()

    def test_bootconfig_cannot_consume_bytes_outside_the_init_boot_ramdisk(self):
        archive = newc("lib/modules/leaf.ko", module("leaf"))
        section = with_bootconfig(archive, b"androidboot.mode = normal\n")
        header = bytearray(4096)
        header[:8] = b"ANDROID!"
        struct.pack_into("<I", header, 40, 4)
        struct.pack_into("<I", header, 20, 1584)
        struct.pack_into("<I", header, 12, len(section))
        self.source.write_bytes(header + section + with_bootconfig(b"", b"ignored"))
        config = self.load_command("--list-bootconfig", no_cli=True)
        self.assertEqual(config["source"], "boot")
        self.assertEqual(config["bootconfig"]["offset"], len(header) + len(archive))
        self.assertEqual(config["bootconfig"]["text"], "androidboot.mode = normal\n")
        corrupt = bytearray(section)
        struct.pack_into("<I", corrupt, len(corrupt) - 20, len(corrupt))
        self.source.write_bytes(header + corrupt)
        self.load_command("--list-bootconfig", failure="length")
        self.assertFalse(self.stage.exists())

    def test_boot_uses_only_the_ramdisk_extent_including_v4_init_boot(self):
        name = "lib/modules/leaf.ko"
        wrong = newc(name, b"outside the ramdisk")
        data = gzip.compress(newc(name, module("leaf")))
        for version, hsize in enumerate((1632, 1648, 1660, 1580, 1584)):
            with self.subTest(version=version):
                page = 4096 if version >= 3 else 2048
                boot = bytearray(page)
                boot[:8] = b"ANDROID!"
                struct.pack_into("<I", boot, 40, version)
                if version < 3:
                    struct.pack_into("<I", boot, 36, page)
                if version:
                    struct.pack_into("<I", boot, 20 if version >= 3 else 1644, hsize)
                kernel = b"" if version == 4 else wrong * 19
                struct.pack_into("<I", boot, 8, len(kernel))
                struct.pack_into("<I", boot, 12 if version >= 3 else 16, len(data))
                boot.extend(kernel + bytes(-len(kernel) % page))
                self.source.write_bytes(boot + data + wrong)
                self.stage = self.root / f"v{version}"
                self.assertEqual(len(self.select()["modules"]), 1)
                self.stage = self.root / "unused"
                self.source.write_bytes(boot + data[:-1])
                with self.assertRaisesRegex(ValueError, "extent"):
                    self.select()
                self.assertFalse(self.stage.exists())

    def test_vendor_dtb_selection_is_independent_of_ramdisk_index(self):
        dtb = (struct.pack(">10I", 0xd00dfeed, 72, 56, 72, 40, 17, 16, 0, 0, 16)
               + bytes(16) + struct.pack(">4I", 1, 0, 2, 9))
        for version in (3, 4):
            fragments = [(b"base", 1, dtb), (b"recovery", 2, b"more")]
            raw = vendor_boot(version, fragments, page=2048, dtb=dtb * 2)
            with self.assertRaisesRegex(ValueError, "--dtb-index"):
                read_tree(io.BytesIO(raw))
            self.assertEqual(read_tree(io.BytesIO(raw), 1), {"/": {}})
            with self.assertRaisesRegex(ValueError, "DTB"):
                read_tree(io.BytesIO(raw[:6144]))
            with self.assertRaisesRegex(ValueError, "no DTB"):
                read_tree(io.BytesIO(vendor_boot(version, fragments, dtb=b"")))

    def test_vendor_v3_alignment_and_v4_fragment_selection(self):
        path = "lib/modules/leaf.ko"
        good = gzip.compress(newc(path, module("leaf")))
        wrong = gzip.compress(newc(path, b"recovery only"))
        self.source.write_bytes(vendor_boot(3, [(b"", 0, good)], page=2048))
        with self.assertRaisesRegex(ValueError, "requires vendor_boot v4"):
            self.select(index=0)
        with package.module_package(self.source, "lib/modules", self.root / "v3", 30) as files:
            self.assertEqual(files.materialize("leaf").read_bytes(), module("leaf"))
        self.source.write_bytes(vendor_boot(4, [(b"rescue", 2, wrong), (b"drivers", 3, good)]))
        for choice in (None, -1, 2):
            with self.assertRaisesRegex(ValueError, "rescue.*drivers"):
                self.select(index=choice)
            self.assertFalse(self.stage.exists())
        self.assertEqual(len(self.select(index=1)["modules"]), 1)
        self.assertEqual(len(self.read), 1)

    def test_vendor_fragment_manifest_uses_file_offsets_and_table_order(self):
        data = bytearray(vendor_boot(4, [(b"drivers", 3, b"driver bytes"),
                                         (b"base", 1, b"base bytes")]))
        table = 3 * 4096
        board = [1, 0x80000000, *range(14)]
        struct.pack_into("<16I", data, table + 44, *board)
        data[table:table + 216] = data[table + 108:table + 216] + data[table:table + 108]
        result = package.ramdisk.vendor_manifest(io.BytesIO(data))
        self.assertEqual(result["version"], 4)
        self.assertEqual(result["ramdisk_size"], 22)
        self.assertEqual(data[result["dtb_offset"]:result["dtb_offset"] + result["dtb_size"]], b"dtb")
        parts = result["fragments"]
        self.assertEqual([(p["index"], p["name"], p["type"]) for p in parts],
                         [(0, "base", "platform"), (1, "drivers", "dlkm")])
        self.assertEqual(parts[1]["board_id"], board)
        for entry, expected in zip(parts, (b"base bytes", b"driver bytes")):
            off = entry["offset"]
            self.assertEqual(data[off:off + entry["size"]], expected)
        single = package.ramdisk.vendor_manifest(io.BytesIO(vendor_boot(3, [(b"", 0, b"data")])))
        self.assertEqual((single["version"], single["fragments"]), (3, []))

    def test_vendor_modules_can_span_selected_fragments_without_fallback(self):
        leaf = newc("lib/modules/leaf.ko", module("leaf", "core"))
        core = newc("lib/modules/core.ko", module("core"))
        recovery = newc("lib/modules/core.ko", b"recovery only")
        self.source.write_bytes(vendor_boot(4, [(b"base", 1, gzip.compress(core)),
                                                (b"recovery", 2, recovery),
                                                (b"drivers", 3, lzma.compress(leaf)),
                                                (b"unselected", 0, b"not CPIO")]))
        for choice, error in (([2], "missing"), ([2, 2], "duplicate"),
                              ([2, 4], "ramdisk-index"), ([2, 0, 1], "ambiguous")):
            with self.subTest(choice=choice), self.assertRaisesRegex(ValueError, error):
                self.select(index=choice)
            self.assertFalse(self.stage.exists())
        result = self.select(index=[2, 0])
        self.assertEqual([row["id"] for row in result["modules"]], ["linux.target", "core"])
        self.assertEqual(len(list(self.stage.iterdir())), 2)

    def test_vendor_selected_fragments_share_all_ramdisk_limits(self):
        first = gzip.compress(newc("lib/modules/leaf.ko", module("leaf")) + bytes(700))
        last = gzip.compress(newc("lib/modules/unused.ko", module("unused")) + bytes(700))
        self.source.write_bytes(vendor_boot(4, [(b"one", 1, first), (b"two", 3, last)]))
        for owner, name, limit, error in (
                (package, "MAX_BYTES", max(len(first), len(last)), "oversized"),
                (package, "MAX_BYTES", 1024, "limit"),
                (package, "MAX_ENTRIES", 1, "entries"),
                (package.ramdisk, "MAX_MEMBERS", 1, "excessive")):
            with self.subTest(name=name, limit=limit), patch.object(owner, name, limit):
                with self.assertRaisesRegex(ValueError, error):
                    self.select(index=[0, 1])
                self.assertFalse(self.stage.exists())

    def test_v4_validates_the_entire_table_before_selection(self):
        data = newc("lib/modules/leaf.ko", module("leaf"))
        image = vendor_boot(4, [(b"one", 1, data), (b"two", 3, data)])
        table = 3 * 4096
        for offset, word in ((12, 3000), (2096, 2112), (2112, 99), (2116, 0xffffffff),
                             (2120, 107), (2124, 0xffffffff), (table, 0xffffffff),
                             (table + 108 + 4, 0), (table + 108 + 8, 99)):
            changed = bytearray(image)
            struct.pack_into("<I", changed, offset, word)
            self.source.write_bytes(changed)
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                self.select(index=0)
            self.assertFalse(self.stage.exists())
        for bad in (image.replace(b"two\0", b"one\0"), image[:table + 212]):
            self.source.write_bytes(bad)
            with self.assertRaises(ValueError):
                self.select(index=0)
        self.source.write_bytes(vendor_boot(4, [(b"only", 3, data)]))
        self.assertEqual(len(self.select()["modules"]), 1)

    def test_legacy_lz4_blocks_when_available(self):
        try:
            import lz4.block
        except ImportError:
            self.skipTest("optional lz4 package unavailable")
        data = newc("lib/modules/leaf.ko", module("leaf"))
        block = lz4.block.compress(data, store_size=False)
        raw = b"\x02\x21\x4c\x18" + struct.pack("<I", len(block)) + block
        self.source.write_bytes(raw[:-1])
        with self.assertRaises(ValueError):
            self.select()
        self.source.write_bytes(raw)
        self.assertEqual(len(self.select()["modules"]), 1)

    def test_zstd_member_when_available(self):
        try:
            from compression import zstd
        except ImportError:
            try:
                from backports import zstd
            except ImportError:
                self.skipTest("optional Zstd module unavailable")
        data = newc("lib/modules/leaf.ko", module("leaf"))
        self.source.write_bytes(zstd.compress(data))
        self.assertEqual(len(self.select()["modules"]), 1)

    def test_package_preserves_a_bzip2_module_for_the_native_loader(self):
        packed = bz2.compress(module("leaf"))
        self.source.write_bytes(newc("lib/modules/leaf.ko.bz2", packed))
        with package.module_package(self.source, "lib/modules", self.stage, 30) as files:
            self.assertEqual(files.materialize("leaf").read_bytes(), packed)

    def test_minimal_closure_and_hyphen_normalization(self):
        self.archive([
            ("./lib/modules/6.1/kernel/net/leaf.ko.gz", module("leaf", "left", "right")),
            ("./lib/modules/6.1/kernel/left.ko", module("left", "base-unit")),
            ("./lib/modules/6.1/kernel/right.ko", module("right", "base_unit")),
            ("./lib/modules/6.1/kernel/base-unit.ko.zst", module("base_unit")),
            ("./flatten/lib/modules/leaf.ko.gz", b"unrelated copy"),
            ("./lib/modules/unused.ko", b"never read this"),
            ("./lib/modules/base-unit.ko", None),
        ])
        result = self.select()
        self.assertEqual([m["id"] for m in result["modules"]],
                         ["linux.target", "left", "right", "base_unit"])
        paths = [Path(m["image"]) for m in result["modules"]]
        self.assertEqual(self.read, [p.name for p in paths])
        self.assertEqual(set(self.stage.iterdir()), set(paths))
        self.assertTrue(all(p.is_file() and not p.is_symlink() for p in paths))

    def test_explicit_tree_and_external_provider(self):
        self.archive([("unstripped/leaf.ko", module("leaf", "provider"))], "w")
        extra = self.root / "external"
        extra.mkdir()
        provider = extra / "provider.ko.xz"
        provider.write_bytes(module("provider"))
        result = self.select(root="unstripped", extras=[extra])
        self.assertEqual(Path(result["modules"][1]["image"]), provider.resolve())
        self.assertEqual(len(list(self.stage.iterdir())), 1)

    def test_no_traversal_and_no_implicit_link_following(self):
        for name, data in [("lib/modules/../leaf.ko", module("leaf")),
                           ("lib/modules/leaf.ko", None),
                           ("other/leaf.ko", module("leaf"))]:
            with self.subTest(name=name):
                self.archive([(name, data)])
                with self.assertRaises(ValueError):
                    self.select()
                self.assertFalse(self.stage.exists())
                self.assertFalse((self.root / "leaf.ko").exists())
        for root in ("../lib/modules", "lib/../modules", "a\nb", "/tmp", "."):
            with self.assertRaises(ValueError):
                self.select(root=root)

    def test_preexisting_directory_is_preserved(self):
        self.stage.mkdir()
        marker = self.stage / "keep"
        marker.write_bytes(b"owner data")
        self.archive([("lib/modules/leaf.ko", module("leaf"))])
        with self.assertRaises(FileExistsError):
            self.select()
        self.assertEqual(list(self.stage.iterdir()), [marker])
        self.assertEqual(marker.read_bytes(), b"owner data")

    def test_bad_provider_removes_only_staged_files(self):
        for providers in ([], [("base.ko", module("wrong"))],
                          [("base.ko", module("base", arch="x86_64"))],
                          [("base.ko", b"invalid metadata")],
                          [("base.ko", module("base")), ("sub/base.ko", b"second")]):
            with self.subTest(providers=providers):
                self.archive([("lib/modules/leaf.ko", module("leaf", "base"))] +
                             [("lib/modules/" + name, data) for name, data in providers])
                with self.assertRaises(ValueError):
                    self.select()
                self.assertFalse(self.stage.exists())
                self.assertTrue(self.source.is_file())

    def test_cross_source_ambiguity_and_primary_identity(self):
        extra = self.root / "extra"
        extra.mkdir()
        (extra / "a_b.ko").write_bytes(module("a_b"))
        self.archive([("lib/modules/leaf.ko", module("leaf", "a_b")),
                      ("lib/modules/a-b.ko", module("a_b"))])
        with self.assertRaisesRegex(ValueError, "ambiguous"):
            self.select(extras=[extra])
        self.assertFalse(self.stage.exists())
        self.archive([("lib/modules/leaf.ko", module("other"))])
        with self.assertRaisesRegex(ValueError, "provides other"):
            self.select()
        self.assertFalse(self.stage.exists())

    def test_archive_limits(self):
        self.archive([("lib/modules/leaf.ko", module("leaf"))])
        with patch.object(package, "MAX_BYTES", 512), self.assertRaises(ValueError):
            self.select()
        with patch.object(package, "MAX_ENTRIES", 0), self.assertRaises(ValueError):
            self.select()
        self.assertFalse(self.stage.exists())

    def test_sparse_partition_has_a_private_lifetime_and_exact_raw_bytes(self):
        for erofs, magic in ((False, bytes(1080) + b"\x53\xef"),
                             (True, bytes(1024) + b"\xe2\xe1\xf5\xe0")):
            data, expanded = sparse_partition(magic)
            self.source.write_bytes(data)
            self.stage = self.root / ("erofs" if erofs else "ext4")
            with self.subTest(erofs=erofs), patch.object(package, "Partition") as reader:
                reader.return_value.entries.return_value = [("leaf.ko", 9)]
                with package.module_package(self.source, "lib/modules", self.stage, 30) as files:
                    path, kind, timeout = reader.call_args.args
                    self.assertEqual((kind, timeout), (erofs, 30))
                    self.assertNotEqual(self.source, path)
                    self.assertEqual(path.read_bytes(), expanded)
                    self.assertEqual(list(files.index), ["leaf"])
                self.assertFalse(path.exists())
                self.assertEqual(self.source.read_bytes(), data)

    def test_sparse_errors_precede_reader_and_staging(self):
        good, _ = sparse_partition(bytes(1080) + b"\x53\xef")
        invalid_fs, _ = sparse_partition(b"unrecognized")
        broken = [good[:17], good[:-1], good + b"overlay", invalid_fs]
        for pos, fmt, value in ((4, "H", 2), (8, "H", 27), (10, "H", 11),
                                (12, "I", 4095), (16, "I", 0xffffffff),
                                (16, "I", 4), (20, "I", 65537), (24, "I", 1),
                                (32, "H", 0xEEEE), (36, "I", 4), (40, "I", 64),
                                (48 + 4096 + 16, "I", 0), (len(good) - 4, "I", 0)):
            data = bytearray(good)
            struct.pack_into("<" + fmt, data, pos, value)
            broken.append(data)
        with patch.object(package, "Partition") as reader:
            for i, data in enumerate(broken):
                self.source.write_bytes(data)
                with self.subTest(i=i), self.assertRaisesRegex(ValueError, "sparse"):
                    self.select()
                self.assertFalse(self.stage.exists())
            reader.assert_not_called()

    def test_read_only_inode_enumeration(self):
        for erofs, root, child in (
            (False, b"/10/040755/0/0/.//\n/12/040755/0/0/kernel//\n",
             b"/13/120777/0/0/link.ko/4/\n/21/100644/0/0/leaf.ko/11/\n"),
            (True, b"Path : /lib/modules\n NID TYPE FILENAME\n 10 2 .\n 12 2 kernel\n",
             b" NID TYPE FILENAME\n 13 7 link.ko\n 21 1 leaf.ko\n"),
        ):
            with self.subTest(erofs=erofs), patch.object(package.shutil, "which",
                                                        return_value="reader"):
                reader = package.Partition(self.source, erofs, 30)
                seen = []

                def query(target, limit):
                    seen.append(target)
                    return {"lib/modules": root, 12: child}[target]

                reader.query = query
                self.assertEqual(list(reader.entries("lib/modules")), [("kernel/leaf.ko", 21)])
                self.assertEqual(seen, ["lib/modules", 12])


class LinuxModuleSymbolTests(unittest.TestCase):
    def setUp(self):
        self.modules = {"leaf_driver": ("leaf", ["bus"]), "bus": ("bus", ["base"]),
                        "base": ("base", [])}
        self.kernel = {"arch": "x86", "exports": [{"name": "module_layout", "crc": 0}]}
        self.tables = {p: {"arch": "x86", "imports": [], "versions": []}
                       for p, _ in self.modules.values()}
        self.export = {"name": "shared", "crc": 0xffffffff}
        self.tables["base"]["exports"] = [self.export]
        self.tables["leaf"]["imports"] = [{"name": "shared", "binding": "global"}]
        self.records = {}

    def check(self):
        return check_module_symbols(self.kernel, self.modules, self.tables.__getitem__,
                                    self.records.__getitem__)

    def test_transitive_export_weak_import_and_zero_crc(self):
        self.tables["leaf"]["imports"].append({"name": "absent", "binding": "weak"})
        self.tables["leaf"]["versions"] = [{"name": "module_layout", "crc": 0},
                                          {"name": "shared", "crc": 0xffffffff}]
        self.assertEqual(self.check(), {"symbols": 2, "versions": 2, "weak": 1})
        self.tables["leaf"]["imports"][-1]["binding"] = "global"
        with self.assertRaisesRegex(ValueError, "no kernel or dependency export for absent"):
            self.check()

    def test_sibling_provider_is_outside_the_consumers_dependencies(self):
        # Parse base first. Its export is already indexed when bus is checked.
        self.modules = {"base": ("base", []), "bus": ("bus", []),
                        "leaf_driver": ("leaf", ["bus", "base"])}
        self.tables["bus"]["imports"] = self.tables["leaf"]["imports"]
        with self.assertRaisesRegex(ValueError, "bus: no kernel or dependency export for shared"):
            self.check()

    def test_kernel_namespace_and_crc_are_independent_checks(self):
        self.kernel["exports"].append({"name": "alloc", "namespace": "DMA_BUF", "crc": 5})
        self.tables["leaf"]["imports"].append({"name": "alloc", "binding": "global"})
        self.tables["leaf"]["versions"] = [{"name": "alloc", "crc": 5}]
        self.records["leaf"] = [{"key": "import_ns", "value": "DMA"}]
        with self.assertRaisesRegex(ValueError, "alloc from vmlinux requires import_ns"):
            self.check()
        self.records["leaf"].append({"key": "import_ns", "value": "DMA_BUF"})
        self.assertEqual(self.check(), {"symbols": 2, "namespaces": 1, "versions": 1})
        self.tables["leaf"]["versions"][0]["crc"] = 0
        with self.assertRaisesRegex(ValueError, "requires CRC 0x00000000, got 0x00000005"):
            self.check()

    def test_ambiguous_exports_cycles_and_unavailable_crc(self):
        self.tables["leaf"]["versions"] = [{"name": "shared", "crc": 42}]
        del self.export["crc"]
        with self.assertRaisesRegex(ValueError, "shared from base lacks required CRC"):
            self.check()
        self.tables["bus"]["exports"] = [self.export]
        with self.assertRaisesRegex(ValueError, "ambiguous kernel export: shared"):
            self.check()
        self.modules["base"][1].append("bus")
        with self.assertRaisesRegex(ValueError, "cyclic module dependency"):
            self.check()

    def test_namespace_declarations_belong_to_the_consumer_and_preserve_bytes(self):
        self.export["namespace_hex"] = b"BUS\xff".hex()
        self.records = {"bus": [{"raw_hex": b"import_ns=BUS\xff".hex()}],
                        "leaf": [{"key": "import_ns", "value": "BUS"},
                                 {"raw_hex": b"other=BUS\xff".hex()}]}
        with self.assertRaisesRegex(ValueError, "leaf_driver: shared from base requires import_ns"):
            self.check()
        self.records["leaf"].extend(self.records["bus"])
        self.assertEqual(self.check()["namespaces"], 1)

    def test_module_restriction_uses_the_name_not_the_file_or_an_import_record(self):
        for allowed in ("leaf-driver", "first,leaf_dr*", "leaf-*", "*"):
            self.export["namespace"] = "module:" + allowed
            self.assertEqual(self.check()["namespaces"], 1)
        for denied in ("leaf", "leaf*driver", "leaf_driver_extra", "bus,base"):
            self.export["namespace"] = "module:" + denied
            self.records["leaf"] = [{"key": "import_ns", "value": self.export["namespace"]}]
            with self.assertRaisesRegex(ValueError, "excludes this module"):
                self.check()


if __name__ == "__main__":
    unittest.main()
