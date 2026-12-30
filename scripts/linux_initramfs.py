"""Bounded, offline access to Linux newc archives and Android vendor ramdisks."""
from __future__ import annotations

import bz2
import lzma
import re
import stat
import struct
import tempfile
import zlib

VENDOR_BOOT = b"VNDRBOOT"
ANDROID_BOOT = b"ANDROID!"
NEWC = (b"070701", b"070702")
GZIP = b"\x1f\x8b"
BZIP2 = b"BZh"
LZMA = b"\x5d\x00"
XZ = b"\xfd7zXZ\0"
ZSTD = b"\x28\xb5\x2f\xfd"
LZ4_LEGACY = b"\x02\x21\x4c\x18"
MEMBER_HEADERS = (*NEWC, GZIP, BZIP2, LZMA, XZ, ZSTD, LZ4_LEGACY)
MAX_MEMBERS = 128
MAX_FRAGMENTS = 4096
CHUNK = 1 << 16


def _read(source, count, end):
    if source.tell() + count > end:
        raise ValueError("truncated ramdisk extent")
    data = source.read(count)
    if len(data) != count:
        raise ValueError("truncated ramdisk data")
    return data


def _android_layout(source, length):
    """Read a v0-v4 boot header and locate the first two payloads."""
    source.seek(0)
    prefix = _read(source, 44, length)
    version, = struct.unpack_from("<I", prefix, 40)
    sizes = (1632, 1648, 1660, 1580, 1584)
    if not prefix.startswith(ANDROID_BOOT) or version >= len(sizes):
        raise ValueError("unsupported Android boot header")
    header = prefix + _read(source, sizes[version] - len(prefix), length)
    modern = version >= 3
    page = 4096 if modern else struct.unpack_from("<I", header, 36)[0]
    if (page < len(header) or page & (page - 1)
            or (version and struct.unpack_from("<I", header, 20 if modern else 1644)[0]
                != len(header))):
        raise ValueError("invalid Android boot page or header size")
    kernel, = struct.unpack_from("<I", header, 8)
    ramdisk, = struct.unpack_from("<I", header, 12 if modern else 16)
    start = page + ((kernel + page - 1) & -page)
    if (not kernel and version != 4) or start + ramdisk > length:
        raise ValueError("invalid Android kernel or ramdisk extent")
    return version, header, page, start, ramdisk


def android_extent(source, length):
    """Only the ramdisk, including a kernel-less v4 init_boot image."""
    _, _, _, start, ramdisk = _android_layout(source, length)
    if not ramdisk:
        raise ValueError("Android image has no ramdisk")
    return start, ramdisk


def android_dtb_extent(source, length):
    """Header v2 places the DTB after the optional recovery DTBO."""
    version, header, page, start, ramdisk = _android_layout(source, length)
    if version != 2:
        raise ValueError("a separate boot DTB requires Android header v2")

    def aligned(n):
        return (n + page - 1) & -page

    second, = struct.unpack_from("<I", header, 24)
    recovery, offset = struct.unpack_from("<IQ", header, 1632)
    size, = struct.unpack_from("<I", header, 1648)
    expected = start + aligned(ramdisk) + aligned(second)
    if recovery and offset != expected:
        raise ValueError("inconsistent Android recovery DTBO offset")
    dtb = expected + aligned(recovery)
    if not size or dtb + size > length:
        raise ValueError("invalid Android boot DTB extent")
    return dtb, size


def _vendor_layout(source, length):
    """Validate the shared vendor ramdisk, device tree and fragment extents."""
    source.seek(0)
    header = _read(source, 2112, length)
    version, page, _, _, size = struct.unpack_from("<5I", header, 8)
    header_size, dtb_size = struct.unpack_from("<2I", header, 2096)
    if (not header.startswith(VENDOR_BOOT) or version not in (3, 4)
            or header_size != (2112 if version == 3 else 2128)
            or not 2048 <= page <= 65536 or page & (page - 1) or not size):
        raise ValueError("invalid Android vendor boot header")

    def align(n):
        return (n + page - 1) & -page

    start = align(header_size)
    dtb = start + align(size)
    if start + size > length or (dtb_size and dtb + dtb_size > length):
        raise ValueError("truncated vendor ramdisk or DTB")
    if version == 3:
        return start, size, dtb, dtb_size, None

    table_size, count, stride, bootconfig = struct.unpack("<4I", _read(source, 16, length))
    table = dtb + align(dtb_size)
    if (not 1 <= count <= MAX_FRAGMENTS or stride != 108 or count * stride != table_size
            or table + table_size > length
            or (bootconfig and table + align(table_size) + bootconfig > length)):
        raise ValueError("invalid vendor ramdisk table or bootconfig extent")
    source.seek(table)
    fragments = []
    names = set()
    for _ in range(count):
        entry = _read(source, stride, length)
        amount, offset, kind, field = struct.unpack_from("<3I32s", entry)
        name, nul, _ = field.partition(b"\0")
        if (not amount or offset + amount > size or kind > 3 or not nul
                or name in names):
            raise ValueError("invalid or duplicate vendor ramdisk fragment")
        names.add(name)
        fragments.append((offset, amount, name, kind))
    last = 0
    for offset, amount, _, _ in sorted(fragments):
        if offset < last:
            raise ValueError("overlapping vendor ramdisk fragments")
        last = offset + amount
    return start, size, dtb, dtb_size, fragments


def vendor_dtb_extent(source, length):
    """A v3/v4 DTB area is independent of the selected ramdisk fragment."""
    _, _, start, size, _ = _vendor_layout(source, length)
    if not size:
        raise ValueError("vendor_boot has no DTB")
    return start, size


def vendor_extent(source, length, index):
    """Resolve one fragment without making board or recovery mode choices."""
    start, size, _, _, fragments = _vendor_layout(source, length)
    if fragments is None:
        if index is not None:
            raise ValueError("--ramdisk-index requires vendor_boot v4")
        return start, size
    count = len(fragments)
    if index is None and count == 1:
        index = 0
    if index is None or not 0 <= index < count:
        labels = ", ".join(f"{i} {name!r} (type {kind})"
                           for i, (_, _, name, kind) in enumerate(fragments[:32]))
        raise ValueError(f"select --ramdisk-index in [0, {count}) from {labels}")
    offset, amount, _, _ = fragments[index]
    return start + offset, amount


def _legacy_lz4(source, end, output, budget):
    # Android's legacy block stream has no frame length or per-block output
    # length. Its outer vendor table (or EOF) supplies the final boundary.
    try:
        import lz4.block
    except ImportError as exc:
        raise ValueError("legacy LZ4 ramdisks require the Python lz4 package") from exc
    block = 8 << 20
    _read(source, 4, end)
    while source.tell() < end:
        length, = struct.unpack("<I", _read(source, 4, end))
        if not 0 < length <= block + block // 255 + 16:
            raise ValueError("invalid legacy LZ4 ramdisk block size")
        try:
            data = lz4.block.decompress(_read(source, length, end), uncompressed_size=block)
        except lz4.block.LZ4BlockError as exc:
            raise ValueError("invalid legacy LZ4 ramdisk block") from exc
        if not data or len(data) > budget:
            raise ValueError("invalid or oversized legacy LZ4 ramdisk")
        output.write(data)
        budget -= len(data)


def _expand(source, end, magic, output, budget):
    """Consume a single bounded member. Leave any following archive unread."""
    if magic.startswith(LZ4_LEGACY):
        return _legacy_lz4(source, end, output, budget)
    errors = (zlib.error, lzma.LZMAError)
    if magic.startswith(GZIP):
        decoder = zlib.decompressobj(16 + zlib.MAX_WBITS)
    elif magic.startswith(BZIP2):
        decoder = bz2.BZ2Decompressor()
        errors += (OSError,)
    elif magic.startswith((XZ, LZMA)):
        fmt = lzma.FORMAT_XZ if magic.startswith(XZ) else lzma.FORMAT_ALONE
        decoder = lzma.LZMADecompressor(format=fmt, memlimit=128 << 20)
    elif magic.startswith(ZSTD):
        try:
            from compression import zstd
        except ImportError:
            try:
                from backports import zstd
            except ImportError as exc:
                raise ValueError("Zstd ramdisks require Python 3.14 or backports.zstd") from exc
        decoder = zstd.ZstdDecompressor(options={zstd.DecompressionParameter.window_log_max: 27})
        errors += (zstd.ZstdError,)
    else:
        raise ValueError("unsupported initramfs member")
    while not decoder.eof:
        chunk = getattr(decoder, "unconsumed_tail", b"")
        if not chunk and getattr(decoder, "needs_input", True):
            if source.tell() == end:
                raise ValueError("truncated compressed ramdisk")
            chunk = _read(source, min(CHUNK, end - source.tell()), end)
        try:
            data = decoder.decompress(chunk, max_length=min(CHUNK, budget + 1))
        except errors as exc:
            raise ValueError("invalid compressed ramdisk") from exc
        if len(data) > budget:
            raise ValueError("ramdisk byte limit exceeded")
        budget -= len(data)
        output.write(data)
    source.seek(-len(decoder.unused_data), 1)


def next_member(source, end):
    """Skip NUL padding and peek at the following member, leaving it unread."""
    while source.tell() < end:
        prefix = _read(source, min(6, end - source.tell()), end)
        if prefix[0]:
            source.seek(-len(prefix), 1)
            return prefix
        source.seek(-len(prefix), 1)
        block = _read(source, min(CHUNK, end - source.tell()), end)
        tail = block.lstrip(b"\0")
        if tail:
            source.seek(-len(tail), 1)
    return b""


def _record(source, end):
    header = _read(source, 110, end)
    if not re.fullmatch(b"[0-9A-Fa-f]{104}", header[6:]):
        raise ValueError("invalid newc header")
    fields = [int(header[i:i+8], 16) for i in range(6, 110, 8)]
    mode, links, size, namesize, checksum = (fields[i] for i in (1, 4, 6, 11, 12))
    if not 1 <= namesize <= 4096:
        raise ValueError("invalid newc name length")
    name, nul, padding = _read(source, namesize, end).partition(b"\0")
    if not name or not nul or padding.strip(b"\0"):
        raise ValueError("invalid newc filename")
    _read(source, -(110 + namesize) % 4, end)
    offset = source.tell()
    if offset + size > end or (name == b"TRAILER!!!" and size):
        raise ValueError("invalid newc file extent")
    if header.startswith(b"070702") and stat.S_ISREG(mode):
        total = 0
        remaining = size
        while remaining:
            chunk = _read(source, min(CHUNK, remaining), end)
            total += sum(chunk)
            remaining -= len(chunk)
        if total & 0xffffffff != checksum:
            raise ValueError("newc checksum mismatch")
    else:
        source.seek(offset + size)
    _read(source, -size % 4, end)
    if stat.S_ISREG(mode) and links == 1 and name != b"TRAILER!!!":
        return name.decode("utf-8", "surrogateescape"), (source, offset, size)
    return None


def ramdisk_entries(source, start, size, stack, max_bytes, max_entries):
    """Index data extents only. Never follow links or apply archive metadata."""
    if not 0 < size <= max_bytes:
        raise ValueError("invalid or oversized ramdisk")
    source.seek(start)
    expanded = stack.enter_context(tempfile.TemporaryFile())
    members = entries = used = 0

    def walk(stream, end):
        nonlocal members, entries, used
        while magic := next_member(stream, end):
            position = stream.tell()
            if magic in NEWC:
                entries += 1
                if entries > max_entries:
                    raise ValueError("too many ramdisk entries")
                record = _record(stream, end)
                if stream is source:
                    used += stream.tell() - position
                    if used > max_bytes:
                        raise ValueError("ramdisk byte limit exceeded")
                if record:
                    yield record
                continue
            members += 1
            if stream is not source or members > MAX_MEMBERS:
                raise ValueError("nested or excessive compressed ramdisk members")
            before = expanded.tell()
            _expand(stream, end, magic, expanded, max_bytes - used)
            after = expanded.tell()
            if before == after:
                raise ValueError("empty compressed ramdisk member")
            used += after - before
            expanded.seek(before)
            yield from walk(expanded, after)

    yield from walk(source, start + size)


def write_extent(extent, limit, output):
    source, offset, size = extent
    if not 0 < size <= limit:
        raise ValueError("invalid or oversized ramdisk module")
    source.seek(offset)
    while source.tell() < offset + size:
        output.write(_read(source, min(CHUNK, offset + size - source.tell()), offset + size))
    return size
