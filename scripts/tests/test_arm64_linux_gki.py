"""Check the optional GKI module interface on synthetic flat and EFI Images."""

import argparse
from pathlib import Path
import re
import struct
import subprocess
import tempfile

from scripts.pack_android_gki_abi import declarations
from scripts.tests.test_arm64_linux_alternatives import (
    BTI, RET, make_image, unlabelled_cfi_group, with_efi_stub,
)

# The PE section starts at 0x200. Both loaders must map linux_banner.
MAPPED_BANNER = 0x300


def image(version, *, branch="android12", symbol="Tgcd", target=0x200,
          suffix="", extra=(), crc_size=4, invalid_name=False,
          release=None, name="gcd", namespace=""):
    exports, versions, strings = 0x600, 0x610, 0x620
    label = name.encode("ascii") + b"\0"
    space = namespace.encode("ascii") + b"\0"
    size = (len(label) + len(space) + 7) & ~7
    names = [(0x200, symbol), (0x210, "Tother_entry"),
             (exports, "R__start_rodata"), (exports, "R__start___ksymtab" + suffix),
             (exports + 12, "R__stop___ksymtab" + suffix),
             (versions, "R__start___kcrctab" + suffix),
             (versions + crc_size, "R__stop___kcrctab" + suffix),
             (strings + size, "R__end_rodata")]
    data = make_image(0x1000, version=release or f"5.10.209-{branch}-9-fixture",
                      modern_kallsyms=True, extra_symbols=names + list(extra),
                      banner_offset=MAPPED_BANNER)
    # Returning a constant supplies no evidence of the two arguments.
    for entry in (0x200, 0x210):
        struct.pack_into("<3I", data, entry, BTI, 0x528000E0, RET)
    start = strings + (size if invalid_name else 0)
    struct.pack_into("<iii", data, exports, target - exports, start - exports - 4,
                     strings + len(label) - exports - 8)
    struct.pack_into("<I", data, versions, version)
    data[strings:strings + len(label) + len(space)] = label + space
    return data


def cases(crc):
    yield image(crc), True
    yield image(crc, suffix="_gpl"), True
    yield image(crc ^ 1), False
    yield image(crc, crc_size=8), False
    yield image(crc, invalid_name=True), False
    yield image(crc, extra=((0x604, "R__start___ksymtab"),)), False
    yield image(crc, extra=((0x614, "R__stop___kcrctab_gpl"),)), False
    crossed = image(crc)
    # The namespace offset is relative to the third field, not the value.
    struct.pack_into("<i", crossed, 0x608, 0x628 - 0x608)
    yield crossed, False
    assembly = image(crc)
    struct.pack_into("<i", assembly, 0x608, 0)
    yield assembly, True
    yield image(crc, target=0x210), False
    yield image(crc, branch="android13"), False
    yield image(crc, symbol="tgcd"), False
    yield image(crc, symbol="Wgcd"), False
    yield image(crc, extra=((0x200, "Talias"),)), False
    yield image(crc, extra=((0x608, "R__start_BTF"),)), False


def group_cases(abi):
    # The three exports all lower to int(void *), but the third one takes
    # a different struct pointer. Only the two clock helpers corroborate
    # one another, and only when both version records match.
    names = ("clk_enable", "clk_prepare", "eth_validate_addr")
    if not all(name in abi and abi[name][1] == "iPv" for name in names):
        return
    assert abi[names[0]][2] == abi[names[1]][2] != abi[names[2]][2]
    exports, versions, strings = 0x800, 0x820, 0x830
    markers = [(exports, "R__start_rodata"), (exports, "R__start___ksymtab"),
               (exports + 24, "R__stop___ksymtab"), (versions, "R__start___kcrctab"),
               (versions + 8, "R__stop___kcrctab"), (strings + 64, "R__end_rodata")]
    for other in names[1:]:
        data = unlabelled_cfi_group(8, "T" + other, markers, first="T" + names[0],
                                    banner_offset=MAPPED_BANNER)
        for i, name in enumerate((names[0], other)):
            at, label = exports + 12 * i, strings + 24 * i
            struct.pack_into("<iii", data, at, 0x200 + 32 * i - at, label - at - 4,
                             strings + 56 - at - 8)
            struct.pack_into("<I", data, versions + 4 * i, abi[name][0])
            data[label:label + len(name) + 1] = name.encode() + b"\0"
        yield data, other == names[1]
        broken = bytearray(data)
        broken[versions] ^= 1
        yield broken, False


def namespace_cases(name, crc, namespace, release=None):
    def build(space):
        return image(crc, symbol="T" + name, name=name, namespace=space, release=release)

    yield build(namespace), True
    if release:
        # A matching Module.symvers can qualify a declaration even when
        # the parser did not recover its prototype from the headers.
        yield build(namespace + "_OTHER"), False
        if namespace:
            yield build(""), False


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--neverd", required=True)
    parser.add_argument("--abi", type=Path, required=True)
    parser.add_argument("--build", type=Path)
    args = parser.parse_args()
    abi = {name: (crc, code, ordinal) for name, crc, code, ordinal in declarations(args.abi)}
    if "gcd" not in abi or abi["gcd"][1] != "mmm":
        print("The supplied interface omits the two-argument unsigned long gcd contract.")
        return 77
    checks = [(cases(abi["gcd"][0]), 0x200, "gcd", r"\buint64_t gcd\(uint64_t \w+, uint64_t \w+\)"),
              (group_cases(abi), 0x240, "local_callback", r"\bint32_t local_callback\(void\s*\*")]
    if args.build:
        from scripts.pack_android_gki_headers import configured_versions
        config = set((args.build / ".config").read_text().splitlines())
        release = (args.build / "include/config/kernel.release").read_text().strip()
        versions = configured_versions(args.build, config)
        for name, code, pattern in (
                ("gcd", "mmm", checks[0][3]),
                ("mpage_readpage", "iPvPv", r"\bint32_t mpage_readpage\(void\s*\*")):
            if name in versions and name in abi:
                crc, namespace = versions[name]
                if (crc, code) == abi[name][:2]:
                    checks.append((namespace_cases(name, crc, namespace, release),
                                   0x200, name, pattern))
    elif "mpage_readpage" in abi and abi["mpage_readpage"][1] == "iPvPv":
        # The XML alone carries the version and no namespace information.
        crc = abi["mpage_readpage"][0]
        checks.append((namespace_cases("mpage_readpage", crc, "EXAMPLE"),
                       0x200, "mpage_readpage", r"\bint32_t mpage_readpage\(void\s*\*"))
    with tempfile.TemporaryDirectory() as folder:
        for images, entry, name, prototype in checks:
            for index, (data, matches) in enumerate(images):
                flat = ["--loader=binary", "--processor=aarch64", "--load-base=0x540000"]
                for blob, flags, base in ((data, flat, 0x540000), (with_efi_stub(data), [], 0)):
                    # An explicit raw loader choice persists beside its input.
                    # Use a fresh project for each distinct image.
                    path = Path(folder) / f"{name}-{index}-{base:x}"
                    path.write_bytes(blob)
                    for mode in ("decompile", "fast-decompile"):
                        output = path.with_suffix(f".{mode}.c")
                        subprocess.run([args.neverd, mode, str(path), *flags, "--no-debug",
                                        f"--func={base + entry:#x}", "-o", str(output)], check=True)
                        text = output.read_text(encoding="utf-8")
                        assert name + "(" in text, (mode, index, base, text)
                        assert bool(re.search(prototype, text)) == matches, (mode, index, base, text)


if __name__ == "__main__":
    raise SystemExit(main())
