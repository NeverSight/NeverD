#!/usr/bin/env python3
"""GUI source requests and CLI flags reach the real semantic synthesis engine."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile

from transport_test import Client


ENTRY = 0x400078
# Both entry points decompile the entire function before returning a page.
DECOMPILE_TIMEOUT_SECONDS = 90
WEIGHTED_MASKS = (0x7A6D35C1, 0xB53C678A, 0x4EF0A903, 0xD2195A6C)
WEIGHTED_UNION = 0
for _mask in WEIGHTED_MASKS:
    WEIGHTED_UNION |= _mask
PRODUCT_MASKS = (0x91A2C45E, 0x6F3C92A1, 0xD8743BC6, 0x25E9A70D)
PRODUCT_UNION = 0
for _mask in PRODUCT_MASKS:
    PRODUCT_UNION |= _mask
VIEW_MASKS = tuple(0x10001 << bit for bit in range(16))
VIEW_KEYS = tuple((0x13579BDF * (bit + 1)) & 0xFFFFFFFF for bit in range(16))
VIEW_KEY = 0
for _mask, _key in zip(VIEW_MASKS, VIEW_KEYS):
    VIEW_KEY |= _mask & _key


def affine_elf():
    # System V x64: 182*x + 73*y + 211*z + 37
    #                + (x >> 4) - ((x >> 2) >> 2), all in 32-bit registers.
    # Keep the original shifts as distinct instructions, independent of a
    # fixture compiler's optimization and instruction-selection policies.
    code = bytes.fromhex(
        "69c7b6000000 6bce49 01c8 69cad3000000 01c8 83c025 "
        "89f9 c1e904 89fa c1ea02 c1ea02 29d1 01c8 c3")
    return elf(code)


def quadratic_elf():
    # System V x64: 11*x*x + 73*x*y + 182*y + 211*z + 37, plus the
    # same right-shift residual as the affine fixture.
    code = bytes.fromhex(
        "89f8 0fafc7 6bc00b 89f9 0fafce 6bc949 01c8 "
        "69ceb6000000 01c8 69cad3000000 01c8 83c025 "
        "89f9 c1e904 89fa c1ea02 c1ea02 29d1 01c8 c3")
    return elf(code)


def masked_elf():
    # System V x64: 37 * (((x ^ 0x39) | (y ^ 0x6d)) +
    #                    (x ^ ~0x39)) + 37, then OR 0x55 and add z.
    # The equivalent two-XOR form is (37*((x ^ ~0x39)&(y ^ 0x6d))|0x55)+z.
    code = bytes.fromhex(
        "89f8 3539000000 89f1 83f16d 09c8 83f7c6 01f8 "
        "6bc025 83c025 83c855 01d0 c3")
    return elf(code)


def balanced_fields_elf():
    # U = x ^ y ^ z. Keep one copy of each of the two unit fields,
    # subtracting two copies of their intersection in 32-bit arithmetic.
    a, b = 0xd6abf15b, 0x69f349b2
    code = (bytes.fromhex("89f8 31f0 31d0 89c1 89c2 25") + struct.pack("<I", a)
            + bytes.fromhex("81e1") + struct.pack("<I", b)
            + bytes.fromhex("81e2") + struct.pack("<I", a & b)
            + bytes.fromhex("01c8 01d2 29d0 c3"))
    return elf(code), f"((x ^ y ^ z) & {a ^ b}U)"


def redistributed_fields_elf():
    # Fifteen signed views of x ^ y ^ z. Independently swapping bits between
    # same-sign masks hides their cancellations while preserving the column sums.
    terms = (
        (-1, 0x1b18aa3c), (-1, 0xebcc2443), (-1, 0x34871274),
        (1, 0x07de2d2c), (1, 0x199cbd04), (1, 0x640d6cf2),
        (1, 0xbb673f94), (-1, 0x5b64fda4), (1, 0x8a606024),
        (-1, 0xd26d6e14), (1, 0x434c9677), (-1, 0x490ea5d6),
        (1, 0x78072318), (1, 0xda00c854), (-1, 0xaa560d0c),
    )
    code = bytearray.fromhex("89f8 31f0 31d0 31d2")
    for sign, mask in terms:
        code += bytes.fromhex("89c1 81e1") + struct.pack("<I", mask)
        code += bytes.fromhex("01ca" if sign == 1 else "29ca")
    code += bytes.fromhex("89d0 c3")
    return elf(code), "((x ^ y ^ z) & 0x04017930U)"


def mixed_weight_fields_elf():
    # Overlapping fields over x ^ y ^ z, including changes in high positions
    # annihilated by their scalar in the 32-bit product.
    terms = (
        (24, 0xc4090b88), (12, 0xa4e2a86a), (-6, 0x5aec9268),
        (-12, 0x15ee21e3), (-6, 0x54b3d90c), (-12, 0x320c4d81),
        (12, 0x13a05400), (24, 0x37180286), (-48, 0xc4080288),
        (6, 0x2f844524), (6, 0xda5f1a44), (-24, 0x63112946),
        (24, 0x800c21c9),
    )
    return weighted_mask_elf(terms), "(6U * ((x ^ y ^ z) & 0x7b841404U))"


def signed_weight_fields_elf():
    rng = random.Random(88123)
    positive = rng.getrandbits(32)
    negative = rng.getrandbits(32) & ~positive
    terms = []
    for block in range(8):
        weight = (block + 2) * (-1 if block % 2 else 1)
        other = weight - 1 if block == 0 else weight
        # Only the first pair of complete partitions leaves one signed unit.
        for sign, field in ((1, positive), (-1, negative)):
            a, b = rng.getrandbits(32), rng.getrandbits(32)
            terms.extend(((sign * weight, field & a), (sign * weight, field & ~a),
                          (-sign * other, field & b), (-sign * other, field & ~b)))
        a, b = rng.getrandbits(32), rng.getrandbits(32)
        k = 2 * block + 7
        terms.extend(((k, a), (k, b), (-k, a ^ b), (-2 * k, a & b)))
    rng.shuffle(terms)
    return weighted_mask_elf(terms), (
        f"(((x ^ y ^ z) & {positive}U) - ((x ^ y ^ z) & {negative}U))")


def sliced_product_elf(*, staggered=False):
    # System V x64: split each input at bit 11. Only the all-high
    # product disappears (33 trailing zeroes in a 32-bit result).
    low = ("89f8 25ff070000", "89f1 81e1ff070000", "4189d0 4181e0ff070000")
    high = ("89f8 c1e80b", "89f1 c1e90b", "4189d0 41c1e80b")
    code = bytearray.fromhex("4531c9")  # accumulate in r9d
    for digits in range(7):
        for i, bit in enumerate((4, 2, 1)):
            code.extend(bytes.fromhex((high if digits & bit else low)[i]))
        code.extend(bytes.fromhex("0fafc1 410fafc0"))
        if digits:
            code.extend(bytes.fromhex("c1e0"))
            shift = 11 * digits.bit_count()
            if staggered:
                shift -= {3: 1, 5: 2}.get(digits, 0)
            code.append(shift)
        code.extend(bytes.fromhex("4101c1"))
    code.extend(bytes.fromhex("4489c8 c3"))
    if staggered:
        # Two double-high terms have 1/2 and 1/4 of their full weight.
        # Their discarded portions still affect the 32-bit result.
        return elf(code), ("x*y*z - ((x&2047U)*(y>>11)*(z>>11) << 21)"
                           " - (3U*(x>>11)*(y&2047U)*(z>>11) << 20)")
    return elf(code), "x*y*z"


def ragged_product_elf():
    # System V x64: the cut in y depends on the digit of x. Two cells
    # share shift 17, so LLVM can group them before multiplying by z.
    def digit(move, begin, end):
        code = bytearray.fromhex(move)
        if begin:
            code.extend(bytes.fromhex("c1e8"))
            code.append(begin)
        if end < 32:
            code.append(0x25)
            code.extend(((1 << (end - begin)) - 1).to_bytes(4, "little"))
        return code

    code = bytearray.fromhex("4531c9")
    for begin, end, cut in ((0, 6, 9), (6, 17, 11), (17, 32, 7)):
        for low, high in ((0, cut), (cut, 32)):
            code.extend(digit("89f8", begin, end))
            code.extend(bytes.fromhex("89c1"))
            code.extend(digit("89f0", low, high))
            code.extend(bytes.fromhex("0fafc1 0fafc2"))
            if begin + low:
                code.extend(bytes.fromhex("c1e0"))
                code.append(begin + low)
            code.extend(bytes.fromhex("4101c1"))
    code.extend(bytes.fromhex("4489c8 c3"))
    return elf(code), "x*y*z"


def clipped_product_elf():
    # System V x64: the first cross product is signed at 16 bits
    # and, unlike the other two, contributes at unit weight.
    low = ("89f8 25ffff0000", "89f1 81e1ffff0000", "4189d0 4181e0ffff0000")
    high = ("89f8 c1e810", "89f1 c1e910", "4189d0 41c1e810")
    full = ("89f8", "89f1", "4189d0")
    code = bytearray.fromhex("4531c9")
    for column in (-1, 0, 1, 2):
        for i in range(3):
            word = low if column < 0 else high if column == i else full
            code.extend(bytes.fromhex(word[i]))
        code.extend(bytes.fromhex("0fafc1 410fafc0"))
        if column == 0:
            code.extend(bytes.fromhex("0fbfc0"))
        elif column > 0:
            code.extend(bytes.fromhex("c1e010"))
        code.extend(bytes.fromhex("4101c1"))
    code.extend(bytes.fromhex("4489c8 c3"))
    return elf(code), "x*y*z - 65535U*(uint32_t)(int16_t)((x>>16)*y*z)"


def sparse_weight_fields_elf():
    rng = random.Random(37137)
    positive = rng.getrandbits(32)
    negative = rng.getrandbits(32) & ~positive
    extra = rng.getrandbits(32) & ~(positive | negative)
    terms = []
    # Two independent partitions hide each surviving coefficient.
    for weight, mask in ((3, positive), (-3, negative), (7, extra)):
        a, b = rng.getrandbits(32), rng.getrandbits(32)
        terms.extend(((13, mask & a), (13, mask & ~a),
                      (weight - 13, mask & b), (weight - 13, mask & ~b)))
    for k in range(5, 21, 2):
        a, b = rng.getrandbits(32), rng.getrandbits(32)
        terms.extend(((k, a), (k, b), (-k, a ^ b), (-2 * k, a & b)))
    rng.shuffle(terms)
    return weighted_mask_elf(terms), (
        f"(3U * (((x ^ y ^ z) & {positive}U) - ((x ^ y ^ z) & {negative}U))"
        f" + 7U * ((x ^ y ^ z) & {extra}U))")


def weighted_mask_elf(terms):
    code = bytearray.fromhex("89f8 31f0 31d0 31d2")
    for weight, mask in terms:
        code += bytes.fromhex("89c1 81e1") + struct.pack("<I", mask)
        code += bytes.fromhex("6bc9") + struct.pack("b", weight)
        code += bytes.fromhex("01ca")
    code += bytes.fromhex("89d0 c3")
    return elf(code)


def frame_elf():
    # Store all three incoming registers. The unused middle store leaves an
    # empty source block; the two surviving homes feed (z|~x)+z+1+(z&~x).
    code = bytes.fromhex(
        "55 4889e5 897dfc 8975f8 8955f4 8b4dfc f7d1 "
        "8b45f4 09c8 0345f4 ffc0 234df4 01c8 5d c3")
    return elf(code)


def weighted_elf():
    # Fifteen overlapping masks form an inclusion-exclusion union over x^y.
    # Keep every AND/add/sub in machine code, then scale the sum and add z.
    code = bytearray.fromhex("89f9 31f1 31c0")
    for subset in range(1, 1 << len(WEIGHTED_MASKS)):
        mask = 0xFFFFFFFF
        for bit, value in enumerate(WEIGHTED_MASKS):
            if subset & (1 << bit):
                mask &= value
        code += bytes.fromhex("4189c8 4181e0") + struct.pack("<I", mask)
        code += bytes.fromhex("4401c0" if subset.bit_count() % 2 else "4429c0")
    code += bytes.fromhex("6bc025 01d0 c3")
    return elf(code)


def bitwise_elf():
    # Independently flipped, disjoint pieces of x^y recombine into one XOR.
    # Encode every piece directly so a fixture compiler cannot simplify it.
    code = bytearray.fromhex("89f9 31f1 31c0")
    for mask, key in zip(VIEW_MASKS, VIEW_KEYS):
        code += bytes.fromhex("4189c8 4181f0") + struct.pack("<I", key)
        code += bytes.fromhex("4181e0") + struct.pack("<I", mask)
        code += bytes.fromhex("4401c0")
    code += bytes.fromhex("6bc025 01d0 c3")
    return elf(code)


def interleaved_elf():
    # Interleave two fifteen-term inclusion-exclusion sums over x^y and x*y.
    # Both words share the positive/negative accumulators and enclosing scale.
    code = bytearray.fromhex("89f9 31f1 0faffe 31c0 4531d2")
    for subset in range(1, 16):
        masks = [0xFFFFFFFF, 0xFFFFFFFF]
        for group, values in enumerate((WEIGHTED_MASKS, PRODUCT_MASKS)):
            for bit, value in enumerate(values):
                if subset & (1 << bit):
                    masks[group] &= value
        code += bytes.fromhex("4189c8 4181e0") + struct.pack("<I", masks[0])
        code += bytes.fromhex("4189f9 4181e1") + struct.pack("<I", masks[1])
        code += bytes.fromhex("4501c8")
        code += bytes.fromhex("4401c0" if subset.bit_count() % 2 else "4501c2")
    code += bytes.fromhex("4429d0 6bc007 01d0 c3")
    return elf(code)


def partitioned_elf(mixed=False):
    # Multiply all four independently partitioned pieces of A=x^y and B=y|z.
    # r8d/r9d retain A/B; r10d/r11d form each product. The three arguments
    # remain intact, and the final word is (x^y)*(y|z)+x+y modulo 2^32.
    code = bytearray.fromhex("4189f8 4131f0 4189f1 4109d1 31c0")
    for invert_a in (False, True):
        for invert_b in (False, True):
            code += bytes.fromhex("4589c2 4589cb")
            code += bytes.fromhex(
                "89d1 f7d1 4121ca" if invert_a else "4121d2")
            code += bytes.fromhex(
                "89f9 f7d1 4121cb" if invert_b else "4121fb")
            code += bytes.fromhex("450fafd3 4401d0")
    if mixed:
        # A scaled cubic residual used to exhaust the search allowance before
        # the enclosing quadratic/linear expression could finish.
        code += bytes.fromhex("69c0b6000000 89f9 0fafce 0fafca 6bc925 01c8")
    code += bytes.fromhex("01f8 01f0 c3")
    return elf(code)


def cubic_elf(degree=3, perturbed=False, missing=False):
    # Eight products of separately partitioned A=x^y, B=y|z and C=x|z.
    # Every original instruction remains in the fixture; no host optimizer
    # can fold the expansion before NeverD sees it. Keep a high-bit remainder.
    code = bytearray.fromhex("4189f8 4131f0 4189f1 4109d1 31c0")
    for invert_a in (False, True):
        for invert_b in (False, True):
            for invert_c in (False, True):
                if missing and not (invert_a or invert_b or invert_c):
                    continue
                code += bytes.fromhex("4589c2 4589cb")
                code += bytes.fromhex(
                    "89d1 f7d1 4121ca" if invert_a else "4121d2")
                code += bytes.fromhex(
                    "89f9 f7d1 4121cb" if invert_b else "4121fb")
                code += bytes.fromhex("450fafd3 89f9 09d1")
                code += bytes.fromhex(
                    "4189f3 41f7d3 4421d9" if invert_c else "21f1")
                code += bytes.fromhex("440fafd1")
                tails = (
                    "4189fb 4121f3",  # r11d = x & y
                    "4189fb 4131d3",  # r11d = x ^ z
                    "4189f3 4131d3",  # r11d = y ^ z
                )
                for index in range(degree - 3):
                    factor = tails[index % len(tails)]
                    code += bytes.fromhex(factor + " 450fafd3")
                if perturbed and not (invert_a or invert_b or invert_c):
                    code += bytes.fromhex("456bd203")  # r10d *= 3
                code += bytes.fromhex("4401d0")
    code += bytes.fromhex(
        "6bc025 89f9 31f1 01c8 89f9 21f1 d1e1 01c8 "
        "89f9 81e100000080 01c8 c3")
    return elf(code)


def residue_elf(degree):
    # r8d = x+y. Keep the product of degree consecutive offsets in original
    # machine instructions. Its valuation is at least v2(degree!), so shifting
    # it by the remaining bits makes the entire product zero modulo 2^32.
    # Keep x+y+z as an independent tail and retain all three ABI inputs.
    code = bytearray.fromhex("448d0437 4489c0")
    for offset in range(1, degree):
        code += bytes.fromhex("418d48") + bytes((offset,))
        code += bytes.fromhex("0fafc1")
    shift = 32 - (degree - degree.bit_count())
    code += bytes.fromhex("c1e0") + bytes((shift,))
    code += bytes.fromhex("01f8 01f0 01d0 c3")
    return elf(code)


def affine_residue_elf(degree, neighbor=False):
    # Original x64: r8d = x+3*y+5*z; each IMUL has a different odd unit.
    # The neighbor repeats the penultimate offset and must remain nonzero.
    units = (0x9E3779B1, 0x85EBCA77, 0xC2B2AE3D, 0x27D4EB2F,
             0x165667B1, 0xD3A2646D, 0xA24BAED5, 0x9FB21C65)
    scale = 1 << (32 - (degree - degree.bit_count()))
    code = bytearray.fromhex("4189f8 448d0c76 4501c8 448d0c92 4501c8 b8")
    code += struct.pack("<I", scale)
    factors = []
    for i, unit in enumerate(units[:degree]):
        offset = i - 1 if neighbor and i == degree - 1 else i
        constant = unit * offset & 0xFFFFFFFF
        code += bytes.fromhex("4169c8") + struct.pack("<I", unit)
        code += bytes.fromhex("81c1") + struct.pack("<I", constant)
        code += bytes.fromhex("0fafc1")
        factors.append(f"({unit}U*(x+3U*y+5U*z)+{constant}U)")
    code += bytes.fromhex("01f8 01f0 01d0 c3")
    expected = "x+y+z"
    if neighbor:
        expected += f"+{scale}U*" + "*".join(factors)
    return elf(code), expected


def prefix_residue_elf(degree, neighbor=False, *, prefix_bits=None,
                       distributed_zeros=False):
    # Independently authored x64 words. Each factor changes its high bits;
    # only the common low-prefix relation justifies removing the product.
    units = (0x9E3779B1, 0x85EBCA77, 0xC2B2AE3D, 0x27D4EB2F,
             0x165667B1, 0xD3A2646D, 0xA24BAED5, 0x9FB21C65)
    bits = prefix_bits or (2 if distributed_zeros else (degree - 1).bit_length())
    assert not distributed_zeros or bits == 2
    zeros = sum(degree >> bit for bit in range(1, bits + 1))
    scale = 1 << (32 - zeros)
    code = bytearray.fromhex("4189f8 448d0c76 4501c8 448d0c92 4501c8 b8")
    code += struct.pack("<I", scale)
    factors = []
    for i, unit in enumerate(units[:degree]):
        offset = min(i, degree - 2) if neighbor else i
        constant = unit * offset & 0xFFFFFFFF
        code += bytes.fromhex("4169c8") + struct.pack("<I", unit)
        code += bytes.fromhex("81c1") + struct.pack("<I", constant)
        # Preserve ABI inputs while building the independent disturbance.
        code += bytes.fromhex("4469cf") + struct.pack("<I", 2 * i + 1)
        if distributed_zeros:
            # r9d=(x*(2*i+1))&~1, r10d=(z+2*i+1)&~1. Each is only
            # known even; their product supplies the complete two-bit prefix.
            code += bytes.fromhex("4183e1fe 4189d2 4181c2")
            code += struct.pack("<I", 2 * i + 1)
            code += bytes.fromhex("4183e2fe 450fafca")
            high = f"(((x*{2*i+1}U)&0xfffffffeU)*((z+{2*i+1}U)&0xfffffffeU))"
        else:
            # r9d=(x*(2*i+1))<<bits, r10d=z<<bits.
            code += bytes.fromhex("41c1e1") + bytes((bits,))
            code += bytes.fromhex("4189d2 41c1e2") + bytes((bits,))
            code += bytes.fromhex("4509d1")
            high = f"(((x*{2*i+1}U)<<{bits})|(z<<{bits}))"
        if neighbor:
            code += bytes.fromhex("4401c9")  # ecx += high
            factor = f"({unit}U*(x+3U*y+5U*z)+{constant}U+{high})"
        else:
            code += bytes.fromhex("4431c9")  # ecx ^= high
            factor = f"(({unit}U*(x+3U*y+5U*z)+{constant}U)^{high})"
        code += bytes.fromhex("0fafc1")
        factors.append(factor)
    code += bytes.fromhex("01f8 01f0 01d0 c3")
    expected = "x+y+z"
    if neighbor:
        expected += f"+{scale}U*" + "*".join(factors)
    return elf(code), expected



def multiple_residual_elf(degree, neighbor=False):
    # Every odd x row retains several independent high-bit disturbances.
    # The lower scale in the neighbor keeps cross terms observable.
    scale = 1 << (32 - (5 if neighbor else 3))
    code = bytearray.fromhex("b8") + struct.pack("<I", scale)
    factors = []
    for i in range(degree):
        code += bytes.fromhex("89f9 81c1") + struct.pack("<I", 2*i)
        code += bytes.fromhex("4189f0 4181c0") + struct.pack("<I", i)
        code += bytes.fromhex("4183e0fc 4431c1 0fafc1")
        factors.append(f"((x+{2*i}U)^((y+{i}U)&0xfffffffcU))")
    code += bytes.fromhex("01f8 01f0 01d0 c3")
    return elf(code), "x+y+z+" + str(scale) + "U*" + "*".join(factors)


def masked_join_elf(degree, *, wrapped=False, low_factors=()):
    rng = random.Random(1971 + degree)
    scale = 1 << (16 if low_factors else 18)
    code = bytearray.fromhex("b8") + struct.pack("<I", scale)
    factors = []
    for i in range(degree):
        axis = i % 2
        at = ((29, 27) if wrapped else (5, 17))[axis]
        masks = [0xb3, 0x6d, 0xd6 ^ (8 if i == degree // 2 else 0)]
        def place(byte):
            return ((byte << at) | (byte >> (32 - at))) & 0xffffffff

        masks = [(rng.getrandbits(32) & ~place(255)) | place(m) for m in masks]
        # ECX = x ^ y, R8D = z + offset, R9D = y + z.
        delta = 3 + 2 * axis
        code += bytes.fromhex("89f9 31f1 81e1") + struct.pack("<I", masks[0])
        code += bytes.fromhex("4189d0 4181c0") + struct.pack("<I", delta)
        code += bytes.fromhex("4181e0") + struct.pack("<I", masks[1])
        code += bytes.fromhex("4189f1 4101d1 4181e1") + struct.pack("<I", masks[2])
        code += bytes.fromhex("4409c1 4409c9" if axis else "4431c1 4431c9")
        code += bytes.fromhex("c1c9") + bytes([(at - 8) % 32])  # field in CH
        code += bytes.fromhex("0fbecd" if i % 3 == 0 else "0fb6cd")
        shift = 6 + axis
        if low_factors:
            shift = 1 + i % 3 if i in low_factors else 8
        weight, offset = (2 * i + 3) << shift, 2 * i + 1
        code += bytes.fromhex("69c9") + struct.pack("<I", weight)
        code += bytes.fromhex("81c1") + struct.pack("<I", offset) + bytes.fromhex("0fafc1")
        op = "|" if axis else "^"
        word = op.join((f"((x^y)&{masks[0]}U)", f"((z+{delta}U)&{masks[1]}U)",
                        f"((y+z)&{masks[2]}U)"))
        field = (f"(((({word})>>{at})|(({word})<<{32-at}))&255U)" if wrapped
                 else f"((({word})>>{at})&255U)")
        if i % 3 == 0:
            field = f"(({field}^128U)-128U)"
        factors.append(f"({offset}U+{weight}U*{field})")
    code += bytes.fromhex("01f8 01f0 01d0 c3")
    return elf(code), f"x+y+z+{scale}U*" + "*".join(factors)


def variable_field_elf(degree, *, repeated_offsets=False, terminal_period=0,
                       raw_rotations=False, composed_rotations=False):
    scale = 3 << 13
    code = bytearray.fromhex("b8") + struct.pack("<I", scale)
    weights = (1 if repeated_offsets else 3, -3, 5, 7, -5)
    factors = []
    for i in range(degree):
        secondary = i % 2
        code += bytes.fromhex("89f1 01d1" if secondary else "89f9")
        word = "(y+z)" if secondary else "x"
        turn = 11 if secondary else 5
        delta = (i // 2 + secondary) % 4
        bits = 16 if delta == 0 or i % 3 == 1 else 8
        signed = i % 3 != 2
        if raw_rotations and i % 4 < 2 and i not in (17, 64):
            # The complete rotated register reaches the multiply. When the
            # observed window crosses bit 31 its wrapped low bits stay live.
            start = 24 if i % 3 else turn
            left = i % 2 == 0
            remaining = start
            if composed_rotations:
                # The intermediate lanes move in both directions. Their
                # combined rightward distance must still equal start.
                first, second = 1 + 7 * i % 31, 1 + 11 * i % 31
                code += bytes.fromhex("c1c1") + bytes([first])
                code += bytes.fromhex("c1c9") + bytes([second])
                remaining = (start + first - second) % 32
            code += bytes.fromhex("c1c1" if left else "c1c9")
            code += bytes([(-remaining if left else remaining) % 32])
            field = f"(({word}>>{start})|({word}<<{32-start}))"
            signed = False
        elif terminal_period and i % terminal_period:
            # A logical or arithmetic shift reads the same top byte until a
            # coefficient leaves the sign padding observable.
            code += bytes.fromhex("c1f9" if signed else "c1e9") + bytes([24])
            field = f"({word}>>24)"
            bits = 8
        else:
            code += bytes.fromhex("c1c9") + bytes([turn])
            code += bytes.fromhex({(16, True): "0fbfc9", (16, False): "0fb7c9",
                                   (8, True): "0fbec9", (8, False): "0fb6c9"}[bits, signed])
            field = f"((({word}>>{turn})|({word}<<{32-turn}))&{(1<<bits)-1}U)"
        if signed:
            sign = 1 << (bits - 1)
            field = f"(({field}^{sign}U)-{sign}U)"
        # The two low-weight factors keep sign and upper bits observable.
        shift = {17: 2, 64: 3}.get(i, 10 + delta)
        weight = weights[i % len(weights)] << shift
        if repeated_offsets:
            # A unit weight becomes a pair of shifts with different counts.
            # LLVM can pack a small positive offset into the remaining zeros.
            offset = 6 if i == 4 else (1, -3, 5, 9, -7)[i % 5]
        else:
            offset = -(2 * i + 3)
        code += bytes.fromhex("69c9") + struct.pack("<i", weight)
        code += bytes.fromhex("81c1") + struct.pack("<i", offset) + bytes.fromhex("0fafc1")
        factors.append(f"({offset & 0xffffffff}U+{weight & 0xffffffff}U*{field})")
    code += bytes.fromhex("01f8 01f0 01d0 c3")
    return elf(code), f"x+y+z+{scale}U*" + "*".join(factors)


def distributed_field_elf(degree, *, joined_offsets=False, masked_offsets=False, field_masks=False,
                          scaled_fields=False, result_masks=False, carry_masks=False,
                          sparse_masks=False, paired_fields=False, group_log=1):
    carry_masks = carry_masks or sparse_masks
    output_mask = result_masks or carry_masks
    scaled = scaled_fields or output_mask
    # Each factor reads independently signed bytes of x and y+z. The low
    # weight in one row preserves cross terms with the rest of the product.
    scale = 3 << (9 if paired_fields else 16)
    code = bytearray.fromhex("b8") + struct.pack("<I", scale)
    factors = []
    shift = 12 - group_log if paired_fields else 8
    for index in range(degree):
        # Repeated rows retain the observable square of a weighted byte sum.
        i = index % 19 if paired_fields else index
        left_weight = (3, 5, -7, 9)[i % 4] << (2 if i == 29 else shift)
        right_weight = (-3, 7, 5, -9, 11)[i % 5] << shift
        offset = 6 if i == 17 and not paired_fields else (-9, 3, 5, 7, -3)[i % 5]
        left = 8 * (i % 4)
        right = 8 * ((i // 3) % 4)
        code += bytes.fromhex("89f9 c1c9") + bytes([left])
        code += bytes.fromhex("0fbec9 69c9") + struct.pack("<i", left_weight)
        code += bytes.fromhex("448d0416 41c1c8") + bytes([right])
        code += bytes.fromhex("450fbec0 4569c0") + struct.pack("<i", right_weight)
        invert = False
        delta_mask = None
        if field_masks or scaled:
            delta_mask = (0xff00 if i % 5 else 0) | ((1 << 24) if i % 2 else 0x400005)
            if i == degree // 3:
                delta_mask ^= 0x5a00
            offset = abs(offset) | (0xff00 if (i // 4) % 2 else 0)
            operator, opcode = (("+", "81c1"), ("|", "81c9"), ("^", "81f1"),
                                ("&", "f7d181e1"))[i % 4]
            invert = operator == "&"
        elif masked_offsets:
            high = 0xff00 if (i // 3) % 2 else 0
            if i == degree // 3:
                high = 0x5500
            offset = abs(offset) | high | ((1 << 23) if i % 4 == 0 else 0)
            operator, opcode = (("&", "f7d181e1"), ("^", "81f1"), ("|", "81c9"))[i % 3]
            invert = operator == "&"
        elif joined_offsets:
            offset = abs(offset) | ((1 << 23) if i % 3 == 0 else 0)
            if i == degree // 3:
                offset |= 1 << 8
            operator, opcode = ("|", "81c9") if i % 2 == 0 else ("^", "81f1")
        else:
            operator, opcode = "+", "81c1"
        code += bytes.fromhex("4401c1")
        if carry_masks:
            trailing = 1 + i % 3
            inputs = 0xff ^ (1 << (8 - trailing + (i // 3) % trailing))
            if i % 7 == 0:
                inputs &= 0xff ^ ((1 << (8 - trailing)) - 1)
            if i == degree // 3:
                inputs ^= 1 << (7 - trailing)
            if sparse_masks:
                visible = 0xff >> trailing
                stripe = visible & (0x55 if i % 2 else 0xaa)
                mode = (i // 3) % 7
                if mode < 2:
                    inputs = stripe
                elif mode == 2:
                    inputs = visible & ~7
            delta_mask = (inputs << 8) | 0x400005
        if delta_mask is not None:
            code += bytes.fromhex("81e1") + struct.pack("<I", delta_mask)
        if scaled:
            field_scale = (3, -5, 6, 17, -31)[(i // 3) % 5]
            if carry_masks:
                field_scale = (field_scale | 1) << trailing
                if sparse_masks and mode < 2:
                    field_scale = (256 if mode else -256) + (1 << trailing)
            code += bytes.fromhex("69c9") + struct.pack("<i", field_scale)
        if output_mask:
            result_mask = (0 if i % 7 == 0 else 0xff00) | 0x800003
            if i == degree // 3:
                result_mask ^= 0x3900
            if carry_masks:
                outputs = 0xff ^ (1 << ((i // 5) % trailing))
                if i % 11 == 0:
                    outputs &= (1 << trailing) - 1
                if i == degree // 3:
                    outputs ^= 1 << trailing
                if sparse_masks:
                    if mode < 2:
                        outputs = (visible ^ stripe) << trailing
                        if i == 1:
                            outputs |= (stripe & -stripe) << trailing
                    elif mode == 2:
                        outputs = (8 << trailing) - 1
                    elif mode in (3, 4):
                        outputs = stripe << trailing
                        invert = mode == 4
                        operator, opcode = ("&", "f7d181e1") if invert else ("|", "81c9")
                        high = 0xff ^ outputs if invert else outputs
                        offset = (offset & ~0xff00) | (high << 8)
                result_mask = (outputs << 8) | 0x800003
            code += bytes.fromhex("81e1") + struct.pack("<I", result_mask)
        code += bytes.fromhex(opcode) + struct.pack("<i", offset)
        code += bytes.fromhex("0fafc1")
        x_field = f"((((x>>{left})&255U)^128U)-128U)"
        y_field = f"(((((y+z)>>{right})&255U)^128U)-128U)"
        fields = f"({left_weight & 0xffffffff}U*{x_field}+{right_weight & 0xffffffff}U*{y_field})"
        if delta_mask is not None:
            fields = f"({delta_mask}U&{fields})"
        if scaled:
            fields = f"({field_scale & 0xffffffff}U*{fields})"
        if output_mask:
            fields = f"({result_mask}U&{fields})"
        if invert:
            fields = "~" + fields
        factors.append(f"({offset & 0xffffffff}U{operator}{fields})")
    code += bytes.fromhex("01f8 01f0 01d0 c3")
    return elf(code), f"x+y+z+{scale}U*" + "*".join(factors)


def carry_product_elf(degree, product=True, needed=7, high_bits=None, additive=False,
                      *, interleaved=False, complemented=False, neighbor=False,
                      factor_mask=None, factor_order=None):
    # Retain the requested low bits, including observable residual cross terms.
    high_bits = high_bits or (3 if product else 2)
    mask = (0xffffffff << (high_bits - int(product))) & 0xffffffff
    scale = 3 << (32 - needed)
    code = bytearray.fromhex("b8") + struct.pack("<I", scale)
    factors = [None] * degree
    order = list(range(degree)) if factor_order is None else factor_order
    if interleaved:
        order = order[::2] + order[1::2]
    for i in order:
        code += bytes.fromhex("89f9")
        if complemented:
            code += bytes.fromhex("83f101")
        offset = 2*i + int(neighbor and i == 0)
        code += bytes.fromhex("81c1") + struct.pack("<I", offset)
        code += bytes.fromhex("4189f0 4181c0") + struct.pack("<I", i)
        if product:
            code += bytes.fromhex("4183e0fe 4189d1 4181c1") + struct.pack("<I", 2*i)
            code += bytes.fromhex("4183e1") + bytes([mask & 0xff])
            code += bytes.fromhex("450fafc1")
            high = f"(((y+{i}U)&0xfffffffeU)*((z+{2*i}U)&{mask}U))"
        else:
            code += bytes.fromhex("4183e0") + bytes([mask & 0xff])
            high = f"((y+{i}U)&{mask}U)"
        code += bytes.fromhex("4401c1" if additive else "4431c1")
        if factor_mask is not None:
            code += bytes.fromhex("81e1") + struct.pack("<I", factor_mask)
        code += bytes.fromhex("0fafc1")
        # Keep the independent C oracle in natural order even when the
        # original machine instructions construct the factors differently.
        base = "(x^1U)" if complemented else "x"
        factors[i] = f"(({base}+{offset}U){'+' if additive else '^'}{high})"
        if factor_mask is not None:
            factors[i] = f"({factors[i]}&{factor_mask}U)"
    code += bytes.fromhex("01f8 01f0 01d0 c3")
    return elf(code), f"x+y+z+{scale}U*" + "*".join(factors)


def high_perturbation_elf(degree, low_factors=(), shift_base=16, affine_depth=0,
                          observed=32, dynamic_masks=False, spliced_words=False,
                          rotated_bytes=False, shifted_bytes=False, funnel_bytes=False,
                          staggered_bytes=False, signed_bytes=False, joined_prefix=False,
                          masked_window=False, blended_fields=False, overlapping_fields=False):
    blended_fields = blended_fields or overlapping_fields
    signed_bytes = signed_bytes or joined_prefix or masked_window
    scale = 1 << (32 - observed)
    code = bytearray.fromhex("b8") + struct.pack("<I", scale)
    factors = []
    for i in range(degree):
        # The shift controls which cross terms between the three words survive.
        op, value = (("31f1", "(x^y)"), ("09d1", "(x|z)"),
                     ("21f1", "(x&y)"))[i % 3]
        shift = i % 4 if i in low_factors else shift_base + i % 3
        coefficient = ((2 * i + 1) << shift) & 0xffffffff
        offset = 2 * i + 1
        code += bytes.fromhex("89f9" + op)
        if (rotated_bytes or shifted_bytes or funnel_bytes or staggered_bytes
                or signed_bytes or blended_fields):
            # Choose the source of CH, including a window wrapping past bit 31.
            source_bit = (0, 5, 29)[i % 3]
            distance = 1 + (i // 3) % 7 if shifted_bytes or funnel_bytes else 0
            if staggered_bytes:
                distance = 2 + (i // 3) % 5
            if signed_bytes:
                distance = 19 if i == degree // 2 else 1 + i % 11
            left_shift = i % 3 == 0 and not signed_bytes
            # The moving field reaches CH after a second rotation.
            field_at = 2 + (5 * i) % 12 if masked_window or blended_fields else 8
            if overlapping_fields:
                field_at = (5, 11, 19)[i % 3]
            start = field_at - distance if left_shift else field_at + distance
            left = (start - source_bit) % 32
            if left:
                if i % 2:
                    code += bytes.fromhex("c1c1") + bytes([left])  # rol ecx, imm8
                else:
                    code += bytes.fromhex("c1c9") + bytes([32 - left])  # ror ecx, imm8
                value = f"(({value}<<{left})|({value}>>{32-left}))"
            if blended_fields:
                # Select the rotated byte from two independently masked words.
                # A hole below the byte stops carries, except at one boundary.
                field = 255 << field_at
                live = ((0x9e3779b9 * (i + 1)) | field) & 0xffffffff
                other = (0x85ebca6b * (i + 3)) & ~field & 0xffffffff
                join, symbol = (("4409c1", "|"), ("4431c1", "^"), ("4401c1", "+"))[i % 3]
                if i % 3 == 2:
                    stop = (i // 3) % field_at
                    propagate = (1 << field_at) - (1 << stop)
                    other = (other & ~propagate) | (~live & propagate)
                    live &= ~(1 << stop)
                    other &= ~(1 << stop)
                if i == degree // 2:
                    join, symbol = "4401c1", "+"
                    live |= 1 << (field_at - 1)
                    other |= 1 << (field_at - 1)
                neighbor_offset = offset
                if overlapping_fields:
                    # Both inputs contribute inside CH. Changing bits outside
                    # the byte preserves it except for an incoming carry.
                    live = (live & ~field) | (0xb3 << field_at)
                    other = (other & ~field) | (0x6d << field_at)
                    neighbor_offset = 1 + 2 * (i % 3)
                code += bytes.fromhex("81e1") + struct.pack("<I", live)
                code += bytes.fromhex("4189d0 4181c0") + struct.pack("<I", neighbor_offset)
                code += bytes.fromhex("4181e0") + struct.pack("<I", other) + bytes.fromhex(join)
                value = f"(({value}&{live}U){symbol}((z+{neighbor_offset}U)&{other}U))"
                by = (field_at - 8) % 32
                if by:
                    code += bytes.fromhex("c1c9") + bytes([by])
                    value = f"(({value}>>{by})|({value}<<{32-by}))"
            elif signed_bytes:
                # The neighbor leaves the observed window clear. The masked
                # case also preserves unrelated low bits that may carry in an ADD.
                cut = (field_at + 8 + (i // 3) % (24 - field_at) if masked_window
                       else 16 + (i // 3) % 9)
                mask = (((0x9e3779b9 * (i + 1)) | 1) << cut) & 0xffffffff
                masked = masked_window or i % 2 == 1
                if masked_window:
                    mask |= ((offset * 0x9e3779b9) & ((1 << field_at) - 1)) | 1
                literal = mask if masked else (3 + 2 * (i % 5)) << cut
                code += bytes.fromhex("4189d0 4181c0") + struct.pack("<I", offset)
                code += bytes.fromhex("4181e0" if masked else "4569c0") + struct.pack("<I", literal)
                other = f"((z+{offset}U){'&' if masked else '*'}{literal}U)"
                arithmetic = i % 4 != 1
                code += bytes.fromhex("c1f9" if arithmetic else "c1e9") + bytes([distance])
                moved = f"({value}>>{distance})"
                if arithmetic:
                    moved = f"({moved}|((0U-({value}>>31))<<{32-distance}))"
                join, symbol = (("4409c1", "|"), ("4431c1", "^"), ("4401c1", "+"))[(i // 3) % 3]
                if masked_window:
                    # Only the addition at the boundary can carry into CH.
                    join, symbol = (("4409c1", "|"), ("4431c1", "^"))[i % 2]
                    if i == degree // 3:
                        join, symbol = "4401c1", "+"
                code += bytes.fromhex(join)
                value = f"({moved}{symbol}{other})"
                if masked_window:
                    if i % 3 == 1:
                        low_mask = (1 << field_at) - 1
                        code += bytes.fromhex("4189f0 4181e0") + struct.pack("<I", low_mask)
                        code += bytes.fromhex(join)
                        value = f"({value}{symbol}(y&{low_mask}U))"
                    by = (field_at - 8) % 32  # rotate the observed byte into CH
                    if by:
                        code += bytes.fromhex("c1c9") + bytes([by])
                        value = f"(({value}>>{by})|({value}<<{32-by}))"
                if joined_prefix:
                    # A second independent word starts above CH. At one
                    # boundary its low bit contributes to the selected byte.
                    extra_cut = 14 if i == degree // 3 else 16 + i % 13
                    code += bytes.fromhex("4189f0 41c1e0") + bytes([extra_cut])
                    code += bytes.fromhex(join)
                    value = f"({value}{symbol}(y<<{extra_cut}))"
            elif funnel_bytes or staggered_bytes:
                # A different register supplies the other half of the funnel.
                # CH lies entirely within ECX's shifted bits.
                join, symbol = (("4409c1", "|"), ("4431c1", "^"), ("4401c1", "+"))[(i // 3) % 3]
                other_shift = 32 - distance
                if staggered_bytes:
                    # An overlapping ADD can carry into CH. Use a gap for
                    # that upper-lane read and exercise overlap with OR/XOR.
                    other_shift += 1 if symbol == "+" or (i // 3) % 2 else -1
                code += bytes.fromhex("4189d0 4181c0") + struct.pack("<I", offset)
                code += bytes.fromhex("41c1e8" if left_shift else "41c1e0") + bytes([other_shift])
                code += bytes.fromhex("c1e1" if left_shift else "c1e9") + bytes([distance])
                code += bytes.fromhex(join)
                other = f"((z+{offset}U){'>>' if left_shift else '<<'}{other_shift})"
                value = f"(({value}{'<<' if left_shift else '>>'}{distance}){symbol}{other})"
            elif shifted_bytes:
                opcode = ("c1e1", "c1e9", "c1f9")[i % 3]  # shl, shr, sar ecx
                code += bytes.fromhex(opcode) + bytes([distance])
                # CH is wholly in the copied interval, also for SAR.
                value = f"({value}{'<<' if left_shift else '>>'}{distance})"
            value = f"({value}>>8&255U)"
            if i % 4 < 2:
                code += bytes.fromhex("0fbecd")  # movsx ecx, ch
                value = f"(({value}^128U)-128U)"
            else:
                code += bytes.fromhex("0fb6cd")  # movzx ecx, ch
        elif spliced_words:
            # Keep CX and vary the high half of ECX three ways. Some high
            # halves depend on the third argument at runtime.
            if i % 4 == 0:
                code += bytes.fromhex("0fbfc9")  # movsx ecx, cx
                value = f"((({value}&65535U)^32768U)-32768U)"
            elif i % 4 == 1:
                code += bytes.fromhex("0fb7c9")  # movzx ecx, cx
                value = f"({value}&65535U)"
            else:
                code += bytes.fromhex("4189d0 4181c0") + struct.pack("<I", offset)
                code += bytes.fromhex("664189c8 4489c1")  # r8w = cx; ecx = r8d
                value = f"(((z+{offset}U)&0xffff0000U)|({value}&65535U))"
        elif observed < 32:
            # The mask changes only bits discarded by the outer scale and
            # this factor's coefficient. Keep the full operation in C.
            low = (1 << (observed - shift)) - 1
            high = (0x9e3779b9 * (i + 1)) & ~low & 0xffffffff
            if dynamic_masks:
                # r8d = (z + 2*i + 1) & high. Its low bits vanish even
                # though the high bits depend on a third runtime input.
                code += bytes.fromhex("4189d0 4181c0") + struct.pack("<I", 2 * i + 1)
                code += bytes.fromhex("4181e0") + struct.pack("<I", high)
                hidden = f"((z+{2 * i + 1}U)&{high}U)"
                operation, symbol = (("41f7d0 4421c1", "&~"), ("4409c1", "|"),
                                     ("4431c1", "^"))[i % 3]
                code += bytes.fromhex(operation)
                value = f"({value}{symbol}{hidden})"
            else:
                opcode, symbol, mask = (("81e1", "&", low | high),
                                        ("81c9", "|", high),
                                        ("81f1", "^", high))[i % 3]
                code += bytes.fromhex(opcode) + struct.pack("<I", mask)
                value = f"({value}{symbol}{mask}U)"
        for layer in range(affine_depth):
            inner_weight = (-3 if layer % 2 else 5) & 0xffffffff
            inner_offset = 3 + i + layer
            code += bytes.fromhex("69c9") + struct.pack("<I", inner_weight)
            code += bytes.fromhex("81c1") + struct.pack("<I", inner_offset)
            value = f"({inner_offset}U+{inner_weight}U*{value})"
        code += bytes.fromhex("69c9") + struct.pack("<I", coefficient)
        code += bytes.fromhex("81c1") + struct.pack("<I", offset)
        code += bytes.fromhex("0fafc1")
        factors.append(f"({offset}U+{coefficient}U*{value})")
    code += bytes.fromhex("01f8 01f0 01d0 c3")
    return elf(code), "x+y+z+" + (f"{scale}U*" if scale != 1 else "") + "*".join(factors)


def residue_power_elf(degree, observed, perturb=0, residual=False):
    # Original x64 instructions keep z independent of the repeated x group.
    # The scalar C oracle multiplies every original factor at complete width.
    split = (observed + 2) // 3
    scale = 3 << (32 - observed)
    code = bytearray.fromhex("b8") + struct.pack("<I", scale)
    code += bytes.fromhex("89f1 c1e1") + bytes([split])
    factors = []
    for i in range(degree):
        offset = (i << split) + (perturb if i == 0 else 0)
        code += bytes.fromhex("4189f8 4181c0") + struct.pack("<I", offset)
        code += bytes.fromhex("4131c8 410fafc0")
        factors.append(f"((x+{offset}U)^(y<<{split}))")
    code += bytes.fromhex("0fafc2")
    if residual:
        code += bytes.fromhex("4189d0 4183c003 410fafc0")
        factors.append("(z+3U)")
    code += bytes.fromhex("01f8 01f0 01d0 c3")
    return elf(code), f"x+y+z+{scale}U*z*" + "*".join(factors)


def elf(code):
    ident = b"\x7fELF\x02\x01\x01" + bytes(9)
    header = struct.pack("<16sHHIQQQIHHHHHH", ident, 2, 62, 1, ENTRY,
                         64, 0, 0, 64, 56, 1, 64, 0, 0)
    segment = struct.pack("<IIQQQQQQ", 1, 5, 0, 0x400000, 0x400000,
                          120 + len(code), 120 + len(code), 4096)
    return header + segment + code


def ok(reply):
    assert reply["status"] == "ok", reply
    return reply["payload"]


def source(client, representation, symbolic):
    return ok(client.call("decompile", {
        "address": hex(ENTRY), "representation": representation, "limit": 2048,
        "source_options": {"symbolic": True} if symbolic else {},
    }, timeout=DECOMPILE_TIMEOUT_SECONDS))["text"]


def function_name(text):
    # The worker recognizes the ELF entry as start; CLI's --no-debug mode may
    # retain its address-derived name. Both must identify this exact function.
    match = re.search(r"^\s*u?int(?:32|64)_t\s+(start|sub_400078)\s*\(", text, re.M)
    assert match, text
    return match.group(1)


HARNESS = r"""
#include <stdint.h>
int main(void) {
  static const uint32_t edges[] = {
    0, 1, 15, 16, 127, 128, 255, 256, 0x7fffffffU, 0x80000000U, 0xffffffffU
  };
  for (unsigned i = 0; i < sizeof(edges) / sizeof(*edges); ++i)
    for (unsigned j = 0; j < sizeof(edges) / sizeof(*edges); ++j)
      for (unsigned k = 0; k < sizeof(edges) / sizeof(*edges); ++k) {
        uint32_t x = edges[i], y = edges[j], z = edges[k];
        uint32_t want = EXPECTED_RESULT;
        if ((uint32_t)neverd_synthesis_subject(x, y, z) != want)
          return 1;
      }
  uint32_t state = 0x12345678U;
  for (unsigned i = 0; i < 4096; ++i) {
    uint32_t x = (state = 1664525U*state + 1013904223U);
    uint32_t y = (state = 1664525U*state + 1013904223U);
    uint32_t z = (state = 1664525U*state + 1013904223U);
    if ((uint32_t)neverd_synthesis_subject(x, y, z) != EXPECTED_RESULT)
      return 2;
  }
  return 0;
}
"""


def execute_source(root, name, text, compiler, expected):
    path = root / (name + ".c")
    alias = f"\n#define neverd_synthesis_subject {function_name(text)}\n"
    harness = HARNESS.replace("EXPECTED_RESULT", expected)
    path.write_text("#include <stdint.h>\n" + text + alias + harness,
                    encoding="utf-8")
    for level in ("-O0", "-O2"):
        binary = root / (name + level + ".exe")
        subprocess.run([compiler, "-std=c11", level, "-Werror=return-type",
                        "-Werror=implicit-function-declaration", str(path),
                        "-o", str(binary)], check=True, capture_output=True,
                       text=True, timeout=60)
        subprocess.run([str(binary)], check=True, timeout=30)


def source_operations(text):
    # C splices continuation lines before preprocessing. A compiler fallback
    # macro can contain shifts or masks even when no emitted function uses it.
    code = re.sub(r"\\\r?\n", "", text)
    code = re.sub(r"/\*.*?\*/|//[^\n]*", "", code, flags=re.S)
    return re.sub(r"^[ \t]*#[^\n]*", "", code, flags=re.M)


def run_fixture(worker, cli, compiler, kind, image, expected):
    def enhanced_shape(text, llvm):
        code = source_operations(text)
        if kind in ("affine-residue-neighbor", "prefix-residue-neighbor"):
            assert ">>" in code, text
        elif kind == "coarse-residue-neighbor":
            # A nonzero frontier can become a predicate or a lookup. Execute
            # its original product oracle; allow the lookup's literal scale.
            assert code.count("*") <= 1 and "<<" not in code, text
        elif kind.startswith("multiple-residual-"):
            if not kind.endswith("neighbor"):
                assert code.count("*") <= 3, text
        elif kind == "carry-product-isolated-column-64":
            assert code.count("*") <= 3 and code.count("^") <= 1, text
        elif kind.startswith("carry-product-partial-"):
            # Partial blocks keep complete unpaired words. Their original
            # degree-N product has two multiplications per factor; require
            # less than half that chain, then execute its full-word oracle.
            assert code.count("*") < int(kind.rsplit("-", 1)[1]), text
        elif kind.startswith("carry-product-"):
            # Keep the proved bit selectors, including higher-bit shifts,
            # while eliminating the original long multiplication chain.
            # A highest-bit coefficient absorbs a selector's mask, leaving
            # an exact complement that may be printed as XOR with -1.
            without_complements = re.sub(r"\^\s*-1\b", "", code)
            assert code.count("*") <= 3 and "^" not in without_complements, text
        elif kind.startswith("carry-cofactor-"):
            assert code.count("*") <= 3 and code.count("^") <= 2, text
        elif kind == "distributed-residue-neighbor":
            # The original-product execution oracle checks the retained
            # nonzero residual without prescribing a particular spelling.
            pass
        elif kind == "partial-field-product-611":
            # Three rows have an extra copy beyond their complete blocks of
            # 32. The execution oracle observes their signed byte fields.
            assert code.count("*") <= (36 if llvm else 60), text
        elif kind == "quartic-field-product-383":
            assert code.count("*") <= (24 if llvm else 32), text
            if llvm:
                # Real field placements need shifts. Constant projection masks
                # must not add another shift for every use of a narrow value.
                assert code.count("<<") <= 48, text
        elif kind == "paired-field-product-268":
            # The square leaves a real high bit. Retain it and the two odd copies.
            assert code.count("*") <= (14 if llvm else 10), text
        elif kind == "sparse-mask-product-389":
            # The LLVM optimizer can move the common external scale into
            # one affine factor. Require both views to recover the product.
            assert code.count("*") <= (12 if llvm else 16), text
        elif kind == "carry-mask-product-313":
            assert code.count("*") <= (48 if llvm else 16), text
        elif kind == "result-mask-product-257":
            assert code.count("*") <= (10 if llvm else 11), text
        elif kind == "scaled-field-product-223":
            assert code.count("*") <= (15 if llvm else 15), text
        elif kind == "gated-field-product-197":
            assert code.count("*") <= (13 if llvm else 14), text
        elif kind == "masked-field-product-113":
            assert code.count("*") <= (9 if llvm else 12), text
        elif kind == "joined-field-product-97":
            assert code.count("*") <= (13 if llvm else 14), text
        elif kind == "distributed-field-product-73":
            assert code.count("*") <= (13 if llvm else 11), text
        elif kind == "funnel-perturbation-composed-product-283":
            assert code.count("*") <= (19 if llvm else 21), text
        elif kind == "funnel-perturbation-rotated-product-239":
            assert code.count("*") <= (7 if llvm else 12), text
        elif kind == "funnel-perturbation-terminal-product-173":
            assert code.count("*") <= 12, text
        elif kind == "funnel-perturbation-terminal-field-173":
            assert code.count("*") <= 8, text
        elif kind.startswith("funnel-perturbation-variable-field-"):
            assert code.count("*") <= 12, text
        elif kind.startswith("funnel-perturbation-mixed-valuation-"):
            limit = 5 if kind.endswith("-73") else 9
            assert code.count("*") <= limit + (2 if llvm else 0), text
        elif kind in ("funnel-perturbation-masked-join-89", "funnel-perturbation-masked-wrap-103"):
            assert code.count("*") <= 6, text
        elif kind.startswith(("funnel-perturbation-masked-", "funnel-perturbation-overlap-")):
            # The few surviving factors may include a live carry and shifts
            # printed as literal products. Bound the actual emitted expression.
            assert code.count("*") <= 14, text
        elif kind == "funnel-perturbation-joined-137":
            # Five distinct affine factors need five coefficient products and
            # four joins. High C can spell the bit-window shifts as 2^k * x.
            literals = re.findall(r"\b(0[xX][0-9a-fA-F]+|[0-9]+)[uUlL]*\s*\*", code)
            shifts = sum(int(lit, 0).bit_count() == 1 for lit in literals)
            assert code.count("*") - shifts <= 9 and code.count("*") <= 14, text
        elif kind.startswith(("truncated-perturbation-", "affine-perturbation-", "view-perturbation-", "dynamic-perturbation-", "spliced-perturbation-", "rotated-perturbation-", "shifted-perturbation-", "funnel-perturbation-")):
            assert code.count("*") <= 12, text
        elif kind.startswith(("power-group-", "high-perturbation-", "mixed-perturbation-")):
            assert code.count("*") < int(kind.rsplit("-", 1)[1]) // 2, text
        elif kind.startswith("residue-"):
            assert "*" not in code and "<<" not in code, text
        elif kind == "clipped-product":
            assert code.count("*") <= 5 and ">>" in code, text
        elif kind == "staggered-product":
            assert code.count("*") <= 7 and ">>" in code, text
        elif kind in ("sliced-product", "ragged-product"):
            assert code.count("*") == 2 and "&" not in code and ">>" not in code, text
        elif kind == "sparse-weight-fields":
            assert code.count("*") <= 2 and code.count("&") <= 2, text
        elif kind == "signed-weight-fields":
            assert "*" not in code and code.count("&") <= 1, text
        elif kind in ("balanced-fields", "redistributed-fields", "mixed-weight-fields"):
            assert code.count("&") <= 1 and code.count("^") <= 2, text
        elif kind == "masked":
            assert code.count("^") <= 2, text
        elif kind == "frame":
            assert all(op not in code for op in ("|", "^", "&")), text
        elif kind == "weighted":
            assert code.count("&") <= 1 and code.count("^") <= 1, text
        elif kind == "bitwise":
            assert "&" not in code and code.count("^") <= 2, text
        elif kind == "interleaved":
            assert code.count("&") <= 2 and code.count("^") <= 1, text
        elif kind in ("partitioned", "mixed"):
            assert "&" not in code and code.count("^") <= 1, text
        elif kind == "cubic":
            assert code.count("&") <= 1 and code.count("^") <= 1, text
        elif kind in ("quartic", "sextic"):
            assert code.count("&") <= 2, text
            assert code.count("^") <= (1 if kind == "quartic" else 3), text
        elif kind == "missing-cubic":
            # Retain the missing corner's exact residual, while collapsing
            # the seven separately partitioned products. LLVM-to-C spells a
            # word complement as XOR -1; count it separately from binary XOR.
            complements = len(re.findall(r"\^\s*-1\b", code))
            assert code.count("&") <= 8, text
            assert code.count("^") - complements <= 3, text
        elif kind in ("missing-degree12", "missing-degree24", "missing-degree48",
                      "missing-degree96"):
            complements = len(re.findall(r"\^\s*-1\b", code))
            limit = int(kind.removeprefix("missing-degree"))
            assert code.count("&") <= limit, text
            assert code.count("^") - complements <= limit, text
        elif kind in ("perturbed-quartic", "perturbed-sextic",
                      "missing-quartic", "missing-sextic"):
            # Keep the changed original product, but eliminate the remaining
            # complemented partitions. The sextic tail adds two XOR factors.
            assert code.count("&") <= 5 and "~" not in code, text
            assert code.count("^") <= (
                3 if kind.endswith("quartic") else 5), text
        else:
            assert ">>" not in code, text

    with tempfile.TemporaryDirectory(prefix="neverd-source-synthesis-") as directory:
        root = Path(directory)
        fixture = root / (kind + ".elf")
        fixture.write_bytes(image)
        outputs = {}
        with Client(worker) as client:
            ok(client.call("open", {"path": str(fixture), "read_only": True}))
            for representation in ("source", "llvmc"):
                ordinary = source(client, representation, False)
                enhanced = source(client, representation, True)
                function_name(enhanced)
                enhanced_shape(enhanced, representation == "llvmc")
                if representation == "source":
                    code = source_operations(ordinary)
                    if kind.startswith(("residue-", "multiple-residual-", "carry-product-", "carry-cofactor-", "power-group-", "high-perturbation-", "mixed-perturbation-", "truncated-perturbation-", "affine-perturbation-", "view-perturbation-", "dynamic-perturbation-", "spliced-perturbation-", "rotated-perturbation-", "shifted-perturbation-", "funnel-perturbation-")) or kind in ("affine-residue-neighbor", "prefix-residue-neighbor", "coarse-residue-neighbor", "distributed-residue-neighbor", "carry-mask-product-313", "sparse-mask-product-389"):
                        assert "*" in code, ordinary
                    elif kind in ("balanced-fields", "redistributed-fields",
                                  "mixed-weight-fields", "signed-weight-fields",
                                  "sparse-weight-fields"):
                        assert code.count("&") >= 3, ordinary
                    elif kind == "clipped-product":
                        assert code.count("*") > 5, ordinary
                    elif kind == "staggered-product":
                        assert code.count("*") > 7, ordinary
                    elif kind in ("sliced-product", "ragged-product"):
                        assert code.count("*") > 2, ordinary
                    elif kind == "masked":
                        assert code.count("^") >= 3, ordinary
                    elif kind == "frame":
                        assert "|" in code, ordinary
                    elif kind in ("weighted", "bitwise", "interleaved"):
                        assert code.count("&") >= 7, ordinary
                    elif kind in ("partitioned", "mixed", "cubic", "quartic",
                                  "sextic", "perturbed-quartic",
                                  "perturbed-sextic", "missing-quartic",
                                  "missing-sextic", "missing-cubic",
                                  "missing-degree12", "missing-degree24",
                                  "missing-degree48", "missing-degree96"):
                        assert code.count("&") >= 4, ordinary
                    else:
                        assert ">>" in code, ordinary
                    if kind not in ("distributed-residue-neighbor", "multiple-residual-neighbor"):
                        assert enhanced != ordinary
                # Turning the menu off restores its independent ordinary page.
                assert source(client, representation, False) == ordinary
                assert source(client, representation, True) == enhanced
                outputs["worker-" + representation] = enhanced

        if cli:
            for llvm in (False, True):
                for single in (False, True):
                    name = f"cli-{llvm}-{single}"
                    output = root / (name + ".c")
                    args = [cli, "decompile", "--no-debug", "--symbolic-simplify"]
                    if llvm:
                        args.append("--llvm")
                    if single:
                        args.append("--func=" + hex(ENTRY))
                    subprocess.run(args + ["-o", str(output), str(fixture)],
                                   check=True, capture_output=True, text=True,
                                   timeout=DECOMPILE_TIMEOUT_SECONDS)
                    text = output.read_text(encoding="utf-8")
                    enhanced_shape(text, llvm)
                    outputs[name] = text

        if compiler:
            for name, text in outputs.items():
                execute_source(root, name, text, compiler, expected)
            print(f"{kind}: {len(outputs)} source outputs executed at O0/O2; "
                  "1,331 boundary triples and 4,096 random triples per run")
        else:
            print("SKIP generated-C execution: clang is unavailable")
        print("Real worker symbolic menu requests, toggle/cache isolation and CLI synthesis passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker")
    parser.add_argument("--cli")
    parser.add_argument("--compiler", default=shutil.which("clang"))
    parser.add_argument("--jobs", type=int, default=1,
                        help="number of independent fixtures to execute concurrently")
    options = parser.parse_args()
    if options.jobs < 1:
        parser.error("--jobs must be positive")
    try:
        fixtures = (
            ("residue-prefix-quartic", *prefix_residue_elf(4)),
            ("residue-prefix-octic", *prefix_residue_elf(8)),
            ("residue-coarse-quartic", *prefix_residue_elf(4, prefix_bits=1)),
            ("residue-coarse-octic", *prefix_residue_elf(8, prefix_bits=1)),
            ("coarse-residue-neighbor", *prefix_residue_elf(4, True, prefix_bits=1)),
            ("prefix-residue-neighbor", *prefix_residue_elf(4, True)),
            ("residue-distributed-quartic", *prefix_residue_elf(4, distributed_zeros=True)),
            ("residue-distributed-octic", *prefix_residue_elf(8, distributed_zeros=True)),
            ("distributed-residue-neighbor", *prefix_residue_elf(4, True, distributed_zeros=True)),
            ("multiple-residual-quartic", *multiple_residual_elf(4)),
            ("multiple-residual-octic", *multiple_residual_elf(8)),
            ("multiple-residual-neighbor", *multiple_residual_elf(4, True)),
            ("carry-product-32", *carry_product_elf(32)),
            ("carry-product-partial-23", *carry_product_elf(23, True, 6, 2)),
            # Completed recursive and reordered reductions; the degree-25
            # preservation boundary remains in SymMBASparseUnits.
            ("carry-product-partial-recursive-49", *carry_product_elf(49, True, 7, 2)),
            ("power-group-permuted-64", *carry_product_elf(
                64, False, 8, 3, factor_order=(
                    18, 61, 44, 34, 0, 36, 19, 11, 15, 21, 40, 55, 35, 42, 5, 52,
                    31, 10, 63, 17, 50, 47, 22, 60, 20, 14, 49, 53, 43, 28, 23, 39,
                    1, 57, 9, 37, 16, 26, 45, 4, 29, 8, 41, 46, 54, 59, 51, 32,
                    13, 62, 3, 2, 38, 7, 33, 56, 24, 58, 48, 25, 6, 27, 12, 30))),
            ("carry-product-partial-narrow-23", *carry_product_elf(23, True, 6, 3)),
            ("carry-product-partial-neighbor-47", *carry_product_elf(47, True, 7, 4, neighbor=True)),
            ("carry-product-partial-complement-neighbor-95", *carry_product_elf(95, True, 8, 5, complemented=True, neighbor=True)),
            ("carry-product-partial-projected-neighbor-256", *carry_product_elf(256, True, 7, 2, complemented=True, neighbor=True)),
            ("carry-cofactor-projected-complement-256", *carry_product_elf(256, True, 8, 2, complemented=True)),
            ("power-group-progression-64", *carry_product_elf(64, True, 8, 2)),
            ("power-group-inverse-126", *carry_product_elf(126, True, 8, 5)),
            ("carry-product-isolated-column-64", *carry_product_elf(64, True, 8, 2, factor_mask=0x83)),
            ("carry-cofactor-masked-window-16", *carry_product_elf(16, True, 8, 2, factor_mask=0x80000003)),
            ("carry-product-64", *carry_product_elf(64, False)),
            ("carry-cofactor-8", *carry_product_elf(8, True, 5, 2)),
            ("carry-cofactor-projection-24", *carry_product_elf(24, True, 5, 2)),
            ("carry-cofactor-complement-4", *carry_product_elf(4, product=False, needed=4, high_bits=2, additive=True)),
            ("carry-cofactor-partial-32", *carry_product_elf(32, True, 7, 2)),
            ("carry-product-paired-64", *carry_product_elf(64, True, 7, 2)),
            ("carry-product-paired-128", *carry_product_elf(128, True, 8, 3)),
            ("carry-product-wide-128", *carry_product_elf(128, False, 8, 2)),
            ("carry-product-wide-mask-128", *carry_product_elf(128, False, 8, 3)),
            ("carry-product-interleaved-128", *carry_product_elf(128, False, 8, 2, interleaved=True)),
            ("carry-product-interleaved-mask-128", *carry_product_elf(128, False, 8, 3, interleaved=True)),
            ("carry-cofactor-zero-witness-96", *carry_product_elf(96, True, 6, 2, complemented=True)),
            ("carry-cofactor-zero-witness-mask-96", *carry_product_elf(96, True, 6, 3, complemented=True)),
            ("carry-cofactor-zero-witness-256", *carry_product_elf(256, True, 6, 2, complemented=True)),
            ("high-perturbation-33", *high_perturbation_elf(33)),
            ("mixed-perturbation-49", *high_perturbation_elf(49, (0, 19, 48))),
            ("truncated-perturbation-63", *high_perturbation_elf(63, shift_base=7)),
            ("affine-perturbation-63", *high_perturbation_elf(63, shift_base=7, affine_depth=2)),
            ("funnel-perturbation-overlap-81", *high_perturbation_elf(
                81, shift_base=6, affine_depth=1, observed=14, overlapping_fields=True)),
            ("funnel-perturbation-masked-join-89", *masked_join_elf(89)),
            ("funnel-perturbation-masked-wrap-103", *masked_join_elf(103, wrapped=True)),
            ("distributed-field-product-73", *distributed_field_elf(73)),
            ("joined-field-product-97", *distributed_field_elf(97, joined_offsets=True)),
            ("masked-field-product-113", *distributed_field_elf(113, masked_offsets=True)),
            ("gated-field-product-197", *distributed_field_elf(197, field_masks=True)),
            ("scaled-field-product-223", *distributed_field_elf(223, scaled_fields=True)),
            ("result-mask-product-257", *distributed_field_elf(257, result_masks=True)),
            ("carry-mask-product-313", *distributed_field_elf(313, carry_masks=True)),
            ("sparse-mask-product-389", *distributed_field_elf(389, sparse_masks=True)),
            ("quartic-field-product-383", *distributed_field_elf(383, paired_fields=True, group_log=2)),
            ("partial-field-product-611", *distributed_field_elf(611, paired_fields=True, group_log=5)),
            ("paired-field-product-268", *distributed_field_elf(268, paired_fields=True)),
            ("funnel-perturbation-composed-product-283",
             *variable_field_elf(283, terminal_period=3, repeated_offsets=True,
                                 raw_rotations=True, composed_rotations=True)),
            ("funnel-perturbation-rotated-product-239",
             *variable_field_elf(239, terminal_period=3, repeated_offsets=True,
                                 raw_rotations=True)),
            ("funnel-perturbation-terminal-field-173",
             *variable_field_elf(173, terminal_period=2, repeated_offsets=True)),
            ("funnel-perturbation-terminal-product-173",
             *variable_field_elf(173, terminal_period=7, repeated_offsets=True)),
            ("funnel-perturbation-variable-field-137", *variable_field_elf(137)),
            ("funnel-perturbation-variable-field-repeated-137",
             *variable_field_elf(137, repeated_offsets=True)),
            ("funnel-perturbation-mixed-valuation-73",
             *masked_join_elf(73, wrapped=True, low_factors=(29,))),
            ("funnel-perturbation-mixed-valuation-117",
             *masked_join_elf(117, wrapped=True, low_factors=(19, 51, 93))),
            *((f"funnel-perturbation-blended-{degree}", *high_perturbation_elf(
                degree, shift_base=6, affine_depth=1, observed=14, blended_fields=True))
              for degree in (47, 99)),
            *((f"funnel-perturbation-masked-{degree}", *high_perturbation_elf(
                degree, shift_base=shift, affine_depth=1, observed=bits, masked_window=True))
              for degree, shift, bits in ((139, 5, 13), (141, 6, 14), (157, 7, 15), (173, 6, 14))),
            ("funnel-perturbation-joined-137", *high_perturbation_elf(
                137, shift_base=6, affine_depth=1, observed=14, joined_prefix=True)),
            ("funnel-perturbation-signed-277", *high_perturbation_elf(
                277, shift_base=6, affine_depth=1, observed=14, signed_bytes=True)),
            ("funnel-perturbation-staggered-239", *high_perturbation_elf(
                239, shift_base=6, affine_depth=1, observed=14, staggered_bytes=True)),
            ("funnel-perturbation-197", *high_perturbation_elf(
                197, shift_base=6, affine_depth=1, observed=14, funnel_bytes=True)),
            ("shifted-perturbation-163", *high_perturbation_elf(
                163, shift_base=6, affine_depth=1, observed=14, shifted_bytes=True)),
            ("rotated-perturbation-127", *high_perturbation_elf(
                127, shift_base=6, affine_depth=1, observed=14, rotated_bytes=True)),
            ("spliced-perturbation-97", *high_perturbation_elf(
                97, shift_base=6, affine_depth=1, observed=22, spliced_words=True)),
            ("dynamic-perturbation-63", *high_perturbation_elf(
                63, shift_base=6, affine_depth=1, observed=23, dynamic_masks=True)),
            ("view-perturbation-63", *high_perturbation_elf(63, shift_base=6, affine_depth=1, observed=23)),
            ("power-group-16", *residue_power_elf(16, 4)),
            ("power-group-64", *residue_power_elf(64, 6)),
            ("power-group-perturbed-128", *residue_power_elf(128, 4, 1)),
            ("power-group-512", *residue_power_elf(512, 8)),
            ("power-group-513", *residue_power_elf(513, 8)),
            ("power-group-residual-512", *residue_power_elf(512, 8, 1, True)),
            ("residue-affine-quartic", *affine_residue_elf(4)),
            ("residue-affine-octic", *affine_residue_elf(8)),
            ("affine-residue-neighbor", *affine_residue_elf(8, True)),
            ("residue-quartic", residue_elf(4), "x+y+z"),
            ("residue-octic", residue_elf(8), "x+y+z"),
            ("affine", affine_elf(), "182U*x + 73U*y + 211U*z + 37U"),
            ("quadratic", quadratic_elf(), "11U*x*x + 73U*x*y + 182U*y + 211U*z + 37U"),
            ("masked", masked_elf(), "(37U*((x ^ ~0x39U)&(y ^ 0x6dU))|0x55U)+z"),
            ("balanced-fields", *balanced_fields_elf()),
            ("redistributed-fields", *redistributed_fields_elf()),
            ("mixed-weight-fields", *mixed_weight_fields_elf()),
            ("signed-weight-fields", *signed_weight_fields_elf()),
            ("sliced-product", *sliced_product_elf()),
            ("ragged-product", *ragged_product_elf()),
            ("staggered-product", *sliced_product_elf(staggered=True)),
            ("clipped-product", *clipped_product_elf()),
            ("sparse-weight-fields", *sparse_weight_fields_elf()),
            ("frame", frame_elf(), "2U*z-x"),
            ("weighted", weighted_elf(), f"37U*((x^y)&{WEIGHTED_UNION}U)+z"),
            ("bitwise", bitwise_elf(), f"37U*(x^y^{VIEW_KEY}U)+z"),
            ("interleaved", interleaved_elf(),
             f"7U*(((x^y)&{WEIGHTED_UNION}U)+((x*y)&{PRODUCT_UNION}U))+z"),
            ("partitioned", partitioned_elf(), "(x^y)*(y|z)+x+y"),
            ("mixed", partitioned_elf(mixed=True),
             "182U*(x^y)*(y|z)+37U*x*y*z+x+y"),
            ("cubic", cubic_elf(),
             "37U*(x^y)*(y|z)*(x|z)+x+y+(x&0x80000000U)"),
            ("missing-cubic", cubic_elf(missing=True),
             "37U*(x^y)*(y|z)*(x|z)"
             "-37U*((x^y)&z)*((y|z)&x)*((x|z)&y)"
             "+x+y+(x&0x80000000U)"),
            ("quartic", cubic_elf(degree=4),
             "37U*(x^y)*(y|z)*(x|z)*(x&y)+x+y+(x&0x80000000U)"),
            ("sextic", cubic_elf(degree=6),
             "37U*(x^y)*(y|z)*(x|z)*(x&y)*(x^z)*(y^z)"
             "+x+y+(x&0x80000000U)"),
            ("perturbed-quartic", cubic_elf(degree=4, perturbed=True),
             "37U*(x^y)*(y|z)*(x|z)*(x&y)"
             "+74U*((x^y)&z)*((y|z)&x)*((x|z)&y)*(x&y)"
             "+x+y+(x&0x80000000U)"),
            ("perturbed-sextic", cubic_elf(degree=6, perturbed=True),
             "37U*(x^y)*(y|z)*(x|z)*(x&y)*(x^z)*(y^z)"
             "+74U*((x^y)&z)*((y|z)&x)*((x|z)&y)*(x&y)*(x^z)*(y^z)"
             "+x+y+(x&0x80000000U)"),
            ("missing-quartic", cubic_elf(degree=4, missing=True),
             "37U*(x^y)*(y|z)*(x|z)*(x&y)"
             "-37U*((x^y)&z)*((y|z)&x)*((x|z)&y)*(x&y)"
             "+x+y+(x&0x80000000U)"),
            ("missing-sextic", cubic_elf(degree=6, missing=True),
             "37U*(x^y)*(y|z)*(x|z)*(x&y)*(x^z)*(y^z)"
             "-37U*((x^y)&z)*((y|z)&x)*((x|z)&y)*(x&y)*(x^z)*(y^z)"
             "+x+y+(x&0x80000000U)"),
            ("missing-degree12", cubic_elf(degree=12, missing=True),
             "(37U*(x^y)*(y|z)*(x|z)"
             "-37U*((x^y)&z)*((y|z)&x)*((x|z)&y))"
             "*(x&y)*(x^z)*(y^z)*(x&y)*(x^z)*(y^z)*(x&y)*(x^z)*(y^z)"
             "+x+y+(x&0x80000000U)"),
            ("missing-degree24", cubic_elf(degree=24, missing=True),
             "(37U*(x^y)*(y|z)*(x|z)"
             "-37U*((x^y)&z)*((y|z)&x)*((x|z)&y))"
             + "*(x&y)*(x^z)*(y^z)" * 7 + "+x+y+(x&0x80000000U)"),
            ("missing-degree48", cubic_elf(degree=48, missing=True),
             "(37U*(x^y)*(y|z)*(x|z)"
             "-37U*((x^y)&z)*((y|z)&x)*((x|z)&y))"
             + "*(x&y)*(x^z)*(y^z)" * 15 + "+x+y+(x&0x80000000U)"),
            ("missing-degree96", cubic_elf(degree=96, missing=True),
             "(37U*(x^y)*(y|z)*(x|z)"
             "-37U*((x^y)&z)*((y|z)&x)*((x|z)&y))"
             + "*(x&y)*(x^z)*(y^z)" * 31 + "+x+y+(x&0x80000000U)"),
        )
        with ThreadPoolExecutor(max_workers=options.jobs) as pool:
            checks = [pool.submit(run_fixture, options.worker, options.cli,
                                  options.compiler, kind, image, expected)
                      for kind, image, expected in fixtures]
            for check in checks:
                check.result()
    except subprocess.CalledProcessError as error:
        if error.stdout:
            sys.stderr.write(error.stdout)
        if error.stderr:
            sys.stderr.write(error.stderr)
        raise
