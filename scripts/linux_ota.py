"""Read full Android update_engine v2 partition images from a local byte range.

Only the fields needed to select and materialize a partition are interpreted.
No updater, post-install program or signature consumer runs here.
"""
from __future__ import annotations

import bz2
import hashlib
import lzma
import re
import struct
from typing import NamedTuple


# https://android.googlesource.com/platform/system/update_engine/+/refs/heads/main/update_metadata.proto
MAGIC = b"CrAU"
_HEADER = struct.Struct(">4sQQI")
_MAX_MANIFEST = 16 << 20
_MAX_OPERATIONS = 65536
_MAX_EXTENTS = 262144
_CHUNK = 1 << 20
_REPLACE, _BZ, _ZERO, _XZ = 0, 1, 6, 8


def _varint(data, offset):
    value = 0
    for shift in range(0, 64, 7):
        if offset >= len(data):
            break
        byte = data[offset]
        offset += 1
        if shift == 63 and byte > 1:
            break
        value |= (byte & 127) << shift
        if byte < 128:
            return value, offset
    raise ValueError("invalid OTA protobuf integer")


def _message(data, numbers=(), strings=(), repeat=None, limit=0):
    """Read known unsigned and length-delimited fields without copying submessages."""
    result = {} if repeat is None else {repeat: []}
    at = 0
    while at < len(data):
        tag, at = _varint(data, at)
        field, wire = divmod(tag, 8)
        if not 0 < field < 1 << 29 or wire not in (0, 1, 2, 5):
            raise ValueError("invalid OTA protobuf tag")
        if wire == 0:
            value, at = _varint(data, at)
        else:
            if wire == 2:
                size, at = _varint(data, at)
            else:
                size = 8 if wire == 1 else 4
            if size > len(data) - at:
                raise ValueError("truncated OTA protobuf field")
            value = data[at:at + size]
            at += size
        if field not in numbers and field not in strings and field != repeat:
            continue
        if wire != (0 if field in numbers else 2):
            raise ValueError("unexpected OTA protobuf field type")
        if field == repeat:
            if len(result[field]) >= limit:
                raise ValueError("too many OTA protobuf entries")
            result[field].append(value)
        elif field in result:
            raise ValueError("duplicate OTA protobuf field")
        else:
            result[field] = value
    return result


class _Partition(NamedTuple):
    size: int
    digest: bytes
    operations: list
    old: bool


def _read(source, start, size):
    source.seek(start)
    data = source.read(size)
    if len(data) != size:
        raise ValueError("truncated Android OTA payload")
    return data


class Payload:
    """A raw CrAU payload or a stored payload.bin member of an OTA ZIP."""

    def __init__(self, source, start, length, max_images):
        if length < _HEADER.size:
            raise ValueError("truncated Android OTA header")
        magic, major, size, signatures = _HEADER.unpack(_read(source, start, _HEADER.size))
        offset = _HEADER.size + size + signatures
        if magic != MAGIC or major != 2:
            raise ValueError("expected Android OTA payload version 2")
        if not 0 < size <= _MAX_MANIFEST or offset > length:
            raise ValueError("invalid Android OTA metadata extent")
        self.source = source
        self.start = start + offset
        manifest = memoryview(_read(source, start + _HEADER.size, size))
        fields = _message(manifest, (3, 4, 5, 12), repeat=13, limit=max_images)
        self.block = fields.get(3, 4096)
        self.minor = fields.get(12, 0)
        if not 512 <= self.block <= 65536 or self.block & (self.block - 1):
            raise ValueError("invalid Android OTA block size")
        self.length = fields.get(4, length - offset)
        if (4 in fields) != (5 in fields) or self.length + fields.get(5, 0) > length - offset:
            raise ValueError("invalid Android OTA signature extent")

        self.partitions = {}
        remaining = _MAX_OPERATIONS
        for raw in fields[13]:
            update = _message(raw, strings=(1, 6, 7), repeat=8, limit=remaining)
            remaining -= len(update[8])
            name = update.get(1, b"")
            if not re.fullmatch(rb"[a-zA-Z0-9_][a-zA-Z0-9_.-]{0,127}", name):
                raise ValueError("invalid Android OTA partition name")
            name = bytes(name).decode("ascii") + ".img"
            if name in self.partitions:
                raise ValueError(f"duplicate Android OTA partition {name!r}")
            info = _message(update.get(7, b""), (1,), (2,))
            digest = info.get(2, b"")
            if len(digest) not in (0, 32):
                raise ValueError(f"invalid partition hash for {name!r}")
            self.partitions[name] = _Partition(info.get(1, 0), bytes(digest), update[8], 6 in update)
        if not self.partitions:
            raise ValueError("no partitions in Android OTA payload")

    def images(self, prefix=""):
        for name, part in self.partitions.items():
            yield {"name": prefix + name, "size": part.size, "sha256": part.digest.hex(),
                   "operations": len(part.operations), "minor_version": self.minor,
                   "block_size": self.block, "source_required": bool(self.minor or part.old)}

    def _data(self, op, expected):
        kind = op.get(1)
        if kind not in (_REPLACE, _BZ, _XZ, _ZERO) or any(k in op for k in (4, 5, 9)):
            raise ValueError(f"unsupported Android OTA operation {kind}")
        start, size = op.get(2, 0), op.get(3, 0)
        if kind == _ZERO:
            if size or op.get(8):
                raise ValueError("unexpected data for OTA ZERO operation")
            return
        if not size or start + size > self.length or (kind == _REPLACE and size != expected):
            raise ValueError("invalid Android OTA data extent")
        if 8 in op and len(op[8]) != 32:
            raise ValueError("invalid Android OTA operation hash")
        decoder = None
        if kind == _BZ:
            decoder = bz2.BZ2Decompressor()
        elif kind == _XZ:
            decoder = lzma.LZMADecompressor(format=lzma.FORMAT_XZ, memlimit=128 << 20)
        digest = hashlib.sha256()
        while size:
            chunk = _read(self.source, self.start + start, min(_CHUNK, size))
            digest.update(chunk)
            start += len(chunk)
            size -= len(chunk)
            if decoder is None:
                yield chunk
                continue
            try:
                while True:
                    block = decoder.decompress(chunk, max_length=_CHUNK)
                    if block:
                        yield block
                    if decoder.eof:
                        if decoder.unused_data or size:
                            raise ValueError("trailing Android OTA compressed data")
                        break
                    if decoder.needs_input:
                        break
                    chunk = b""
            except (OSError, EOFError, lzma.LZMAError) as error:
                raise ValueError("invalid Android OTA compressed data") from error
        if decoder is not None and not decoder.eof:
            raise ValueError("truncated Android OTA compressed data")
        if 8 in op and digest.digest() != op[8]:
            raise ValueError("Android OTA operation hash mismatch")

    def _write(self, part, output, budget):
        output.truncate(part.size)
        remaining = part.size
        seen = []
        for raw in part.operations:
            op = _message(raw, (1, 2, 3, 5, 7), (4, 8, 9), 6, _MAX_EXTENTS - len(seen))
            # Extents may be out of order. Concatenate them in wire order for
            # the operation, then check complete physical coverage separately.
            extents = []
            expected = 0
            for raw_extent in op[6]:
                extent = _message(raw_extent, (1, 2))
                start = extent.get(1, -1) * self.block
                length = extent.get(2, 0) * self.block
                if start < 0 or not length or start + length > part.size or length > remaining:
                    raise ValueError("invalid Android OTA destination extent")
                remaining -= length
                expected += length
                extents.append((start, start + length))
            if not expected or op.get(7, expected) != expected:
                raise ValueError("invalid Android OTA operation length")
            seen.extend(extents)
            budget -= op.get(3, 0)
            if budget < 0:
                raise ValueError("oversized Android OTA input")
            index = 0
            position = extents[0][0]
            for block in self._data(op, expected):
                view = memoryview(block)
                while view:
                    if index == len(extents):
                        raise ValueError("oversized Android OTA operation")
                    count = min(len(view), extents[index][1] - position)
                    output.seek(position)
                    output.write(view[:count])
                    position += count
                    view = view[count:]
                    if position == extents[index][1]:
                        index += 1
                        if index < len(extents):
                            position = extents[index][0]
            # ZERO ranges stay sparse in the newly created file.
            if op[1] != _ZERO and index != len(extents):
                raise ValueError("short Android OTA operation")
        position = 0
        for start, end in sorted(seen):
            if start != position:
                raise ValueError("overlapping or incomplete Android OTA partition")
            position = end
        if position != part.size:
            raise ValueError("incomplete Android OTA partition")

    def extract(self, name, path, budget):
        part = self.partitions[name]
        if self.minor or part.old:
            raise ValueError("incremental Android OTA requires a source image")
        if not 0 < part.size <= budget or part.size % self.block or not part.digest:
            raise ValueError("missing partition hash or invalid Android OTA image size")
        with path.open("x+b") as output:
            self._write(part, output, budget)
            output.seek(0)
            digest = hashlib.sha256()
            while chunk := output.read(_CHUNK):
                digest.update(chunk)
            if digest.digest() != part.digest:
                raise ValueError(f"Android OTA partition hash mismatch for {name!r}")
