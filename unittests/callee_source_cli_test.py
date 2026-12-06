#!/usr/bin/env python3
"""Check source selection over independently encoded PE, ELF and Mach-O inputs."""
import argparse
import json
from pathlib import Path
import re
import struct
import subprocess
import tempfile


TIMEOUT_SECONDS = 60
STRIDE = 32


def run(command, success=True):
    result = subprocess.run(command, capture_output=True, text=True,
                            timeout=TIMEOUT_SECONDS)
    assert (result.returncode == 0) == success, (command, result)
    return result


def bodies(count, cycle=False, stale=None, incoming=False):
    code = bytearray(b'\xcc' * (STRIDE * (count + 1)))
    sizes = []
    for i in range(count + 1):
        if i < count - 1 or (cycle and i == count - 1):
            target = i + 1 if i < count - 1 else 0
            # sub rsp,40; call next; add eax,1; add rsp,40; ret
            body = (b'\x48\x83\xec\x28\xe8' +
                    struct.pack('<i', STRIDE * (target - i) - 9) +
                    b'\x83\xc0\x01\x48\x83\xc4\x28\xc3')
            if i == stale:
                # Observe the previous CALL's physical return slot.
                body = body[:9] + b'\x48\x8b\x44\x24\xf8' + body[12:]
                if incoming:
                    # Keep the declared sub-rsp prologue, but move SP above
                    # the entry before the CALL. Its write is outside the
                    # local source frame; restore SP before the epilogue.
                    body = (b'\x48\x83\xec\x28\x48\x83\xc4\x50\xe8' +
                            struct.pack('<i', STRIDE * (target - i) - 13) +
                            b'\x48\x8b\x44\x24\xf8\x48\x83\xec\x50' +
                            b'\x48\x83\xc4\x28\xc3')
        else:
            body = b'\xb8\x25\x00\x00\x00\xc3'  # mov eax,37; ret
        code[STRIDE * i:STRIDE * i + len(body)] = body
        sizes.append(len(body))
    return bytes(code), sizes


def image_pe(code, sizes, machine=0x8664):
    raw_size = (len(code) + 511) & ~511
    pdata_rva = (0x1000 + raw_size + 4095) & ~4095
    if machine == 0xAA64:
        assert all(0 < size <= STRIDE and size % 4 == 0 for size in sizes)
        # ARM64 packed leaf records: flag 1, then length in 4-byte units.
        pdata = b''.join(struct.pack('<II', 0x1000 + i * STRIDE,
                                     1 | ((size // 4) << 2))
                         for i, size in enumerate(sizes))
    else:
        assert machine == 0x8664
        pdata = b''.join(struct.pack('<III', 0x1000 + i * STRIDE,
                                    0x1000 + i * STRIDE + size,
                                    pdata_rva + 0x1000 + (8 if size == 6 else 0))
                         for i, size in enumerate(sizes))
    pdata_size = (len(pdata) + 511) & ~511
    assert pdata_size <= 0x1000
    data = bytearray(0x200 + raw_size + pdata_size + 0x200)
    data[:2] = b'MZ'
    struct.pack_into('<I', data, 0x3c, 0x80)
    data[0x80:0x84] = b'PE\0\0'
    struct.pack_into('<HHIIIHH', data, 0x84, machine, 3, 0, 0, 0, 0xf0, 0x22)
    optional = 0x98
    struct.pack_into('<H', data, optional, 0x20b)
    struct.pack_into('<I', data, optional + 4, raw_size)
    struct.pack_into('<IIQ', data, optional + 16, 0x1000, 0x1000, 0x180000000)
    struct.pack_into('<II', data, optional + 32, 0x1000, 0x200)
    struct.pack_into('<II', data, optional + 56, pdata_rva + 0x2000, 0x200)
    struct.pack_into('<H', data, optional + 68, 3)
    struct.pack_into('<I', data, optional + 108, 16)
    struct.pack_into('<II', data, optional + 112 + 3 * 8, pdata_rva, len(pdata))
    sections = [(b'.text', 0x1000, 0x200, raw_size, code, 0x60000020),
                (b'.pdata', pdata_rva, 0x200 + raw_size, pdata_size, pdata, 0x40000040),
                (b'.xdata', pdata_rva + 0x1000, 0x200 + raw_size + pdata_size,
                 0x200, b'\x01\x04\x01\x00\x04\x42\x00\x00\x01\x00\x00\x00', 0x40000040)]
    for i, (name, rva, offset, raw, payload, flags) in enumerate(sections):
        section = optional + 0xf0 + i * 40
        struct.pack_into('<8sIIIIIIHHI', data, section, name, len(payload),
                         rva, raw, offset, 0, 0, 0, 0, flags)
        data[offset:offset + len(payload)] = payload
    return bytes(data), 0x180001000


def image_elf(code, sizes, machine=62):
    data = bytearray(0x1000)
    data[:7] = b'\x7fELF\x02\x01\x01'
    struct.pack_into('<HHIQQQIHHHHHH', data, 16, 2, machine, 1, 0x401000, 64,
                     0, 0, 64, 56, 1, 64, 0, 0)
    struct.pack_into('<IIQQQQQQ', data, 64, 1, 5, 0, 0x400000, 0x400000,
                     len(data) + len(code), len(data) + len(code), 0x1000)
    data.extend(code)
    # The ELF entry may be a process startup stub; declare the callable
    # functions explicitly, as .pdata does for the PE control.
    names = bytearray(b'\0')
    symbols = bytearray(24)
    for i, size in enumerate(sizes):
        symbols.extend(struct.pack('<IBBHQQ', len(names), 0x12, 0, 1,
                                   0x401000 + i * STRIDE, size))
        names.extend(f'sub_{0x401000 + i * STRIDE:X}'.encode() + b'\0')
    symbol_offset = len(data)
    data.extend(symbols)
    name_offset = len(data)
    data.extend(names)
    section_names = b'\0.text\0.symtab\0.strtab\0.shstrtab\0'
    section_name_offset = len(data)
    data.extend(section_names)
    data.extend(bytes((-len(data)) % 8))
    struct.pack_into('<Q', data, 40, len(data))
    struct.pack_into('<HH', data, 60, 5, 4)
    data.extend(bytes(64))
    for row in ((1, 1, 6, 0x401000, 0x1000, len(code), 0, 0, 16, 0),
                (7, 2, 0, 0, symbol_offset, len(symbols), 3, 1, 8, 24),
                (15, 3, 0, 0, name_offset, len(names), 0, 0, 1, 0),
                (23, 3, 0, 0, section_name_offset, len(section_names), 0, 0, 1, 0)):
        data.extend(struct.pack('<IIQQQQIIQQ', *row))
    return bytes(data), 0x401000


def image_macho(code, sizes, arm64):
    base, text_off = 0x100000000, 0x1000
    entry = base + text_off
    symoff = (text_off + len(code) + 7) & ~7
    strings = bytearray(b'\0')
    symbols = bytearray()
    for index in range(len(sizes)):
        address = entry + index * STRIDE
        symbols.extend(struct.pack('<IBBHQ', len(strings), 0x0F, 1, 0, address))
        strings.extend(f'sub_{address:X}'.encode() + b'\0')
    stroff = symoff + len(symbols)
    load = (
        struct.pack('<II16sQQQQIIII', 0x19, 152, b'__TEXT',
                    base, 0x2000, 0, text_off + len(code), 5, 5, 1, 0)
        + struct.pack('<16s16sQQIIIIIIII', b'__text', b'__TEXT', entry, len(code),
                      text_off, 2, 0, 0, 0x80000400, 0, 0, 0)
        + struct.pack('<IIQQ', 0x80000028, 24, text_off, 0)
        + struct.pack('<6I', 2, 24, symoff, len(sizes), stroff, len(strings))
    )
    cpu, subtype = (0x0100000C, 0) if arm64 else (0x01000007, 3)
    header = struct.pack('<8I', 0xFEEDFACF, cpu, subtype, 2, 3, len(load), 1, 0)
    data = (header + load).ljust(text_off, b'\0') + code
    return data.ljust(symoff, b'\0') + symbols + strings, entry


def native_leaf_bodies(arch):
    def body(value):
        if arch == 'arm64':
            return struct.pack('<II', 0xD2800000 | (value << 5), 0xD65F03C0)
        if arch == 'rv64':
            return struct.pack('<II', (value << 20) | 0x513, 0x00008067)
        assert arch == 'x64'
        return b'\xb8' + struct.pack('<I', value) + b'\xc3'

    leaves = [body(value) for value in (37, 41, 53)]
    return b''.join(leaf.ljust(STRIDE, b'\0') for leaf in leaves), [len(leaf) for leaf in leaves]


def portable_selection_fixtures():
    return (
        ('pe-arm64.exe', 'arm64', lambda c, s: image_pe(c, s, 0xAA64)),
        ('elf-arm64.elf', 'arm64', lambda c, s: image_elf(c, s, 183)),
        ('elf-rv64.elf', 'rv64', lambda c, s: image_elf(c, s, 243)),
        ('macho-x64', 'x64', lambda c, s: image_macho(c, s, False)),
        ('macho-arm64', 'arm64', lambda c, s: image_macho(c, s, True)),
    )


def check_portable_selectors(args, directory):
    for basename, arch, make_image in portable_selection_fixtures():
        image, root = make_image(*native_leaf_bodies(arch))
        path = directory / basename
        path.write_bytes(image)
        selected = f'sub_{root:X}'
        for command in (['decompile'], ['export', '--format=decompile'],
                        ['export', '--format=ir']):
            output = directory / 'portable-output'
            views = []
            for selector in (hex(root), f'{root:X}', selected):
                output.unlink(missing_ok=True)
                run([str(args.neverd), command[0], str(path), *command[1:],
                     '--no-debug', '--func=' + selector, '-o', str(output)])
                views.append(output.read_bytes())
            assert views[0] and views[0] == views[1] == views[2], (basename, command, views)
            if command[-1] != '--format=ir':
                text = views[0].decode('utf-8')
                assert definitions(text) == {selected}, (basename, command, text)


def check_exported_pe_selectors(args, directory):
    for arch, machine in (('x64', 0x8664), ('arm64', 0xAA64)):
        code, sizes = native_leaf_bodies(arch)
        # Only the entry has unwind metadata. The second leaf is known by its
        # export name, and need not be in the initial function inventory.
        raw_image, root = image_pe(code, sizes[:1], machine)
        image = bytearray(raw_image)
        xdata_section = 0x98 + 0xF0 + 2 * 40
        rva = struct.unpack_from('<I', image, xdata_section + 12)[0] + 0x40
        offset = struct.unpack_from('<I', image, xdata_section + 20)[0] + 0x40
        struct.pack_into('<I', image, xdata_section + 8, 0xC0)
        directory_entry = 0x98 + 112
        struct.pack_into('<II', image, directory_entry, rva, 0x80)
        struct.pack_into('<IIHHIIIIIII', image, offset,
                         0, 0, 0, 0, rva + 0x50, 1, 1, 1,
                         rva + 0x28, rva + 0x2C, rva + 0x30)
        struct.pack_into('<IIH', image, offset + 0x28, 0x1000 + STRIDE,
                         rva + 0x60, 0)
        image[offset + 0x50:offset + 0x59] = b'leaf.exe\0'
        image[offset + 0x60:offset + 0x6E] = b'exported_leaf\0'
        path = directory / f'exported-leaf-{arch}.exe'
        path.write_bytes(image)
        for fmt in ('decompile', 'ir'):
            outputs = []
            for selector in (hex(root + STRIDE), 'exported_leaf'):
                output = directory / 'exported-leaf-output'
                run([str(args.neverd), 'export', str(path), '--format=' + fmt,
                     '--no-debug', '--func=' + selector, '-o', str(output)])
                outputs.append(output.read_bytes())
            assert outputs[0] and outputs[0] == outputs[1], (arch, fmt)
            assert b'exported_leaf' in outputs[1], (arch, fmt)
            output.unlink()
            result = run([str(args.neverd), 'export', str(path),
                          '--format=' + fmt, '--no-debug',
                          '--func=missing_exported_leaf', '-o', str(output)],
                         success=False)
            assert 'function not found' in result.stderr and not output.exists()


def definitions(source):
    return set(re.findall(r'^\S[^\n]*\b(sub_[0-9A-F]+)\([^\n]*\) \{',
                          source, re.MULTILINE))


def check(args, directory, kind, make_image):
    def fixture(count, **options):
        payload, entry = make_image(*bodies(count, **options))
        path = directory / ('input.' + kind)
        path.write_bytes(payload)
        return path, entry

    def decompile(path, entry, callees=True, success=True, selector=None):
        output = directory / 'output.c'
        output.write_text('existing output must survive\n')
        command = [str(args.neverd), 'decompile', str(path), '--no-debug',
                   '--func=' + (selector or hex(entry)),
                   '-o', str(output)]
        if callees:
            command.append('--callees')
        result = run(command, success)
        text = output.read_text()
        if not success:
            assert text == 'existing output must survive\n', text
        return text, result

    def export_source(path, selector, fmt):
        output = directory / 'export-output'
        output.unlink(missing_ok=True)
        run([str(args.neverd), 'export', str(path), '--no-debug',
             '--format=' + fmt, '--func=' + selector, '-o', str(output)])
        return output.read_bytes()

    def export_views(path, entry, fmt):
        selectors = (hex(entry), f'{entry:X}', f'sub_{entry:X}')
        views = [export_source(path, selector, fmt) for selector in selectors]
        assert views[0] and views[0] == views[1] == views[2], views
        return views[0]

    path, entry = fixture(3)
    names = {f'sub_{entry + STRIDE * i:X}' for i in range(3)}
    tree = json.loads(run([str(args.neverd), 'calltree', str(path), '--no-debug',
                          '--func=' + hex(entry), '--max-depth=64', '--json']).stdout)
    assert tree['complete'] and not tree['depth_limited'], tree
    assert tree['bottom_up'] == [f'0x{entry + STRIDE * i:X}' for i in (2, 1, 0)], tree
    text, _ = decompile(path, entry)
    assert definitions(text) == names, text
    assert 'neverd.not-decompiled' not in text, text
    named, _ = decompile(path, entry, selector=f'sub_{entry:X}')
    assert definitions(named) == names, named
    single, _ = decompile(path, entry, callees=False)
    assert definitions(single) == {f'sub_{entry:X}'}, single
    if kind == 'exe':
        # LEA returns a sibling whose only independent identity is in .pdata.
        # It is declared as a code address even when only the caller is emitted.
        code, sizes = bodies(3)
        code = bytearray(code)
        body = b'\x48\x8d\x05' + struct.pack('<i', 2 * STRIDE - 7) + b'\xc3'
        code[:STRIDE] = body + b'\xcc' * (STRIDE - len(body))
        sizes[0] = len(body)
        pe, root = make_image(bytes(code), sizes)
        sibling = directory / 'address-of-sibling.exe'
        sibling.write_bytes(pe)
        views = [decompile(sibling, root, callees=False, selector=spelling)[0]
                 for spelling in (hex(root), f'{root:X}', f'sub_{root:X}')]
        assert views[0] == views[1] == views[2], views
        assert definitions(views[0]) == {f'sub_{root:X}'}, views[0]
        assert f'sub_{root + 2 * STRIDE:X}' in views[0], views[0]
        exported = export_views(sibling, root, 'decompile').decode('utf-8')
        assert definitions(exported) == {f'sub_{root:X}'}, exported
        assert f'sub_{root + 2 * STRIDE:X}' in exported, exported
        export_views(sibling, root, 'ir')
    else:
        exported = export_views(path, entry, 'decompile').decode('utf-8')
        assert definitions(exported) == {f'sub_{entry:X}'}, exported
        export_views(path, entry, 'ir')
    if args.compiler:
        harness = directory / 'harness.c'
        harness.write_text(text + f'\nint main(void) {{ return sub_{entry:X}() != 39; }}\n')
        for optimization in ('-O0', '-O2'):
            exe = directory / ('control-' + kind + optimization + '.exe')
            run([str(args.compiler), '-std=gnu11', optimization, str(harness), '-o', str(exe)])
            run([str(exe)])
    # A directly called leaf need not have unwind rows or symbols. NOPs
    # before it also leave no INT3 padding hint for load-time discovery.
    code, sizes = bodies(3)
    code = bytearray(code)
    start, end = STRIDE + sizes[1], 2 * STRIDE
    code[start:end] = b'\x90' * (end - start)
    payload, entry = make_image(bytes(code), sizes[:2])
    path = directory / ('leaf-without-metadata.' + kind)
    path.write_bytes(payload)
    text, _ = decompile(path, entry)
    assert definitions(text) == {f'sub_{entry + STRIDE * i:X}' for i in range(3)}, text
    assert 'neverd.not-decompiled' not in text, text
    leaf, _ = decompile(path, entry + 2 * STRIDE)
    assert definitions(leaf) == {f'sub_{entry + 2 * STRIDE:X}'}, leaf
    if args.compiler:
        harness = directory / 'leaf-harness.c'
        harness.write_text(text + f'\nint main(void) {{ return sub_{entry:X}() != 39; }}\n')
        for optimization in ('-O0', '-O2'):
            exe = directory / ('leaf-control-' + kind + optimization + '.exe')
            run([str(args.compiler), '-std=gnu11', optimization, str(harness), '-o', str(exe)])
            run([str(exe)])
    # The closure ends exactly at the public depth ceiling, then exceeds it.
    path, entry = fixture(65)
    text, _ = decompile(path, entry)
    assert len(definitions(text)) == 65, text
    path, entry = fixture(66)
    _, result = decompile(path, entry, success=False)
    assert 'call-depth limit' in result.stderr, result
    # A cycle terminates the graph query. Its source is never executed.
    path, entry = fixture(3, cycle=True)
    text, _ = decompile(path, entry)
    assert definitions(text) == {f'sub_{entry + STRIDE * i:X}' for i in range(3)}, text
    # A fixed local CALL slot is explicitly written in the source frame.
    path, entry = fixture(2, stale=0)
    text, _ = decompile(path, entry)
    assert definitions(text) == {f'sub_{entry:X}', f'sub_{entry + STRIDE:X}'}, text
    assert f'0x{entry + 9:X}' in text, text
    assert 'neverd.not-decompiled' not in text, text
    # A CALL write outside that frame remains refused and cannot overwrite
    # the caller's existing output.
    path, entry = fixture(2, stale=0, incoming=True)
    _, result = decompile(path, entry, success=False)
    assert 'physical CALL return slot' in result.stderr, result
    path, entry = fixture(3, stale=1, incoming=True)
    text, _ = decompile(path, entry)
    assert definitions(text) == {f'sub_{entry:X}', f'sub_{entry + 2 * STRIDE:X}'}, text
    assert text.startswith(f'/* neverd.not-decompiled: sub_{entry + STRIDE:X} at '), text
    assert 'physical CALL return slot' in text, text
    print(kind + ': closure, names, single selection, depth boundary, cycle and refusals passed')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--neverd', type=Path, required=True)
    parser.add_argument('--compiler', type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='neverd-callee-source-') as name:
        for kind, maker in (('exe', image_pe), ('elf', image_elf)):
            check(args, Path(name), kind, maker)
        check_portable_selectors(args, Path(name))
        check_exported_pe_selectors(args, Path(name))
    if not args.compiler:
        print('SKIP: compiled C controls require --compiler')


if __name__ == '__main__':
    main()
