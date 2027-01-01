"""Read ordinary kernel modules from a local build, ramdisk or DLKM partition.

Never mount a filesystem, restore archive metadata or turn member paths into
host paths. Only the files selected by the catalogue are materialized.
"""
from __future__ import annotations

from collections import deque
from contextlib import contextmanager, ExitStack, nullcontext
from typing import Callable, NamedTuple
import gzip
import hashlib
import io
import os
from pathlib import Path
import re
import shutil
import subprocess
import tarfile
import tempfile
import threading

if __package__:
    from . import linux_initramfs as ramdisk
    from . import linux_sparse
    from .linux_super import SuperImage
else:
    import linux_initramfs as ramdisk
    import linux_sparse
    from linux_super import SuperImage


MODULE_FILE = re.compile(r"([a-zA-Z0-9_-]+)\.ko(?:\.(?:gz|bz2|xz|zst|lz4|lzma))?")
LOAD_FILE = re.compile(r"modules\.load(?:\.[a-zA-Z0-9_+.-]+)?")
# Bound the expanded tar, all staged files together, and metadata enumeration.
MAX_BYTES = 512 << 20
MAX_ENTRIES = 65536
MAX_DIRECTORIES = 4096
MAX_LISTING = 4 << 20
MAX_PACKAGES = 4


def add_package_options(parser, source=None, *, providers=False):
    """Share input selectors between catalogue preparation and alias queries."""
    source = parser if source is None else source
    source.add_argument("--package", type=Path,
                        help="local tar, tar.gz, raw or Android sparse ext4/EROFS, initramfs, "
                             "UKI, boot, init_boot, vendor_boot, single-device super, Android ZIP or OTA payload.bin")
    parser.add_argument("--image", action="append", default=[],
                        help="exact .img name in a ZIP or OTA payload" +
                             (", repeat for providers" if providers else ""))
    parser.add_argument("--partition", action="append", default=[],
                        help="exact super partition name" + (", repeat for dependency partitions" if providers else ""))
    parser.add_argument("--metadata-slot", type=int,
                        help="zero-based super metadata slot, default 0")
    parser.add_argument("--backup-metadata", action="store_true",
                        help="read the backup geometry and table of the selected super slot")
    parser.add_argument("--ramdisk-index", type=int, action="append",
                        help="zero-based vendor_boot v4 fragment index, repeat to share modules")
    parser.add_argument("--package-root", help="relative module tree inside the package "
                        "(default lib/modules, use unstripped for unstripped_modules.tar.gz)")


def check_package_options(parser, args, *, list_partitions=False):
    if args.partition and (not args.package or args.ramdisk_index):
        parser.error("--partition requires --package without --ramdisk-index")
    if args.metadata_slot is not None or args.backup_metadata:
        if not (args.partition or list_partitions):
            parser.error("super metadata options require a super partition selection")
        if args.metadata_slot is not None and args.metadata_slot < 0:
            parser.error("--metadata-slot must be nonnegative")
    if args.package_root is not None and not args.package:
        parser.error("--package-root requires --package")
    if args.ramdisk_index and (not args.package or min(args.ramdisk_index) < 0):
        parser.error("--ramdisk-index requires --package and a nonnegative index")


def copy_bounded(source, output, limit):
    total = 0
    while chunk := source.read(min(1 << 20, limit - total + 1)):
        total += len(chunk)
        if total > limit:
            raise ValueError("module package byte limit exceeded")
        output.write(chunk)
    return total


def module_entries(entries, prefix):
    for name, member in entries:
        path = name.removeprefix("./")
        if not path.startswith(prefix):
            continue
        parts = path.split("/")
        if any(part in ("", ".", "..") or "\\" in part for part in parts):
            raise ValueError(f"invalid module archive path {path!r}")
        yield path[len(prefix):], member


def archive_entries(file):
    for number, member in enumerate(file, 1):
        if number > MAX_ENTRIES:
            raise ValueError("too many entries in module archive")
        if not member.isfile() or member.issparse():
            continue
        yield member.name, member


class Partition:
    """Use the reader's read-only list and cat commands, by inode below root."""

    def __init__(self, image, erofs, timeout):
        self.image = image
        self.erofs = erofs
        self.timeout = timeout
        name = "dump.erofs" if erofs else "debugfs"
        self.tool = shutil.which(name)
        if not self.tool:
            raise ValueError(f"reading {image} requires {name} on PATH")

    def query(self, target, limit, output=None):
        listing = output is None
        # The only path is the caller's validated root. Child names in the
        # directory listing never become commands, options or host paths.
        if self.erofs:
            selector = f"--nid={target}" if isinstance(target, int) else f"--path=/{target}"
            args = [self.tool, "--ls" if listing else "--cat", selector, self.image]
        else:
            selector = f"<{target}>" if isinstance(target, int) else f"/{target}"
            args = [self.tool, "-R", ("ls -p " if listing else "cat ") + selector,
                    self.image]
        with subprocess.Popen(args, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                              stderr=subprocess.DEVNULL,
                              env=dict(os.environ, LC_ALL="C")) as process:
            timer = threading.Timer(self.timeout, process.kill)
            timer.start()
            try:
                if listing:
                    result = process.stdout.read(limit + 1)
                    if len(result) > limit:
                        raise ValueError("module directory listing too large")
                else:
                    result = copy_bounded(process.stdout, output, limit)
                if process.wait() or (listing and not result):
                    raise ValueError(f"cannot read {target} in {self.image} with {self.tool}")
                return result
            finally:
                timer.cancel()
                if process.poll() is None:
                    process.kill()

    def listing(self, target):
        rows = self.query(target, MAX_LISTING).decode("utf-8", "surrogateescape").splitlines()
        if self.erofs:
            headers = [n for n, line in enumerate(rows)
                       if line.split() == ["NID", "TYPE", "FILENAME"]]
            if len(headers) != 1:
                raise ValueError("expected the dump.erofs --ls directory table")
            rows = rows[headers[0] + 1:]
        for line in rows:
            if not line.strip():
                continue
            if self.erofs:
                inode, kind, name = line.split(None, 2)
                directory, regular = kind == "2", kind == "1"
            else:
                _, inode, mode, _, _, name, _, _ = line.split("/")
                kind = int(mode, 8) >> 12
                directory, regular = kind == 4, kind == 8
            if not inode.isascii() or not inode.isdecimal():
                raise ValueError("unexpected module filesystem inode")
            if name not in (".", "..") and (directory or regular):
                yield int(inode), directory, name

    def entries(self, root):
        pending = deque([(root, "")])
        directories = {root}
        count = 0
        while pending:
            target, prefix = pending.popleft()
            for inode, directory, name in self.listing(target):
                count += 1
                if count > MAX_ENTRIES:
                    raise ValueError("too many module filesystem entries")
                if not name or "/" in name or "\\" in name or len(prefix) + len(name) > 4096:
                    raise ValueError("invalid module filesystem path")
                if not directory:
                    yield prefix + name, inode
                elif inode not in directories:
                    if len(directories) >= MAX_DIRECTORIES:
                        raise ValueError("too many module directories")
                    directories.add(inode)
                    pending.append((inode, prefix + name + "/"))


class ModuleEntry(NamedTuple):
    relative: str
    source: object
    write: Callable
    primary: bool


class ModulePackage:
    """One staging transaction and byte budget across the selected partitions."""

    def __init__(self, stage):
        self.index = {}
        self.primary = None
        self.load_files = {}
        self.alias_files = {}
        self.builtin_files = {}
        self.stage = stage
        self.written = []
        self.remaining = MAX_BYTES

    def add(self, entries, write, *, primary=False):
        if primary:
            self.primary = {}
        for relative, source in entries:
            filename = relative.rsplit("/", 1)[-1]
            if primary and LOAD_FILE.fullmatch(filename):
                self.load_files.setdefault(relative, []).append((source, write))
            if primary and filename == "modules.alias":
                self.alias_files.setdefault(relative, []).append((source, write))
            if primary and filename == "modules.builtin.modinfo":
                self.builtin_files.setdefault(relative, []).append((source, write))
            match = MODULE_FILE.fullmatch(filename)
            if match:
                name = match[1].replace("-", "_")
                entry = ModuleEntry(relative, source, write, primary)
                self.index.setdefault(name, []).append(entry)
                if primary:
                    self.primary.setdefault(name, []).append(entry)

    @contextmanager
    def alias_index(self, path, limit, *, builtin=False):
        """Use one driver index in the primary package and its release subtree."""
        files = self.builtin_files if builtin else self.alias_files
        kind = "modules.builtin.modinfo" if builtin else "modules.alias"
        option = "--package-builtin" if builtin else "--package-alias"
        if path is None:
            if len(files) != 1:
                raise ValueError(f"expected one {kind}, select a path with {option} PATH")
            path, = files
        choices = files.get(path)
        if not choices:
            raise ValueError(f"missing {kind} in primary package at {path!r}")
        if len(choices) != 1:
            raise ValueError(f"duplicate {kind} at {path!r}")
        member, write = choices[0]
        with io.BytesIO() as stream:
            write(member, limit, stream)
            stream.seek(0)
            self.load_tree(path, select=True)
            yield path, stream

    def load_tree(self, path, *, select=False):
        """Keep the metadata file's own release directory and any explicit providers."""
        prefix = path[:path.rfind("/") + 1]
        if not prefix:
            return self.primary

        def subtree(index):
            result = {}
            for name, choices in index.items():
                kept = [m for m in choices if not m.primary or m.relative.startswith(prefix)]
                if kept:
                    result[name] = kept
            return result

        modules = subtree(self.primary)
        if select:
            self.primary = modules
            self.index = subtree(self.index)
        return modules

    def stage_kernel(self, source):
        """Keep a ZIP or OTA kernel under the catalogue's byte and rollback policy."""
        if self.stage is None:
            raise ValueError("staging a kernel requires a staging directory")
        path = self.stage / "linux.core.img"
        with source.open("rb") as image, path.open("xb") as output:
            self.written.append(path)
            self.remaining -= copy_bounded(image, output, self.remaining)
        return path

    def materialize(self, name, *, primary=False):
        if self.stage is None:
            raise ValueError("materializing modules requires a staging directory")
        choices = (self.primary if primary else self.index).get(name, [])
        if not choices:
            raise ValueError(f"missing {name} in module package")
        if len(choices) != 1:
            raise ValueError(f"ambiguous files for {name} in module package")
        entry = choices[0]
        filename = entry.relative.rsplit("/", 1)[-1]
        # A numeric prefix also avoids platform-reserved filenames.
        path = self.stage / f"{len(self.written):02d}-{filename}"
        with path.open("xb") as output:
            self.written.append(path)
            size = entry.write(entry.source, self.remaining, output)
            if not size:
                raise ValueError(f"empty module {filename} in package")
            self.remaining -= size
        return path

    @contextmanager
    def staging(self):
        self.stage.mkdir(mode=0o700)
        try:
            yield self
        except BaseException:
            for path in self.written:
                path.unlink()
            self.stage.rmdir()
            raise


def uki_initrd(source, length, header, stack):
    """Use only the loader's unambiguous extent from this exact UKI."""
    boot = header.get("linux_boot") if isinstance(header, dict) else None
    if not isinstance(boot, dict) or boot.get("unified_kernel_image") is not True:
        raise ValueError("expected a Linux unified kernel image")
    start, size = boot.get("initrd_offset"), boot.get("initrd_size")
    if (type(start) is not int or type(size) is not int or start <= 0 or
            not 0 < size <= min(length - start, MAX_BYTES)):
        raise ValueError("UKI requires a single, bounded .initrd section")
    # The CLI reads by path. Bind its observations to the already open
    # file and retain only the bytes hashed here, even if it changes later.
    snapshot = stack.enter_context(tempfile.TemporaryFile())
    digest = hashlib.sha256()
    source.seek(0)
    while source.tell() < length:
        pos = source.tell()
        block = source.read(min(1 << 20, length - pos))
        if not block:
            raise ValueError("truncated UKI")
        digest.update(block)
        first, last = max(start, pos), min(start + size, pos + len(block))
        if first < last:
            snapshot.write(block[first - pos:last - pos])
    if source.read(1) or boot.get("input_sha256") != digest.hexdigest():
        raise ValueError("UKI digest does not match the selected file")
    return snapshot, size


def package_bootconfig(source, headers):
    """Report stored config bytes in file coordinates without unpacking the initrd."""
    length = source.seek(0, 2)
    source.seek(0)
    prefix = source.read(8)
    base = 0
    with ExitStack() as stack:
        if prefix == ramdisk.VENDOR_BOOT:
            kind = "vendor_boot"
            config = ramdisk.vendor_bootconfig(source, length)
        elif prefix == ramdisk.ANDROID_BOOT:
            kind = "boot"
            config = ramdisk.bootconfig_trailer(source, *ramdisk.android_extent(source, length))
        elif prefix.startswith(b"MZ"):
            if length > 2 * MAX_BYTES:
                raise ValueError("UKI package exceeds 1 GiB")
            kind = "uki"
            header = headers()
            initrd, size = uki_initrd(source, length, header, stack)
            base = header["linux_boot"]["initrd_offset"]
            config = ramdisk.bootconfig_trailer(initrd, 0, size)
        else:
            kind = "initramfs"
            source.seek(0)
            if not ramdisk.next_member(source, length).startswith(ramdisk.MEMBER_HEADERS):
                raise ValueError("expected a raw initramfs, Android boot image or UKI")
            config = ramdisk.bootconfig_trailer(source, 0, length)
    return {"source": kind, "bootconfig": config.describe(base) if config else None}


@contextmanager
def package_source(path, root, timeout, ramdisk_index, headers, *, filesystem_only=False):
    path = path.resolve(strict=True)
    if not path.is_file():
        raise ValueError(f"expected a module package file, got {path}")
    if not all(re.fullmatch(r"[a-zA-Z0-9_+.~-]+", part) and part not in (".", "..")
               for part in root.split("/")):
        raise ValueError("use a relative package root such as lib/modules")
    with ExitStack() as stack:
        raw = stack.enter_context(path.open("rb"))
        header = raw.read(1082)
        raw.seek(0)
        size = os.fstat(raw.fileno()).st_size
        vendor = header.startswith(ramdisk.VENDOR_BOOT)
        android = header.startswith(ramdisk.ANDROID_BOOT)
        if ramdisk_index is not None and not vendor:
            raise ValueError("--ramdisk-index requires vendor_boot v4")
        sparse = header.startswith(linux_sparse.MAGIC)
        if sparse and not filesystem_only:
            if size > 2 * MAX_BYTES:
                raise ValueError("Android sparse package too large")
            path = Path(stack.enter_context(tempfile.TemporaryDirectory())) / "partition.img"
            with path.open("x+b") as output:
                linux_sparse.expand(raw, output, MAX_BYTES, MAX_ENTRIES)
                output.seek(0)
                header = output.read(1082)
        erofs = header[1024:1028] == b"\xe2\xe1\xf5\xe0"
        ext = header[1080:1082] == b"\x53\xef"
        if sparse or filesystem_only:
            if not (erofs or ext):
                source = "super partition" if filesystem_only else "Android sparse image"
                raise ValueError(f"expected ext4 or EROFS in {source}")
            partition = Partition(path, erofs, timeout)
            yield partition.entries(root), partition.query
            return
        efi = header.startswith(b"MZ") and header[257:262] != b"ustar"
        compressed = header.startswith(ramdisk.GZIP)
        prefix = header
        if header.startswith(b"\0") and not (erofs or ext) and size <= MAX_BYTES:
            prefix = ramdisk.next_member(raw, size)
            raw.seek(0)
        cpio = prefix.startswith(ramdisk.MEMBER_HEADERS)
        # gzip is also used by staging archives. Peek at its first member
        # before choosing the CPIO or tar reader.
        if compressed:
            if size > MAX_BYTES:
                raise ValueError("module archive too large")
            with gzip.GzipFile(fileobj=raw) as gz:
                cpio = gz.read(6) in ramdisk.NEWC
            raw.seek(0)
        if vendor or android or cpio or efi:
            if efi:
                if not headers or size > 2 * MAX_BYTES:
                    raise ValueError("UKI package requires NeverD headers and at most 1 GiB")
                raw, size = uki_initrd(raw, size, headers(path), stack)
            if vendor:
                extents = ramdisk.vendor_extents(raw, size, ramdisk_index)
            elif android:
                extents = [ramdisk.android_extent(raw, size)]
            else:
                extents = [(0, size)]
            entries = ramdisk.ramdisk_entries(raw, extents, stack, MAX_BYTES, MAX_ENTRIES)
            yield module_entries(entries, root + "/"), ramdisk.write_extent
        elif (erofs or ext) and not compressed and header[257:262] != b"ustar":
            partition = Partition(path, erofs, timeout)
            yield partition.entries(root), partition.query
        else:
            if compressed:
                expanded = stack.enter_context(tempfile.TemporaryFile())
                with gzip.GzipFile(fileobj=raw) as gz:
                    copy_bounded(gz, expanded, MAX_BYTES)
                expanded.seek(0)
                raw = expanded
            elif path.stat().st_size > MAX_BYTES:
                raise ValueError("module archive too large")
            archive = stack.enter_context(tarfile.open(fileobj=raw, mode="r:"))

            def write(member, limit, output):
                if not 0 <= member.size <= limit:
                    raise ValueError("invalid or oversized module archive file")
                with archive.extractfile(member) as source:
                    return copy_bounded(source, output, limit)

            yield module_entries(archive_entries(archive), root + "/"), write


@contextmanager
def module_package(path, root, stage, timeout, ramdisk_index=None, headers=None, providers=(),
                   *, partitions=(), metadata_slot=None, backup_metadata=False):
    """Read the target from its selected source, then search all sources for providers."""
    if not partitions and (metadata_slot is not None or backup_metadata):
        raise ValueError("super metadata selection requires a partition")
    if len(providers) + (len(partitions) or int(path is not None)) > MAX_PACKAGES:
        raise ValueError(f"at most {MAX_PACKAGES} module packages can be open together")
    package = ModulePackage(stage.parent.resolve(strict=True) / stage.name if stage is not None else None)
    with ExitStack() as stack:
        if partitions:
            if path is None or not path.is_file() or ramdisk_index is not None:
                raise ValueError("super partitions require a package file without ramdisk selection")
            directory = Path(stack.enter_context(tempfile.TemporaryDirectory()))
            with path.open("rb") as stream:
                image = SuperImage(stream, metadata_slot or 0, backup_metadata)
                paths = image.extract(partitions, directory, MAX_BYTES)
            for i, item in enumerate(paths):
                source = package_source(item, root if not i else "lib/modules", timeout,
                                        None, None, filesystem_only=True)
                package.add(*stack.enter_context(source), primary=i == 0)
        elif path is not None:
            source = package_source(path, root, timeout, ramdisk_index, headers)
            package.add(*stack.enter_context(source), primary=True)
        for provider in providers:
            source = package_source(provider, "lib/modules", timeout, None, headers)
            package.add(*stack.enter_context(source))
        with package.staging() if stage is not None else nullcontext():
            yield package
