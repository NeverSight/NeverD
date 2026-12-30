"""Bounded expansion of one Android sparse v1 partition for offline readers."""
import os
import struct
import zlib

# https://android.googlesource.com/platform/system/core/+/main/libsparse/sparse_format.h
MAGIC = b"\x3a\xff\x26\xed"
HEADER = struct.Struct("<4s4H4I")
CHUNK = struct.Struct("<H2xII")
RAW, FILL, DONT_CARE, CRC32 = range(0xCAC1, 0xCAC5)
BUFFER = 1 << 20


def expand(source, target, max_bytes, max_chunks):
    """Write a new private file. Skipped blocks read back as zeroes."""
    def read(size):
        block = source.read(size)
        if len(block) != size:
            raise ValueError("truncated Android sparse image")
        return block

    magic, major, _, file_size, chunk_size, unit, blocks, chunks, checksum = (
        HEADER.unpack(read(HEADER.size)))
    if (magic != MAGIC or major != 1 or file_size < HEADER.size or
            chunk_size < CHUNK.size or not unit or unit % 4):
        raise ValueError("invalid Android sparse header")
    if not 0 < blocks * unit <= max_bytes or not 0 < chunks <= max_chunks:
        raise ValueError("Android sparse image exceeds partition or chunk limits")
    read(file_size - HEADER.size)

    crc = done = 0
    for _ in range(chunks):
        kind, count, total = CHUNK.unpack(read(CHUNK.size))
        size = count * unit
        if kind not in (RAW, FILL, DONT_CARE, CRC32):
            raise ValueError("unknown Android sparse chunk type")
        payload = size if kind == RAW else 0 if kind == DONT_CARE else 4
        if total != chunk_size + payload or count > blocks - done:
            raise ValueError("invalid Android sparse chunk extent")
        read(chunk_size - CHUNK.size)
        if kind == CRC32:
            if count or int.from_bytes(read(4), "little") != crc:
                raise ValueError("invalid Android sparse CRC32 chunk")
            continue
        pattern = read(4) if kind == FILL else bytes(4)
        hole = kind != RAW and pattern == bytes(4)
        if hole:
            target.seek(size, os.SEEK_CUR)
        repeated = pattern * (min(BUFFER, size) // 4) if kind != RAW else None
        while size:
            n = min(size, BUFFER)
            data = read(n) if kind == RAW else repeated[:n]
            crc = zlib.crc32(data, crc)
            if not hole:
                target.write(data)
            size -= n
        done += count

    if done != blocks or source.read(1):
        raise ValueError("Android sparse length or block count mismatch")
    if checksum and crc != checksum:
        raise ValueError("Android sparse image checksum mismatch")
    target.truncate(blocks * unit)
