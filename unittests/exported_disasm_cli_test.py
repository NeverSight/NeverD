#!/usr/bin/env python3
"""Disassemble only code named by a PE export when metadata is missing."""
import argparse
from pathlib import Path
import struct
import tempfile

from callee_source_cli_test import STRIDE, image_pe, native_leaf_bodies, run


def image_with_exports(arch, machine):
    code, sizes = native_leaf_bodies(arch)
    base, entry = image_pe(code, sizes[:1], machine)
    image = bytearray(base)
    pdata_header = 0x98 + 0xF0 + 40
    xdata_header = pdata_header + 40
    pdata_rva = struct.unpack_from('<I', image, pdata_header + 12)[0]
    xdata_rva, _, xdata_off = struct.unpack_from('<III', image, xdata_header + 12)
    # Keep this data export outside the executable section, and put a
    # forwarder inside an executable export directory to check both filters.
    struct.pack_into('<I', image, pdata_header + 8, 0x110)
    struct.pack_into('<I', image, xdata_header + 8, 0x140)
    struct.pack_into('<I', image, xdata_header + 36, 0x60000020)
    rva, off = xdata_rva + 0x40, xdata_off + 0x40
    struct.pack_into('<II', image, 0x98 + 112, rva, 0xC0)
    struct.pack_into('<IIHHIIIIIII', image, off, 0, 0, 0, 0, rva + 0x60,
                     1, 3, 3, rva + 0x28, rva + 0x34, rva + 0x40)
    struct.pack_into('<III', image, off + 0x28,
                     pdata_rva + 0x100, 0x1000 + STRIDE, rva + 0xA0)
    struct.pack_into('<III', image, off + 0x34,
                     rva + 0x70, rva + 0x7A, rva + 0x88)
    struct.pack_into('<HHH', image, off + 0x40, 0, 1, 2)
    for where, text in ((0x60, b'leaf.exe\0'), (0x70, b'data_leaf\0'),
                        (0x7A, b'exported_leaf\0'), (0x88, b'forwarded_leaf\0'),
                        (0xA0, b'module.exported_leaf\0')):
        image[off + where:off + where + len(text)] = text
    return bytes(image), entry + STRIDE


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--neverd', type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='neverd-exported-disasm-') as tmp:
        for arch, machine in (('x64', 0x8664), ('arm64', 0xAA64)):
            image, entry = image_with_exports(arch, machine)
            path = Path(tmp) / f'leaf-{arch}.exe'
            path.write_bytes(image)
            cmd = [str(args.neverd), 'disasm', str(path), '--no-debug']
            by_addr = run([*cmd, '--func=' + hex(entry)]).stdout
            by_name = run([*cmd, '--func=exported_leaf']).stdout
            assert f'; exported_leaf (0x{entry:X},' in by_name, by_name
            instructions = lambda view: [line for line in view.splitlines()
                                          if line.startswith('  0x')]
            assert instructions(by_addr) and instructions(by_addr) == instructions(by_name), (by_addr, by_name)
            for name in ('data_leaf', 'forwarded_leaf', 'missing_leaf'):
                failure = run([*cmd, '--func=' + name], success=False)
                assert 'function not found' in failure.stderr, failure


if __name__ == '__main__':
    main()
