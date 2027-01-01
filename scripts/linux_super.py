"""Read a selected Android logical partition table from a single super image."""
from __future__ import annotations

import hashlib
import os
import re
import struct

if __package__:
    from . import linux_sparse
else:
    import linux_sparse

# https://android.googlesource.com/platform/system/core/+/main/fs_mgr/liblp/include/liblp/metadata_format.h
# Offsets are relative to the image, except descriptors relative to the table block.
SECTOR = 512
PAGE = 4096
GEOMETRY = struct.Struct("<II32sIII")
HEADER = struct.Struct("<IHHI32sI32s")
DESCRIPTOR = struct.Struct("<III")
PARTITION = struct.Struct("<36sIIII")
EXTENT = struct.Struct("<QIQI")
GROUP = struct.Struct("<36sIQ")
DEVICE = struct.Struct("<QIIQ36sI")
MAX_IMAGE = 64 << 30
MAX_METADATA = 4 << 20
MAX_ROWS = 65536
DISABLED = 8


def _verify(record, offset, expected, what):
    raw = record[:offset] + bytes(32) + record[offset + 32:]
    if hashlib.sha256(raw).digest() != expected:
        raise ValueError(f"invalid super {what} checksum")


def _name(field, suffix, slot):
    # This is a metadata key. Never use it as a host path.
    text, _, padding = field.partition(b"\0")
    if not re.fullmatch(rb"[A-Za-z0-9_.-]+", text) or any(padding):
        raise ValueError("invalid super partition, group or device name")
    if suffix and slot not in (0, 1):
        raise ValueError("super slot suffix requires metadata slot 0 or 1")
    return text.decode("ascii") + (("_a", "_b")[slot] if suffix else "")


def _disjoint(ranges, what):
    end = 0
    for start, stop in sorted(ranges):
        if start < end:
            raise ValueError(f"overlapping super {what}")
        end = stop


def _tables(header, data):
    ranges = []
    tables = []
    for i, row in enumerate((PARTITION, EXTENT, GROUP, DEVICE)):
        at, count, width = DESCRIPTOR.unpack_from(header, HEADER.size + i * DESCRIPTOR.size)
        end = at + count * width
        if width != row.size or count > MAX_ROWS or end > len(data):
            raise ValueError("invalid super table descriptor")
        if count:
            ranges.append((at, end))
        tables.append(row.iter_unpack(memoryview(data)[at:end]))
    _disjoint(ranges, "metadata tables")
    return tables


class SuperImage:
    """An offline view of one explicit metadata slot. Never apply OTA snapshots."""

    def __init__(self, source, slot=0, backup=False):
        stored = source.seek(0, os.SEEK_END)
        if stored > MAX_IMAGE:
            raise ValueError("super image exceeds the stored size limit")
        source.seek(0)
        self.sparse = source.read(4) == linux_sparse.MAGIC
        if self.sparse:
            image = linux_sparse.SparseImage(source, MAX_IMAGE, MAX_ROWS)
            self.read = image.read_at
            self.size = image.size
        else:
            def read(offset, size):
                source.seek(offset)
                data = source.read(size)
                if len(data) != size:
                    raise ValueError("truncated super image")
                return data

            self.read = read
            self.size = stored

        geom = self.read(PAGE * (2 if backup else 1), GEOMETRY.size)
        magic, length, digest, capacity, slots, block = GEOMETRY.unpack(geom)
        if magic != 0x616C4467 or length != GEOMETRY.size:
            raise ValueError("expected Android super geometry")
        _verify(geom, 8, digest, "geometry")
        reserved = 3 * PAGE + 2 * slots * capacity
        if (not 0 < capacity <= MAX_METADATA or capacity % SECTOR or
                not block or block % SECTOR or reserved > self.size):
            raise ValueError("invalid super geometry or metadata size")
        if not 0 <= slot < slots:
            raise ValueError("invalid super metadata slot")
        at = 3 * PAGE + (slot + (slots if backup else 0)) * capacity
        first = self.read(at, 128)
        magic, major, minor, length, sha, size, table_sha = HEADER.unpack_from(first)
        if (magic != 0x414C5030 or major != 10 or minor > 2 or
                length != (256 if minor == 2 else 128) or length + size > capacity):
            raise ValueError("invalid super metadata header or unsupported version")
        header = first + self.read(at + 128, length - 128)
        _verify(header, 12, sha, "header")
        data = self.read(at + length, size)
        if hashlib.sha256(data).digest() != table_sha:
            raise ValueError("invalid super tables checksum")

        partitions, extents, groups, devices = _tables(header, data)
        devices = list(devices)
        if len(devices) != 1:
            raise ValueError("expected a single-device super image")
        begin, _, _, physical, name, flags = devices[0]
        if (physical != self.size or physical % SECTOR or
                not reserved <= begin * SECTOR <= physical or flags & ~1):
            raise ValueError("invalid super physical device range or flags")
        self.device = _name(name, flags & 1, slot)
        self.slot = slot
        self.slots = slots
        self.backup = backup
        self.version = f"{major}.{minor}"
        group_names = []
        for name, flags, _ in groups:
            if flags & ~1:
                raise ValueError("invalid super group flags")
            group_names.append(_name(name, flags & 1, slot))
        if len(set(group_names)) != len(group_names):
            raise ValueError("duplicate super group")

        ranges = []
        physical_ranges = []
        for sectors, kind, start, device in extents:
            length = sectors * SECTOR
            if not sectors or length % block or length > MAX_IMAGE or device != 0:
                raise ValueError("invalid super extent size or source")
            if kind == 0:
                if start < begin or (start + sectors) * SECTOR > physical:
                    raise ValueError("super linear extent outside the partition data area")
                physical_ranges.append((start, start + sectors))
                ranges.append((start * SECTOR, length))
            elif kind == 1 and start == 0:
                ranges.append((None, length))
            else:
                raise ValueError("unsupported super extent target")
        _disjoint(physical_ranges, "linear extents")

        self.entries = {}
        self.ranges = {}
        # Check ownership before copying slices. Repeated references could
        # otherwise multiply one bounded extent table into a much larger list.
        used = set()
        for name, attrs, first, count, group in partitions:
            key = _name(name, attrs & 2, slot)
            if key in self.entries:
                raise ValueError("duplicate super partition name")
            if (attrs & ~(15 if minor else 3) or group >= len(group_names)
                    or first + count > len(ranges)):
                raise ValueError("invalid super partition attributes, group or extents")
            indices = range(first, first + count)
            if not used.isdisjoint(indices):
                raise ValueError("shared super extent record")
            used.update(indices)
            selected = ranges[first:first + count]
            self.ranges[key] = selected
            self.entries[key] = {
                "name": key, "group": group_names[group], "attributes": attrs,
                "size": sum(length for _, length in selected), "extents": count,
            }

    def manifest(self):
        return {"format": "android-super", "sparse": self.sparse, "device": self.device,
                "version": self.version, "metadata_slot": self.slot, "metadata_slots": self.slots,
                "metadata_copy": "backup" if self.backup else "primary",
                "partitions": list(self.entries.values())}

    def extract(self, names, directory, limit):
        """Copy selected data into private files, preserving logical extent order."""
        if not names or len(set(names)) != len(names):
            raise ValueError("select unique super partition names")
        for name in names:
            entry = self.entries.get(name)
            if not entry or not entry["size"] or entry["attributes"] & DISABLED:
                raise ValueError(f"missing, empty or disabled super partition: {name}")
            limit -= entry["size"]
            if limit < 0:
                raise ValueError("selected super partitions exceed the byte limit")
        paths = []
        for index, name in enumerate(names):
            path = directory / f"partition-{index}.img"
            with path.open("xb") as out:
                for start, size in self.ranges[name]:
                    if start is None:
                        out.seek(size, os.SEEK_CUR)
                        continue
                    for offset in range(0, size, linux_sparse.BUFFER):
                        out.write(self.read(start + offset, min(linux_sparse.BUFFER, size - offset)))
                out.truncate(self.entries[name]["size"])
            paths.append(path)
        return paths
