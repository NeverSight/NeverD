"""Index local Android image ZIPs and OTA payloads and read explicitly selected images.

Never extract member paths or restore ZIP metadata. Only the requested
images are copied, under generated names in a temporary directory.
"""
from __future__ import annotations

from contextlib import contextmanager
from pathlib import Path
import stat
import struct
import tempfile
import zipfile
import zlib

if __package__:
    from . import linux_ota
else:
    import linux_ota


MAX_DIRECTORY = 16 << 20
MAX_IMAGES = 256
MAX_IMAGE_BYTES = 1 << 30


class _ArchiveReader:
    """Bound zipfile's central-directory read before it allocates the table."""

    def __init__(self, source):
        self.seek = source.seek
        self.tell = source.tell
        self.seekable = source.seekable
        self._read = source.read

    def read(self, size=-1):
        if size > MAX_DIRECTORY:
            raise ValueError("Android ZIP directory too large")
        data = self._read(MAX_DIRECTORY + 1 if size < 0 else size)
        if len(data) > MAX_DIRECTORY:
            raise ValueError("Android ZIP directory too large")
        return data


def _regular(entry):
    return (entry.create_system != 3 or stat.S_IFMT(entry.external_attr >> 16) in
            (0, stat.S_IFREG)) and not entry.external_attr & 0x10


def _images(archive):
    images = {}
    for entry in archive.infolist():
        name = entry.filename
        if not name.endswith(".img"):
            continue
        if (entry.orig_filename != name or "\\" in name or len(name) > 4096 or
                not name.isprintable() or any(p in ("", ".", "..") for p in name.split("/"))):
            raise ValueError(f"invalid Android ZIP image name {name!r}")
        if name in images:
            raise ValueError(f"duplicate Android ZIP image {name!r}")
        if len(images) >= MAX_IMAGES:
            raise ValueError("too many images in Android ZIP")
        if not _regular(entry):
            raise ValueError(f"expected a regular Android ZIP image {name!r}")
        images[name] = entry
    return images


def _payload(archive, source):
    entries = [item for item in archive.infolist() if item.filename == "payload.bin"]
    if not entries:
        return None
    if len(entries) != 1:
        raise ValueError("duplicate Android ZIP payload.bin")
    info = entries[0]
    if (info.orig_filename != info.filename or info.flag_bits & 1 or
            info.compress_type != zipfile.ZIP_STORED or info.file_size != info.compress_size or
            not _regular(info)):
        raise ValueError("expected a regular unencrypted stored payload.bin")
    # Validate the local name, flags and member bounds via ZipFile. Compute
    # the data start from the two variable-length fields in the local header
    # so a selected operation can seek across gigabytes of unselected images.
    with archive.open(info):
        pass
    source.seek(info.header_offset)
    header = source.read(30)
    if len(header) != 30 or header[:4] != b"PK\x03\x04" or header[8:10] != b"\0\0":
        raise ValueError("invalid Android ZIP payload.bin header")
    names, extra = struct.unpack_from("<HH", header, 26)
    start = info.header_offset + 30 + names + extra
    return linux_ota.Payload(source, start, info.file_size, MAX_IMAGES)


def _select(archive, payload, names, directory):
    images = _images(archive) if archive else {}
    prefix = "payload.bin/" if archive else ""
    entries = {name: {"name": name, "size": info.file_size, "compressed_size": info.compress_size,
                      "crc32": f"{info.CRC:08x}", "method": info.compress_type}
               for name, info in images.items()}
    if payload:
        for item in payload.images(prefix):
            if item["name"] in entries:
                raise ValueError("ambiguous Android ZIP and payload image")
            entries[item["name"]] = item
    if not entries:
        raise ValueError("no .img entries in Android ZIP")
    if len(entries) > MAX_IMAGES:
        raise ValueError("too many images in Android ZIP")
    if directory is None:
        return {"images": [entries[name] for name in sorted(entries)]}
    files = {}
    remaining = MAX_IMAGE_BYTES
    for name in dict.fromkeys(names):
        if name not in entries:
            if not archive:
                raise ValueError(f"missing Android OTA image {name!r}")
            raise ValueError(f"missing Android ZIP image {name!r}")
        target = directory / f"image-{len(files)}.img"
        if name in images:
            info = images[name]
            if info.flag_bits & 1 or info.compress_type not in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED):
                raise ValueError(f"expected an unencrypted stored or deflated image {name!r}")
            if not 0 < info.file_size <= remaining or info.compress_size > MAX_IMAGE_BYTES:
                raise ValueError("empty or oversized Android ZIP image selection")
            with archive.open(info) as item, target.open("xb") as output:
                while chunk := item.read(1 << 20):
                    output.write(chunk)
                if output.tell() != info.file_size:
                    raise ValueError(f"truncated Android ZIP image {name!r}")
        else:
            payload.extract(name[len(prefix):], target, remaining)
        remaining -= entries[name]["size"]
        files[name] = target
    return files


def _read(path, names=(), directory=None):
    if not path.is_file():
        raise ValueError("expected a ZIP or OTA package file")
    try:
        with path.open("rb") as source:
            if source.read(4) == linux_ota.MAGIC:
                payload = linux_ota.Payload(source, 0, source.seek(0, 2), MAX_IMAGES)
                return _select(None, payload, names, directory)
            with zipfile.ZipFile(_ArchiveReader(source)) as archive:
                payload = None
                if directory is None or any(n.startswith("payload.bin/") for n in names):
                    payload = _payload(archive, source)
                return _select(archive, payload, names, directory)
    except (zipfile.BadZipFile, EOFError, RuntimeError, zlib.error) as error:
        raise ValueError(f"invalid Android image ZIP: {error}") from error


def image_manifest(path):
    """Return image metadata without decoding partition data."""
    return _read(path)


@contextmanager
def selected_images(path, names):
    """Resolve exact image names under one byte budget and temporary directory."""
    with tempfile.TemporaryDirectory() as folder:
        yield _read(path, names, Path(folder))


@contextmanager
def package_sources(path, images, kernel=None, *, extra=()):
    """Share extracted images across module, kernel and device tree selections."""
    if not images:
        if kernel is not None or extra:
            raise ValueError("--kernel-image and --dtb-image require --image")
        yield (path, [], None), {}
        return
    if len(set(images)) != len(images):
        raise ValueError("duplicate --image selection")
    requested = [*images, *extra]
    if kernel is not None:
        requested.append(kernel)
    with selected_images(path, requested) as files:
        yield (files[images[0]], [files[n] for n in images[1:]], files.get(kernel)), files


@contextmanager
def package_images(path, images, kernel=None):
    """Yield the primary package, extra providers and optional kernel image."""
    with package_sources(path, images, kernel) as (sources, _):
        yield sources
