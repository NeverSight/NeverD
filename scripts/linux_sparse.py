"""Bounded, seekable reads of an Android sparse v1 partition."""
from bisect import bisect_right
import os
import struct
import zlib

# https://android.googlesource.com/platform/system/core/+/main/libsparse/sparse_format.h
MAGIC = b"\x3a\xff\x26\xed"
HEADER = struct.Struct("<4s4H4I")
CHUNK = struct.Struct("<H2xII")
RAW, FILL, DONT_CARE, CRC32 = range(0xCAC1, 0xCAC5)
BUFFER = 1 << 20


def _read(source, size):
    block = source.read(size)
    if len(block) != size:
        raise ValueError("truncated Android sparse image")
    return block


class SparseImage:
    """Index the stored ranges once. No whole-super temporary file is needed."""

    def __init__(self, source, max_bytes, max_chunks):
        self.source = source
        length = source.seek(0, os.SEEK_END)
        source.seek(0)
        magic, major, _, file_size, chunk_size, unit, blocks, chunks, checksum = (
            HEADER.unpack(_read(source, HEADER.size)))
        if (magic != MAGIC or major != 1 or file_size < HEADER.size or
                chunk_size < CHUNK.size or not unit or unit % 4):
            raise ValueError("invalid Android sparse header")
        self.size = blocks * unit
        if not 0 < self.size <= max_bytes or not 0 < chunks <= max_chunks:
            raise ValueError("Android sparse image exceeds partition or chunk limits")
        source.seek(file_size)
        self.ends = []
        self.payloads = []
        checks = []
        done = 0
        for _ in range(chunks):
            start = source.tell()
            kind, count, total = CHUNK.unpack(_read(source, CHUNK.size))
            if kind not in (RAW, FILL, DONT_CARE, CRC32):
                raise ValueError("unknown Android sparse chunk type")
            payload = count * unit if kind == RAW else 0 if kind == DONT_CARE else 4
            if total != chunk_size + payload or count > blocks - done or start + total > length:
                raise ValueError("invalid Android sparse chunk extent")
            source.seek(start + chunk_size)
            if kind == CRC32:
                if count:
                    raise ValueError("invalid Android sparse CRC32 chunk")
                checks.append((done * unit, int.from_bytes(_read(source, 4), "little")))
                continue
            if kind == RAW:
                value = source.tell()
                source.seek(payload, os.SEEK_CUR)
            elif kind == FILL:
                value = _read(source, 4)
            else:
                value = bytes(4)
            if count:
                done += count
                self.ends.append(done * unit)
                self.payloads.append(value)
        if done != blocks or source.tell() != length:
            raise ValueError("Android sparse length or block count mismatch")
        if checksum:
            checks.append((self.size, checksum))
        # A checksum covers the entire prefix, including unselected partitions.
        offset = crc = 0
        for end, expected in checks:
            for size, data in self._pieces(offset, end - offset):
                crc = zlib.crc32(data if data is not None else bytes(size), crc)
            if crc != expected:
                raise ValueError("Android sparse checksum mismatch")
            offset = end

    def _pieces(self, offset, size):
        """Yield bounded ranges. A hole reads as zero even in a partial chunk."""
        end = offset + size
        if offset < 0 or size < 0 or end > self.size:
            raise ValueError("invalid Android sparse read range")
        index = bisect_right(self.ends, offset)
        while offset < end:
            start = self.ends[index - 1] if index else 0
            value = self.payloads[index]
            if isinstance(value, int):
                self.source.seek(value + offset - start)
            stop = min(end, self.ends[index])
            while offset < stop:
                count = min(BUFFER, stop - offset)
                if isinstance(value, int):
                    data = _read(self.source, count)
                elif value == bytes(4):
                    data = None
                else:
                    phase = (offset - start) % 4
                    data = (value * ((phase + count + 3) // 4))[phase:phase + count]
                yield count, data
                offset += count
            index += 1

    def read_at(self, offset, size):
        return b"".join(data if data is not None else bytes(count)
                        for count, data in self._pieces(offset, size))


def expand(source, target, max_bytes, max_chunks):
    """Write a new private file. Skipped blocks read back as zeroes."""
    image = SparseImage(source, max_bytes, max_chunks)
    for count, data in image._pieces(0, image.size):
        if data is None:
            target.seek(count, os.SEEK_CUR)
        else:
            target.write(data)
    target.truncate(image.size)
