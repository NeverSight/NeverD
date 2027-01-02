#!/usr/bin/env python3
"""Read a single flattened device tree for a Linux guest, entirely offline."""
from __future__ import annotations

import argparse
from contextlib import contextmanager
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
from typing import NamedTuple
import zlib

if __package__:
    from .linux_image_zip import selected_images
    from .linux_initramfs import (ANDROID_BOOT, APPENDED_KERNELS, VENDOR_BOOT,
                                  android_dtb_extent, appended_dtb_extent, vendor_dtb_extent)
else:
    from linux_image_zip import selected_images
    from linux_initramfs import (ANDROID_BOOT, APPENDED_KERNELS, VENDOR_BOOT,
                                 android_dtb_extent, appended_dtb_extent, vendor_dtb_extent)

MAGIC = 0xD00DFEED
TABLE_MAGIC = b"\xd7\xb7\xab\x1e"
HEADER = struct.Struct(">10I")
BEGIN_NODE, END_NODE, PROP, NOP, END = 1, 2, 3, 4, 9
MAX_TREE = 16 << 20
MAX_BLOBS = 256
MAX_ENTRIES = 262144
MAX_DEPTH = 128
MAX_NAME = 255
OVERLAY_NAMES = ("__overlay__", "__fixups__", "__local_fixups__")
PROC = "/proc/device-tree/"
SYSFS = "/sys/firmware/devicetree/base/"


def _name(blob, start, end):
    nul = blob.find(b"\0", start, min(end, start + MAX_NAME + 1))
    if nul < 0:
        raise ValueError("unterminated or oversized FDT name")
    value = blob[start:nul]
    if (value in (b".", b"..") or b"/" in value or
            any(c < 0x21 or c > 0x7e for c in value)):
        raise ValueError("invalid FDT path component")
    return value.decode("ascii"), nul + 1


def parse_tree(blob):
    """Validate a complete version 17 FDT and return raw bytes by node path."""
    return _parse_tree(blob, overlay=False)


def _parse_tree(blob, *, overlay):
    if not HEADER.size <= len(blob) <= MAX_TREE:
        raise ValueError("invalid FDT size")
    magic, total, pos, strings, reserved, version, compat, _, names, size = HEADER.unpack_from(blob)
    end = pos + size
    if (magic != MAGIC or total != len(blob) or (version, compat) != (17, 16)
            or reserved % 8 or pos % 4 or size % 4
            or not HEADER.size <= reserved < pos < end <= strings <= strings + names <= total):
        raise ValueError("invalid FDT header, version or block bounds")
    # The reservation block must end with a pair of zero 64-bit cells.
    for i in range(4096):
        off = reserved + 16 * i
        if off + 16 > pos:
            raise ValueError("unterminated FDT memory reservation block")
        if struct.unpack_from(">QQ", blob, off) == (0, 0):
            break
    else:
        raise ValueError("too many FDT reserved regions")

    def padded(next_pos):
        aligned = (next_pos + 3) & ~3
        # libfdt advances to the next aligned token. A shortened property
        # may leave old data in the gap. Never return it as property bytes.
        if aligned > end:
            raise ValueError("invalid FDT value length or alignment")
        return aligned

    stack = []
    nodes = {}
    paths = entries = tokens = 0
    properties = False
    while pos < end:
        tokens += 1
        if tokens > 3 * MAX_ENTRIES:
            raise ValueError("FDT token limit exceeded")
        token, = struct.unpack_from(">I", blob, pos)
        pos += 4
        if token == NOP:
            continue
        if token == END:
            if stack or not nodes or pos != end:
                raise ValueError("premature or misplaced FDT end token")
            return nodes
        if token == END_NODE:
            if not stack:
                raise ValueError("unmatched FDT end node")
            stack.pop()
            properties = False
            continue
        entries += 1
        if entries > MAX_ENTRIES:
            raise ValueError("FDT entry limit exceeded")
        if token == BEGIN_NODE:
            name, after = _name(blob, pos, end)
            pos = padded(after)
            if len(stack) >= MAX_DEPTH or bool(stack) != bool(name):
                raise ValueError("invalid FDT root, name or depth")
            if not overlay and name in OVERLAY_NAMES:
                raise ValueError("select a complete device tree without pending overlays")
            path = stack[-1].rstrip("/") + "/" + name if stack else "/"
            paths += len(path)
            if len(path) > 4095 or paths > MAX_TREE or path in nodes:
                raise ValueError("oversized or duplicate FDT node path")
            stack.append(path)
            nodes[path] = {}
            properties = True
            continue
        if token != PROP or not properties or not stack or pos + 8 > end:
            raise ValueError("invalid FDT token or property order")
        length, offset = struct.unpack_from(">II", blob, pos)
        pos += 8
        name, _ = _name(blob, strings + offset, strings + names)
        paths += len(name)
        if paths > MAX_TREE:
            raise ValueError("FDT name budget exceeded")
        if not name or name in nodes[stack[-1]]:
            raise ValueError("empty or duplicate FDT property name")
        next_pos = padded(pos + length)
        nodes[stack[-1]][name] = blob[pos:pos + length]
        pos = next_pos
    raise ValueError("missing FDT end token")


class _TreeImage(NamedTuple):
    offset: int
    size: int
    encoding: int = 0
    table: tuple | None = None


def _concatenated(source, start, end):
    # A raw partition can be rounded up to the next OTA block. Do not
    # relax the extent declared inside boot or vendor_boot.
    raw = start == 0
    images = []
    while start < end:
        source.seek(start)
        remaining = end - start
        prefix = source.read(min(8, remaining))
        if (raw and images and prefix.startswith(b"\0") and
                any(remaining < block and end % block == 0 for block in
                    (512, 1024, 2048, 4096, 8192, 16384, 32768, 65536))):
            tail = prefix + source.read(remaining - len(prefix))
            if tail == bytes(remaining):
                break
        if len(prefix) != 8 or len(images) >= MAX_BLOBS:
            raise ValueError("truncated or excessive DTB list")
        magic, total = struct.unpack(">II", prefix)
        if magic != MAGIC or not HEADER.size <= total <= min(MAX_TREE, end - start):
            raise ValueError("invalid DTB magic or totalsize")
        images.append(_TreeImage(start, total))
        start += total
    return images


def _table(source, start, end):
    """Android DT table v0/v1, including exact aliases for shared payloads."""
    source.seek(start)
    header = source.read(min(end - start, 32))
    if len(header) != 32:
        raise ValueError("truncated Android DT table")
    _, size, header_size, stride, count, offset, page, version = struct.unpack(">8I", header)
    entries_end = offset + count * stride
    if (version not in (0, 1) or header_size != 32 or stride != 32
            or not 1 <= count <= MAX_BLOBS or offset < header_size or offset % 4
            or entries_end > size or start + size > end
            or not page or page & (page - 1)):
        raise ValueError("invalid Android DT table bounds")
    source.seek(start + offset)
    entries = source.read(count * stride)
    if len(entries) != count * stride:
        raise ValueError("truncated Android DT entries")
    images = []
    for length, pos, board_id, rev, *extra in struct.iter_unpack(">8I", entries):
        encoding = (extra[0] & 15) if version else 0
        if (not 0 < length <= MAX_TREE or pos < entries_end or pos + length > size
                or encoding not in (0, 1, 2)):
            raise ValueError("invalid Android DT entry extent or compression")
        images.append(_TreeImage(start + pos, length, encoding, (version, board_id, rev, *extra)))
    last = 0
    for pos, length, _ in sorted({(i.offset, i.size, i.encoding) for i in images}):
        if pos < last:
            raise ValueError("overlapping Android DT entries")
        last = pos + length
    return images


def _tree_images(source):
    """Use declared DTB extents. Never scan for a magic sequence in payload data."""
    end = source.seek(0, 2)
    start = 0
    source.seek(start)
    prefix = source.read(8)
    if prefix in (ANDROID_BOOT, VENDOR_BOOT):
        extent = vendor_dtb_extent if prefix == VENDOR_BOOT else android_dtb_extent
        start, length = extent(source, end)
        end = start + length
    elif prefix.startswith(APPENDED_KERNELS):
        start, length = appended_dtb_extent(source, 0, end)
        end = start + length
    source.seek(start)
    if source.read(min(4, end - start)) == TABLE_MAGIC:
        images = _table(source, start, end)
    else:
        images = _concatenated(source, start, end)
    if not images:
        raise ValueError("no device tree")
    return images


def _tree_bytes(source, index, selector):
    images = _tree_images(source)
    if index is None and len(images) == 1:
        index = 0
    if type(index) is not int or not 0 <= index < len(images):
        raise ValueError(f"select {selector} in [0, {len(images)})")
    return _read_image(source, images[index])


def _read_image(source, image):
    source.seek(image.offset)
    data = source.read(image.size)
    if len(data) != image.size:
        raise ValueError("truncated DTB")
    if image.encoding:
        decoder = zlib.decompressobj(15 if image.encoding == 1 else 31)
        try:
            data = decoder.decompress(data, MAX_TREE + 1)
        except zlib.error as error:
            raise ValueError("invalid compressed DTB") from error
        if not decoder.eof or decoder.unused_data or len(data) > MAX_TREE:
            raise ValueError("invalid compressed DTB extent")
    return data


class _OverlayImage(NamedTuple):
    name: str


class _Overlay(argparse.Action):
    """Each index belongs to the most recent --dtbo container."""

    def __call__(self, parser, namespace, value, option_string=None):
        items = list(getattr(namespace, self.dest))
        if option_string in ("--dtbo", "--dtbo-image"):
            items.append((value, None))
        else:
            if not items or value < 0:
                raise argparse.ArgumentError(self, "use a nonnegative index after --dtbo or --dtbo-image")
            path, index = items[-1]
            if index is None:
                items.pop()
            items.append((path, value))
        if len(items) > MAX_BLOBS:
            raise argparse.ArgumentError(self, f"select at most {MAX_BLOBS} overlays")
        setattr(namespace, self.dest, tuple(items))


def add_overlay_arguments(parser):
    parser.add_argument("--dtb-image", metavar="NAME",
                        help="exact base .img in the Android ZIP or OTA payload")
    parser.add_argument("--dtbo-image", type=_OverlayImage, dest="overlays", metavar="NAME",
                        default=(), action=_Overlay,
                        help="exact overlay .img in the same package as --dtb-image (repeatable)")
    parser.add_argument("--dtbo", type=Path, dest="overlays", metavar="FILE",
                        default=(), action=_Overlay,
                        help="apply this overlay file or table using fdtoverlay, in order (repeatable)")
    parser.add_argument("--dtbo-index", type=int, dest="overlays", metavar="N",
                        default=(), action=_Overlay,
                        help="zero-based entry from the preceding --dtbo or --dtbo-image, repeatable")


def _fragment_count(nodes):
    # libfdt can accept a complete DTB as a no-op. Require at least one
    # top-level fragment with a target before handing it to fdtoverlay.
    fragments = 0
    for path in nodes:
        if path.count("/") != 2 or not path.endswith("/__overlay__"):
            continue
        parent = nodes[path.rsplit("/", 1)[0]]
        if "target" in parent:
            if len(parent["target"]) != 4:
                raise ValueError("DTBO fragment requires a phandle cell")
        else:
            target = parent.get("target-path", b"")
            if len(target) < 2 or target[-1] or b"\0" in target[:-1]:
                raise ValueError("DTBO fragment requires a target or target-path")
        fragments += 1
    if not fragments:
        raise ValueError("expected a DTBO with at least one overlay fragment")
    return fragments


def _describe_tree(data):
    nodes = _parse_tree(data, overlay=True)
    pending = any(path.rsplit("/", 1)[-1] in OVERLAY_NAMES for path in nodes)
    result = {"kind": "overlay" if pending else "base", "decoded_size": len(data)}
    if pending:
        result["fragments"] = _fragment_count(nodes)
    for key in ("model", "compatible"):
        value = nodes["/"].get(key)
        if value is None:
            continue
        if len(value) > 4096:
            result[key + "_size"] = len(value)
            continue
        if value.endswith(b"\0"):
            try:
                strings = value[:-1].decode("utf-8").split("\0")
            except UnicodeDecodeError:
                pass
            else:
                if key == "compatible" or len(strings) == 1:
                    result[key] = strings if key == "compatible" else strings[0]
                    continue
        result[key + "_hex"] = value.hex()
    return result


def tree_manifest(source):
    """List DTBs and overlays in input order. Offsets are absolute file offsets."""
    entries = []
    payloads = {}
    for index, image in enumerate(_tree_images(source)):
        row = {"index": index, "offset": image.offset, "size": image.size,
               "compression": ("none", "zlib", "gzip")[image.encoding]}
        if image.table is not None:
            version, board_id, rev, *custom = image.table
            row.update(table_version=version, id=board_id, rev=rev)
            if version == 1:
                row["flags"] = custom.pop(0)
            row["custom"] = custom
        extent = image.offset, image.size, image.encoding
        if extent in payloads:
            row["shares_payload_with"], description = payloads[extent]
        else:
            try:
                description = _describe_tree(_read_image(source, image))
            except ValueError as error:
                raise ValueError(f"DT entry {index}: {error}") from error
            payloads[extent] = index, description
        row.update(description)
        entries.append(row)
    return {"entries": entries}


def read_tree(source, index=None, *, overlays=()):
    """Read one complete base and apply only explicitly selected overlays."""
    base = _tree_bytes(source, index, "--dtb-index")
    if not overlays:
        return parse_tree(base)
    if len(overlays) > MAX_BLOBS:
        raise ValueError(f"select at most {MAX_BLOBS} overlays")
    parse_tree(base)
    with tempfile.TemporaryDirectory(prefix="neverd-dt-") as work:
        root = Path(work)
        before, after = root / "base.dtb", root / "merged.dtb"
        before.write_bytes(base)
        paths = []
        total = 0
        for path, entry in overlays:
            with Path(path).open("rb") as stream:
                raw = _tree_bytes(stream, entry, "--dtbo-index")
            total += len(raw)
            if total > 64 << 20:
                raise ValueError("selected overlays exceed 64 MiB")
            _fragment_count(_parse_tree(raw, overlay=True))
            local = root / f"{len(paths)}.dtbo"
            local.write_bytes(raw)
            paths.append(local)
        tool = shutil.which("fdtoverlay")
        if not tool:
            raise ValueError("--dtbo requires fdtoverlay from the device tree compiler on PATH")
        try:
            run = subprocess.run([tool, "-i", before, "-o", after, *paths],
                                 stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                                 stderr=subprocess.PIPE, timeout=60)
        except subprocess.TimeoutExpired as error:
            raise ValueError("fdtoverlay timed out") from error
        if run.returncode:
            diagnostic = run.stderr[:512].decode("utf-8", "replace").strip()
            raise ValueError(f"fdtoverlay failed ({run.returncode}): {diagnostic}")
        with after.open("rb") as merged:
            return parse_tree(merged.read(MAX_TREE + 1))


def node_properties(tree, path):
    """Mirror the missing name property added in drivers/of/fdt.c."""
    if path not in tree:
        raise ValueError(f"unknown device tree node {path}")
    result = tree[path].copy()
    base = path.rsplit("/", 1)[-1].rsplit("@", 1)[0]
    result.setdefault("name", base.encode("ascii") + b"\0")
    return result


def property_files(tree, paths, features):
    """Project only requested properties onto literal, read-only guest paths."""
    if len(paths) > 256:
        raise ValueError("too many guest device tree files")
    if any(features.get(k) == "n" for k in
           ("CONFIG_OF", "CONFIG_OF_FLATTREE", "CONFIG_OF_KOBJ", "CONFIG_SYSFS")):
        raise ValueError("kernel configuration disables device tree files")
    result = {}
    total = 0
    for path in paths:
        if path.startswith(PROC):
            if features.get("CONFIG_PROC_FS") == "n":
                raise ValueError("kernel configuration disables procfs")
            key = path[len(PROC):]
        elif path.startswith(SYSFS):
            key = path[len(SYSFS):]
        else:
            raise ValueError("expected an absolute /proc/device-tree/ or sysfs property path")
        node, _, prop = ("/" + key).rpartition("/")
        if (not key or "//" in "/" + key or path in result or
                prop.startswith("security-") or "/" + key in tree):
            raise ValueError(f"invalid, ambiguous or duplicate device tree file {path}")
        properties = node_properties(tree, node or "/")
        if prop not in properties:
            raise ValueError(f"unknown device tree property {path}")
        total += len(properties[prop])
        if total > MAX_TREE:
            raise ValueError("device tree file budget exceeded")
        result[path] = properties[prop]
    return result


def device_tree_node(tree, path, *, device=None, of_node=None, fwnode=None):
    """Create one immutable property set for typed guest handles."""
    fields = {}
    for key, value in (("device", device), ("of_node", of_node), ("fwnode", fwnode)):
        if value is not None:
            if type(value) is not int or not 0 < value < (1 << 64) - 4095:
                raise ValueError(f"invalid {key} guest address")
            fields[key] = hex(value)
    if not fields:
        raise ValueError("provide one or more guest object addresses")
    props = node_properties(tree, path)
    if len(props) > 4096 or sum(map(len, props.values())) > 1 << 20:
        raise ValueError("device tree node exceeds the module property budget")
    fields["properties"] = {k: v.hex() for k, v in props.items()}
    return fields


def add_node_arguments(parser):
    add_overlay_arguments(parser)
    parser.add_argument("--dtb-index", type=int, help="zero-based tree index")
    parser.add_argument("--node", help="absolute node path including unit addresses")
    for key in ("device", "of-node", "fwnode"):
        parser.add_argument("--" + key, type=lambda s: int(s, 0), help="opaque guest address")


def tree_image_names(args):
    """Return only explicitly requested names, not paths in the host filesystem."""
    names = [path.name for path, _ in args.overlays if isinstance(path, _OverlayImage)]
    if args.dtb_image is None:
        if names:
            raise ValueError("--dtbo-image requires --dtb-image in the same package")
        return []
    return [args.dtb_image, *names]


def selected_tree(args, *, files=None, listing=False):
    """Read from ordinary files or a shared, bounded package selection."""
    names = tree_image_names(args)
    if names and files is None:
        with selected_images(args.dtb, names) as images:
            return selected_tree(args, files=images, listing=listing)
    base = files[args.dtb_image] if names else args.dtb
    overlays = [(files[path.name] if isinstance(path, _OverlayImage) else path, index)
                for path, index in args.overlays]
    with base.open("rb") as source:
        if listing:
            return tree_manifest(source)
        return read_tree(source, args.dtb_index, overlays=overlays)


def has_tree(args):
    """A packaged kernel can also supply the archive for --dtb-image."""
    return args.dtb is not None or (args.kernel_image is not None and args.dtb_image is not None)


@contextmanager
def kernel_inputs(args):
    """Keep temporary kernel bytes available for all loader and type queries."""
    if args.kernel_image is None:
        yield args.kernel, selected_tree(args) if args.dtb else None
        return
    shared = args.dtb_image is not None and (args.dtb is None or args.dtb == args.kernel)
    names = tree_image_names(args) if shared else []
    with selected_images(args.kernel, [args.kernel_image, *names]) as files:
        tree = selected_tree(args, files=files if shared else None) if has_tree(args) else None
        yield files[args.kernel_image], tree


def selected_node(args, tree):
    """Bind a node after applying any chosen overlays."""
    return device_tree_node(tree, args.node, device=args.device, of_node=args.of_node,
                            fwnode=args.fwnode)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dtb", type=Path, help="DTBs, Android DT table, arm64 Image.gz-dtb, boot v0-v2 or vendor_boot v3/v4")
    parser.add_argument("--list-dtbs", action="store_true", help="list base trees and overlays without merging")
    add_node_arguments(parser)
    args = parser.parse_args()
    if args.list_dtbs:
        if args.overlays or any(value is not None for value in
                                (args.dtb_index, args.node, args.device, args.of_node, args.fwnode)):
            parser.error("use --list-dtbs without an index, node, handle or overlay selection")
    elif not args.node:
        parser.error("--node is required to bind a device tree")
    try:
        if args.list_dtbs:
            print(json.dumps(selected_tree(args, listing=True), indent=2))
            return 0
        node = selected_node(args, selected_tree(args))
        print(json.dumps({"device_tree": [node]}, indent=2))
    except (OSError, ValueError) as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
