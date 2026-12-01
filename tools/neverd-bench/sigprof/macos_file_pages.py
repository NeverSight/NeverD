"""Observe file-backed resident pages around a macOS launch without reading file data."""

from contextlib import ExitStack
import ctypes
import os
import stat


def open_files(stack: ExitStack, paths):
    files = {}
    inodes = set()
    for label, path in paths:
        fd = os.open(path, os.O_RDONLY | os.O_NONBLOCK)
        stack.callback(os.close, fd)
        info = os.fstat(fd)
        identity = info.st_dev, info.st_ino
        if label in files or identity in inodes:
            raise ValueError("watched files require distinct labels and file identities")
        if not stat.S_ISREG(info.st_mode) or not info.st_size:
            raise ValueError("watched file must be a nonempty regular file")
        files[label] = (fd, info)
        inodes.add(identity)
    return files


def sample(clock, files):
    page_size = os.sysconf("SC_PAGE_SIZE")
    result = {}
    read_pages = clock.lib.premain_file_pages
    read_pages.argtypes = [ctypes.c_int, ctypes.c_size_t, ctypes.POINTER(ctypes.c_ubyte)]
    for label, (fd, initial) in files.items():
        info = os.fstat(fd)
        if (info.st_size, info.st_mtime_ns) != (initial.st_size, initial.st_mtime_ns):
            raise ValueError("watched file changed during observation")
        count = (info.st_size + page_size - 1) // page_size
        pages = (ctypes.c_ubyte * count)()
        start = clock.lib.warm_clock()
        if read_pages(fd, info.st_size, pages):
            raise OSError(ctypes.get_errno(), "could not query file residency")
        end = clock.lib.warm_clock()
        # The helper leaves one in-core bit per byte; bit_count counts pages.
        result[label] = (start, end, int.from_bytes(pages, "little"))
    return result


def changes(before, after):
    records = {}
    for label, (start, end, left) in before.items():
        at_start, at_end, right = after[label]
        records[label] = {"before_ticks": [start, end], "at_entry_ticks": [at_start, at_end],
                          "resident_before": left.bit_count(), "resident_at_entry": right.bit_count(),
                          "became_resident": (right & ~left).bit_count(),
                          "became_nonresident": (left & ~right).bit_count()}
    return records
