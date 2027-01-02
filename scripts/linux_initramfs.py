"""Bounded, offline access to Linux newc archives and Android vendor ramdisks."""
from __future__ import annotations

import bz2
import lzma
import re
import stat
import struct
import tempfile
from typing import NamedTuple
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
LZ4_FRAME = b"\x04\x22\x4d\x18"
APPENDED_KERNELS = (GZIP, LZ4_LEGACY, LZ4_FRAME)
DTB_MAGIC = b"\xd0\x0d\xfe\xed"
MEMBER_HEADERS = (*NEWC, GZIP, BZIP2, LZMA, XZ, ZSTD, LZ4_LEGACY)
MAX_MEMBERS = 128
MAX_FRAGMENTS = 4096
BOOTCONFIG_MAGIC = b"#BOOTCONFIG\n"
MAX_BOOTCONFIG = 32 << 10
CHUNK = 1 << 16


def _read(source, count, end):
    if source.tell() + count > end:
        raise ValueError("truncated ramdisk extent")
    data = source.read(count)
    if len(data) != count:
        raise ValueError("truncated ramdisk data")
    return data


class BootConfig(NamedTuple):
    offset: int
    data: bytes
    checksum: int | None = None
    padding: int = 0

    def describe(self, base=0):
        body = self.data.rstrip(b"\0")
        result = {"offset": base + self.offset, "size": len(self.data),
                  "trailing_nuls": len(self.data) - len(body)}
        if self.checksum is not None:
            result.update(checksum=self.checksum, padding=self.padding)
        try:
            result["text"] = body.decode("utf-8")
        except UnicodeDecodeError:
            result["text_hex"] = body.hex()
        return result


def bootconfig_trailer(source, start, size):
    """Recognize the Linux initrd footer, including up to three bytes of alignment."""
    if size < len(BOOTCONFIG_MAGIC):
        return None
    end = start + size
    count = min(size, len(BOOTCONFIG_MAGIC) + 3)
    source.seek(end - count)
    tail = _read(source, count, end)
    magic = tail.rstrip(b"\0")
    if not magic.endswith(BOOTCONFIG_MAGIC):
        return None
    padding = len(tail) - len(magic)
    header = end - padding - len(BOOTCONFIG_MAGIC) - 8
    if header < start:
        raise ValueError("truncated bootconfig trailer")
    source.seek(header)
    length, checksum = struct.unpack("<II", _read(source, 8, end))
    if not 0 < length <= min(header - start, MAX_BOOTCONFIG):
        raise ValueError("invalid bootconfig length")
    source.seek(header - length)
    data = _read(source, length, header)
    if sum(data) != checksum:
        raise ValueError("bootconfig checksum mismatch")
    return BootConfig(header - length, data, checksum, padding)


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


def appended_dtb_extent(source, start, length):
    """Android through 9 can package a compressed arm64 Image followed by DTBs."""
    # Keep the arm64 header, not a second in-memory copy of the kernel.
    class Header:
        def __init__(self):
            self.data = bytearray()

        def write(self, data):
            self.data.extend(data[:64 - len(self.data)])

    limit = 512 << 20
    if not 0 < length <= limit:
        raise ValueError("invalid compressed kernel size")
    end = start + length
    source.seek(start)
    magic = _read(source, 6, end)
    if not magic.startswith(APPENDED_KERNELS):
        raise ValueError("expected a gzip or LZ4 kernel before appended DTBs")
    source.seek(start)
    header = Header()
    expand_member(source, end, magic, header, limit, label="arm64 kernel", appended=True)
    if len(header.data) != 64 or header.data[56:60] != b"ARM\x64":
        raise ValueError("expected an arm64 Image before appended DTBs")
    offset = source.tell()
    if end - offset < 4 or _read(source, 4, end) != DTB_MAGIC:
        raise ValueError("expected a DTB immediately after the compressed kernel")
    return offset, end - offset


def android_dtb_extent(source, length):
    """Headers v0/v1 may have appended trees. Header v2 has a separate DTB."""
    version, header, page, start, ramdisk = _android_layout(source, length)
    if version <= 1:
        kernel, = struct.unpack_from("<I", header, 8)
        return appended_dtb_extent(source, page, kernel)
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


class VendorFragment(NamedTuple):
    offset: int
    size: int
    name: bytes
    kind: int
    board_id: tuple[int, ...]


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
        return start, size, dtb, dtb_size, None, None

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
        board = struct.unpack_from("<16I", entry, 44)
        fragments.append(VendorFragment(offset, amount, name, kind, board))
    last = 0
    for part in sorted(fragments):
        if part.offset < last:
            raise ValueError("overlapping vendor ramdisk fragments")
        last = part.offset + part.size
    config = (table + align(table_size), bootconfig) if bootconfig else None
    return start, size, dtb, dtb_size, fragments, config


def vendor_dtb_extent(source, length):
    """A v3/v4 DTB area is independent of the selected ramdisk fragment."""
    _, _, start, size, _, _ = _vendor_layout(source, length)
    if not size:
        raise ValueError("vendor_boot has no DTB")
    return start, size


def vendor_manifest(source):
    """Describe validated vendor_boot extents in file coordinates, without extraction."""
    length = source.seek(0, 2)
    start, size, dtb, dtb_size, fragments, config = _vendor_layout(source, length)
    kinds = ("none", "platform", "recovery", "dlkm")
    result = {"version": 3 if fragments is None else 4,
              "ramdisk_offset": start, "ramdisk_size": size, "fragments": []}
    if dtb_size:
        result.update(dtb_offset=dtb, dtb_size=dtb_size)
    if config:
        result.update(bootconfig_offset=config[0], bootconfig_size=config[1])
    for index, part in enumerate(fragments or ()):
        result["fragments"].append({
            "index": index, "name": part.name.decode("ascii"), "type": kinds[part.kind],
            "offset": start + part.offset, "size": part.size, "board_id": list(part.board_id),
        })
    return result


def vendor_bootconfig(source, length):
    """Read the separate v4 section, whether or not a footer has been applied."""
    _, _, _, _, _, config = _vendor_layout(source, length)
    if not config:
        return None
    start, size = config
    trailer = bootconfig_trailer(source, start, size)
    if trailer:
        if trailer.offset != start:
            raise ValueError("unexpected data before vendor bootconfig")
        return trailer
    if size > MAX_BOOTCONFIG:
        raise ValueError("oversized vendor bootconfig")
    source.seek(start)
    return BootConfig(start, _read(source, size, length))


def vendor_extents(source, length, indices):
    """Select a set of fragments explicitly, without guessing the board or boot mode."""
    start, size, _, _, fragments, _ = _vendor_layout(source, length)
    if fragments is None:
        if indices is not None:
            raise ValueError("--ramdisk-index requires vendor_boot v4")
        return [(start, size)]
    if isinstance(indices, int):
        indices = [indices]
    count = len(fragments)
    if indices is None and count == 1:
        indices = [0]
    if not indices or any(type(i) is not int or not 0 <= i < count for i in indices):
        labels = ", ".join(f"{i} {part.name!r} (type {part.kind})"
                           for i, part in enumerate(fragments[:32]))
        raise ValueError(f"select --ramdisk-index in [0, {count}) from {labels}")
    if len(set(indices)) != len(indices):
        raise ValueError("duplicate --ramdisk-index")
    return [(start + fragments[i].offset, fragments[i].size) for i in indices]


def _legacy_lz4(source, end, output, budget, *, label, appended):
    # Ramdisk extents end at EOF or a vendor table boundary. Only a kernel
    # may stop at FDT magic, a zero end marker or an exact Kbuild size.
    try:
        import lz4.block
    except ImportError as exc:
        raise ValueError(f"legacy LZ4 {label} files require the Python lz4 package") from exc
    block = 8 << 20
    _read(source, 4, end)
    total = 0
    while source.tell() < end:
        word = _read(source, 4, end)
        if appended and total and word == DTB_MAGIC:
            source.seek(-4, 1)
            break
        length, = struct.unpack("<I", word)
        trailer = appended and total and length in (0, total)
        if not 0 < length <= min(end - source.tell(), block + block // 255 + 16):
            if trailer:
                break
            raise ValueError(f"invalid legacy LZ4 {label} block size")
        try:
            data = lz4.block.decompress(_read(source, length, end), uncompressed_size=block)
        except lz4.block.LZ4BlockError as exc:
            if trailer:
                source.seek(-length, 1)
                break
            raise ValueError(f"invalid legacy LZ4 {label} block") from exc
        if not data or len(data) > budget:
            raise ValueError(f"invalid or oversized legacy LZ4 {label}")
        output.write(data)
        budget -= len(data)
        total += len(data)


def expand_member(source, end, magic, output, budget, *, label="ramdisk", appended=False):
    """Consume a single bounded member. Leave any following archive unread."""
    if magic.startswith(LZ4_LEGACY):
        return _legacy_lz4(source, end, output, budget, label=label, appended=appended)
    errors = (zlib.error, lzma.LZMAError)
    if magic.startswith(GZIP):
        decoder = zlib.decompressobj(16 + zlib.MAX_WBITS)
    elif appended and magic.startswith(LZ4_FRAME):
        if magic[4] & 1:
            raise ValueError("LZ4 kernels with external dictionaries are unsupported")
        try:
            import lz4.frame
        except ImportError as exc:
            raise ValueError("LZ4 kernels require the Python lz4 package") from exc
        decoder = lz4.frame.LZ4FrameDecompressor()
        errors += (RuntimeError,)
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
                raise ValueError(f"Zstd {label} files require Python 3.14 or backports.zstd") from exc
        decoder = zstd.ZstdDecompressor(options={zstd.DecompressionParameter.window_log_max: 27})
        errors += (zstd.ZstdError,)
    else:
        raise ValueError("unsupported initramfs member")
    while not decoder.eof:
        chunk = getattr(decoder, "unconsumed_tail", b"")
        if not chunk and getattr(decoder, "needs_input", True):
            if source.tell() == end:
                raise ValueError(f"truncated compressed {label}")
            chunk = _read(source, min(CHUNK, end - source.tell()), end)
        try:
            data = decoder.decompress(chunk, max_length=min(CHUNK, budget + 1))
        except errors as exc:
            raise ValueError(f"invalid compressed {label}") from exc
        if len(data) > budget:
            raise ValueError(f"{label} byte limit exceeded")
        budget -= len(data)
        output.write(data)
    if decoder.unused_data:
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


def ramdisk_entries(source, extents, stack, max_bytes, max_entries):
    """Share byte and entry limits while decoding each selected extent independently."""
    if not extents or any(n <= 0 for _, n in extents) or sum(n for _, n in extents) > max_bytes:
        raise ValueError("invalid or oversized ramdisk")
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
            expand_member(stream, end, magic, expanded, max_bytes - used)
            after = expanded.tell()
            if before == after:
                raise ValueError("empty compressed ramdisk member")
            used += after - before
            expanded.seek(before)
            yield from walk(expanded, after)

    for start, size in extents:
        config = bootconfig_trailer(source, start, size)
        source.seek(start)
        yield from walk(source, config.offset if config else start + size)


def write_extent(extent, limit, output):
    source, offset, size = extent
    if not 0 <= size <= limit:
        raise ValueError("invalid or oversized ramdisk file")
    source.seek(offset)
    while source.tell() < offset + size:
        output.write(_read(source, min(CHUNK, offset + size - source.tell()), offset + size))
    return size
