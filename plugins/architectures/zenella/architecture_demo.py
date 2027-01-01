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


def zen1_example() -> bytes:
    data = bytearray(zen2_example())
    data[24:26] = bytes.fromhex("01 80")
    return bytes(data)


def prezen_example() -> bytes:
    """Two K8 triads: an in-map conditional jump and two completions."""
    data = bytearray(0x40)
    data[8:11] = bytes.fromhex("00 80 02")
    data[0x20:0x40] = bytes.fromhex("56 34 00 00") + b"\xff" * 28
    return (bytes(data) + bytes.fromhex("fe f3 ff ff ff ff ff af") + b"\xff" * 16
            + bytes.fromhex("ff ff ef ff") + b"\xff" * 24 + bytes.fromhex("ff ff ff f7"))


def zen5_example() -> bytes:
    """Two plaintext research records with next and return sequence tags."""
    data = bytearray(0x3820)
    data[8:10] = data[0x322:0x324] = bytes.fromhex("15 80")
    data[24:26] = bytes.fromhex("10 b1")
    data[0x420:0x428] = bytes.fromhex("2a000840891c2800")
    data[0x440] = 1
    data[0x444:0x44c] = bytes.fromhex("00000000009c7f00")
    data[0x464] = 7
    return bytes(data)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    profiles = {"zen1": zen1_example, "zen2": zen2_example, "zen5": zen5_example,
                "prezen": prezen_example}
    parser.add_argument("--profile", choices=profiles, default="zen2")
    args = parser.parse_args()
    with args.output.open("xb") as stream:
        stream.write(profiles[args.profile]())
