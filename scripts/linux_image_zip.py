"""Index local Android image ZIPs and read explicitly selected images.

Never extract member paths or restore ZIP metadata. Only the requested
images are copied, under generated names in a temporary directory.
"""
from __future__ import annotations

from contextlib import contextmanager
from pathlib import Path
import stat
import tempfile
import zipfile
import zlib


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
        if (entry.create_system == 3 and stat.S_IFMT(entry.external_attr >> 16) not in
                (0, stat.S_IFREG)) or entry.external_attr & 0x10:
            raise ValueError(f"expected a regular Android ZIP image {name!r}")
        images[name] = entry
    if not images:
        raise ValueError("no .img entries in Android ZIP")
    return images


def _read(path, names=(), directory=None):
    if not path.is_file():
        raise ValueError("expected a ZIP package file")
    try:
        with path.open("rb") as source, zipfile.ZipFile(_ArchiveReader(source)) as archive:
            images = _images(archive)
            if directory is None:
                return {"images": [{"name": name, "size": info.file_size,
                                    "compressed_size": info.compress_size,
                                    "crc32": f"{info.CRC:08x}", "method": info.compress_type}
                                   for name, info in sorted(images.items())]}
            files = {}
            remaining = MAX_IMAGE_BYTES
            for name in dict.fromkeys(names):
                info = images.get(name)
                if not info:
                    raise ValueError(f"missing Android ZIP image {name!r}")
                if info.flag_bits & 1 or info.compress_type not in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED):
                    raise ValueError(f"expected an unencrypted stored or deflated image {name!r}")
                if not 0 < info.file_size <= remaining or info.compress_size > MAX_IMAGE_BYTES:
                    raise ValueError("empty or oversized Android ZIP image selection")
                remaining -= info.file_size
                target = directory / f"image-{len(files)}.img"
                with archive.open(info) as item, target.open("xb") as output:
                    while chunk := item.read(1 << 20):
                        output.write(chunk)
                    if output.tell() != info.file_size:
                        raise ValueError(f"truncated Android ZIP image {name!r}")
                files[name] = target
            return files
    except (zipfile.BadZipFile, EOFError, RuntimeError, zlib.error) as error:
        raise ValueError(f"invalid Android image ZIP: {error}") from error


def image_manifest(path):
    """Return image metadata without expanding any member."""
    return _read(path)


@contextmanager
def package_images(path, images, kernel=None):
    """Yield the primary package, extra providers and optional kernel image."""
    if not images:
        if kernel is not None:
            raise ValueError("--kernel-image requires --image")
        yield path, [], None
        return
    if len(set(images)) != len(images):
        raise ValueError("duplicate --image selection")
    with tempfile.TemporaryDirectory() as folder:
        requested = [*images, kernel] if kernel is not None else images
        files = _read(path, requested, Path(folder))
        yield files[images[0]], [files[name] for name in images[1:]], files.get(kernel)
