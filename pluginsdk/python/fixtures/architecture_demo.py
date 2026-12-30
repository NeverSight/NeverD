"""Write a synthetic parser fixture, not an installable CPU update."""

import argparse
from pathlib import Path


def zen2_example() -> bytes:
    """Two reachable packages. The header intentionally has no signature."""
    data = bytearray(0xc80)
    data[8:10] = b"\x04\x80"
    data[24:26] = b"\x00\x87"
    data[0x322:0x324] = b"\x04\x80"
    # rcx = rax; rdx = rax - 42; if zero jump to uc_1fc1, else increment
    # rcx and complete. The second package XORs rcx with 0x55 and completes.
    data[0x380:0x3c8] = bytes.fromhex(
        "00000082081c5000 2a000840891c2800 c11f000020000200 010008c4089c2f00 02000000 "
        "550008c4089c5a00 00000000009c7f00 00000000009c7f00 00000000009c7f00 02000000"
    )
    return bytes(data)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    with args.output.open("xb") as stream:
        stream.write(zen2_example())
