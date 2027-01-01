"""Explicit local firmware inputs for offline Linux module execution."""
from __future__ import annotations

import io
import os
import stat

if __package__:
    from .linux_initramfs import XZ, ZSTD, expand_member
else:
    from linux_initramfs import XZ, ZSTD, expand_member


def _open_file(root, name):
    """Walk below an explicitly supplied directory, without following links."""
    parts = name.split("/")
    if "\\" in name or any(part in ("", ".", "..") for part in parts):
        raise ValueError("firmware requires a relative file name")
    if os.open not in os.supports_dir_fd or not hasattr(os, "O_NOFOLLOW"):
        raise ValueError("--firmware-dir requires descriptor-relative open and O_NOFOLLOW")
    flags = os.O_RDONLY | os.O_NOFOLLOW
    directory = os.open(root, flags | os.O_DIRECTORY)
    try:
        for part in parts[:-1]:
            child = os.open(part, flags | os.O_DIRECTORY, dir_fd=directory)
            os.close(directory)
            directory = child
        fd = os.open(parts[-1], flags | os.O_NONBLOCK | os.O_NOCTTY, dir_fd=directory)
    finally:
        os.close(directory)
    if not stat.S_ISREG(os.fstat(fd).st_mode):
        os.close(fd)
        raise ValueError("firmware requires a regular file")
    return os.fdopen(fd, "rb")


class FirmwareFiles:
    """Read only declared responses. Never infer a path from guest memory."""

    def __init__(self, root):
        self.root = root
        self.compressed_left = 32 << 20

    def read(self, name, encoding, capacity, offset, remaining):
        if encoding not in ("raw", "xz", "zstd"):
            raise ValueError("firmware from_file requires raw, xz or zstd")
        if offset is not None and encoding != "raw":
            raise ValueError("partial firmware requires a raw file")
        limit = min(capacity, remaining)
        suffix = {"raw": "", "xz": ".xz", "zstd": ".zst"}[encoding]
        with _open_file(self.root, name + suffix) as source:
            size = os.fstat(source.fileno()).st_size
            if encoding == "raw":
                if offset is not None:
                    if offset >= size:
                        raise ValueError("partial firmware starts beyond the available data")
                    source.seek(offset)
                    size = min(size - offset, capacity)
                if size > limit:
                    raise ValueError("firmware file exceeds the response limit")
                data = source.read(size)
                if len(data) != size:
                    raise ValueError("short firmware file read")
                return data
            if size > self.compressed_left:
                raise ValueError("compressed firmware input limit exceeded")
            self.compressed_left -= size
            magic = XZ if encoding == "xz" else ZSTD
            if source.read(len(magic)) != magic:
                raise ValueError("incorrect compressed firmware format")
            source.seek(0)
            output = io.BytesIO()
            expand_member(source, size, magic, output, limit, label="firmware")
            if source.tell() != size:
                raise ValueError("trailing data after compressed firmware")
            return output.getvalue()
