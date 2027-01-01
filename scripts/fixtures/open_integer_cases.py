"""Independent expected values for the reviewed open source integer slices.

A case is (semantic family, parameter domains, Python oracle). Domains are
inclusive for (low, high); a list or a longer tuple denotes explicit choices.
Families group related widths and algorithm implementations across projects.
"""
from __future__ import annotations

import calendar
import math
import struct
from datetime import date, timedelta
from functools import partial


def unsigned(n):
    return (0, 2**n - 1)


def signed(n):
    return (-(2**(n - 1)), 2**(n - 1) - 1)


U8, U16, U32, U64 = map(unsigned, (8, 16, 32, 64))
S8, S16, S32, S64 = map(signed, (8, 16, 32, 64))
M32, M64 = U32[1], U64[1]
ASCII = (-1, 255)
YEAR = (1, 9999)
Q16 = 65536


def sign(value, width):
    top = 1 << (width - 1)
    return (value + top) % (2 * top) - top


def round_ratio(a, b):
    magnitude, rest = divmod(abs(a), abs(b))
    rounded = magnitude + (rest * 2 >= abs(b))
    return rounded if (a < 0) == (b < 0) else -rounded


def ceil_ratio(a, b):
    return -(-a // b)


def clip(value, low, high):
    return min(max(value, low), high) if low <= high else (low if value < low else high)


def pixel(op, a, b):
    return int.from_bytes(bytes(op(x, y) % 256 for x, y in
                                zip(a.to_bytes(4, "big"), b.to_bytes(4, "big"))), "big")


def paeth(a, b, c):
    return min((a, b, c), key=lambda v: abs(a + b - c - v))


def reverse_bytes(n, x):
    return int.from_bytes(x.to_bytes(n, "little"), "big")


def rotate(n, right, x, k):
    bits = format(x % (1 << n), f"0{n}b")
    d = (-k if right else k) % n
    return int(bits[d:] + bits[:d], 2)


def fixed_mul(a, b):
    if not -(1 << 47) <= a * b < 1 << 47:
        return S32[0]
    return sign(round_ratio(a * b, Q16), 32)


def utf8_lead(byte):
    b = byte % 256
    return next((n for lo, hi, n in ((0, 127, 1), (194, 223, 2), (224, 239, 3),
                                      (240, 244, 4)) if lo <= b <= hi), 0)


def valid_scalar(x):
    if not 0 <= x <= 0x10ffff:
        return False
    try:
        chr(x).encode("utf-8")
    except UnicodeEncodeError:
        return False
    return True


def add_or_sentinel(x):
    return x if S32[0] <= x <= S32[1] else S32[0]


def surrogate_pair(x):
    return struct.unpack(">HH", chr(x).encode("utf-16be"))


def join_pair(hi, lo):
    return ord(struct.pack(">HH", hi, lo).decode("utf-16be"))


def unpack_bucket(n):
    if n < 8:
        return n
    exponent, mantissa = divmod(n, 8)
    return (8 + mantissa) * 2**(exponent - 1)


def julian_day(y, m, d):
    # Year 1 starts two days before the proleptic Gregorian year 1.
    prior = y - 1
    days = 365 * prior + prior // 4 + (date(2001, m, d) - date(2001, 1, 1)).days
    return 1721424 + days + int(m > 2 and y % 4 == 0)


def cesu_length(c):
    return 6 if c > 65535 else len(chr(c).encode("utf8", "surrogatepass"))


def word_char(c):
    return chr(c).isascii() and (chr(c).isalnum() or c == 95)


def video_scale(depth, value, *, luma, to_full):
    full = 2**depth-1
    step = 2**(depth-8)
    low, high = 16*step, (235 if luma else 240)*step
    if to_full:
        return round_ratio((clip(value, low, high)-low)*full, high-low)
    return low + round_ratio(clip(value, 0, full)*(high-low), full)


def trunc_ratio(n, d):
    quotient = abs(n)//abs(d)
    return -quotient if (n < 0) != (d < 0) else quotient


def signed_div(bits, n, d):
    if n == S32[0] and d == -1:
        return None
    return sign(trunc_ratio(n, d), bits) if d else signed(bits)[1]


def decode_ulaw(b):
    segment, code = divmod(127 - (b % 128), 16)
    value = (33 + 2*code) * 2**(segment+2) - 132
    return value if b >= 128 else -value


def decode_alaw(b):
    segment, code = divmod((b % 128) ^ 85, 16)
    value = 8 + 16*code if segment == 0 else (264 + 16*code) * 2**(segment-1)
    return value if b >= 128 else -value


def closest_bit(mask, start, ascending):
    bits = [i for i in range(64) if mask // 2**i % 2]
    if ascending:
        return min((i for i in bits if i > start), default=-1)
    return max((i for i in bits if i < start or start < 0), default=-1)


def cases():
    """Never call an upstream routine to generate an expected value."""
    table = {}

    def add(names, family, args, fn):
        for name in names.split():
            if name in table:
                raise ValueError("duplicate function case: " + name)
            table[name] = family, args, fn

    add("utf8proc_codepoint_valid", "unicode.scalar", ((-100, 0x110200),), valid_scalar)
    add("utf8_check_first", "unicode.lead", (S8,), utf8_lead)
    add("isalpha", "ascii.letter", (ASCII,), lambda c: c in range(65, 91) or c in range(97, 123))
    add("isascii", "ascii.range", (ASCII,), lambda c: c in range(128))
    add("isblank", "ascii.blank", (ASCII,), lambda c: c in (9, 32))
    add("iscntrl", "ascii.control", (ASCII,), lambda c: c in range(32) or c == 127)
    add("isdigit", "ascii.digit", (ASCII,), lambda c: c in range(48, 58))
    add("isgraph", "ascii.print", (ASCII,), lambda c: c in range(33, 127))
    add("isprint", "ascii.print", (ASCII,), lambda c: c in range(32, 127))
    add("islower", "ascii.letter", (ASCII,), lambda c: c in range(97, 123))
    add("isupper", "ascii.letter", (ASCII,), lambda c: c in range(65, 91))
    add("isspace", "ascii.space", (ASCII,), lambda c: c in (9, 10, 11, 12, 13, 32))
    add("isSpace", "ascii.space", (U8,), lambda c: c in (9, 10, 13, 32))
    add("stbi__pnm_isspace", "ascii.space", (S8,), lambda c: c in (9, 10, 11, 12, 13, 32))
    add("iswcntrl", "unicode.control", ((0, 0x10ffff),),
        lambda c: c < 32 or 127 <= c <= 159 or c in (0x2028, 0x2029, 0xfff9, 0xfffa, 0xfffb))
    add("iswprint", "unicode.print", ((0, 0x110000),),
        lambda c: 32 <= c < 0x110000 and c % 65536 < 65534 and not any(lo <= c <= hi for lo, hi in
                  [(127, 159), (0x2028, 0x2029), (0xd800, 0xdfff), (0xfff9, 0xfffb)]))
    add("toascii", "ascii.mask", (S32,), lambda c: c % 128)
    add("safe_is_c_in_range", "ascii.interval", (S8, S8, S8), lambda c, a, b: a <= c <= b)
    add("digits10", "digits.decimal", (U64,), lambda x: len(str(x)))
    add("abs opj_int_abs", "scalar.abs", ((-S32[1], S32[1]),), abs)
    add("llabs labs", "scalar.abs", ((-S64[1], S64[1]),), abs)
    add("is_leap timeutils_is_leap_year", "date.leap", (YEAR,), calendar.isleap)
    add("days_before_year", "date.ordinal", (YEAR,), lambda y: date(y, 1, 1).toordinal() - 1)
    # The Zephyr helper takes a zero-based day, unlike its public caller.
    add("time_days_from_civil", "date.civil", (YEAR, (1, 12), (0, 27)),
        lambda y, m, d: (date(y, m, d + 1) - date(1970, 1, 1)).days)
    add("bcd2bin", "decimal.bcd", (tuple(i + 16*j for i in range(10) for j in range(10)),),
        lambda n: int(format(n, "x")))
    add("bin2bcd", "decimal.bcd", ((0, 99),), lambda n: int(str(n), 16))
    add("sign_extend", "scalar.sign", (U32, (0, 31)), lambda x, i: sign(x, i+1))
    add("sign_extend_64", "scalar.sign", (U64, (0, 63)), lambda x, i: sign(x, i+1))
    add("stm_diff", "time.delta", (U64, U64), lambda a, b: max(1, a - b))
    add("_stm_int64_muldiv", "time.scale", (U32, U16, (1, 65535)), lambda v, n, d: v*n//d)

    add("fix16_add", "fixed.checked", (S32, S32), lambda a, b: add_or_sentinel(a+b))
    add("fix16_sub", "fixed.checked", (S32, S32), lambda a, b: add_or_sentinel(a-b))
    add("fix16_mul", "fixed.product", (S32, S32), fixed_mul)
    add("fix16_mod", "fixed.remainder", (S32, (1, S32[1])),
        lambda a, b: abs(a) % b * (1 if a >= 0 else -1))
    add("fix16_from_int", "fixed.convert", (S16,), lambda x: x*Q16)
    add("fix16_to_int", "fixed.convert", (S32,), lambda x: round_ratio(x, Q16))
    add("fix16_abs", "scalar.abs", (S32,), lambda x: sign(abs(x), 32))
    add("fix16_floor FT_FloorFix", "fixed.floor", (S32,), lambda x: x//Q16*Q16)
    add("fix16_ceil", "fixed.ceil", (S32,), lambda x: sign(ceil_ratio(x, Q16)*Q16, 32))
    add("FT_CeilFix", "fixed.ceil", (S32,), lambda x: ceil_ratio(x, Q16)*Q16)
    add("FT_RoundFix", "fixed.round", (S32,), lambda x: round_ratio(x, Q16)*Q16)
    add("opj_int_fix_mul", "fixed.product", ((-1000000, 1000000),)*2,
        lambda a, b: (a*b + 4096)//8192)
    add("lv_pow", "scalar.power", ((-10, 10), (0, 15)), pow)
    add("mp_small_int_modulo", "signed.mod", (S32, (-32767, 32767)), lambda x, y: x % y)
    add("mp_small_int_floor_divide", "signed.floor", (S32, (-32767, 32767)), lambda x, y: x//y)
    add("opj_int_min", "scalar.minimum", (S32, S32), min)
    add("opj_int_max", "scalar.maximum", (S32, S32), max)
    add("opj_int_clamp", "scalar.clamp", (S32, S32, S32), clip)
    add("opj_int64_clamp", "scalar.clamp", (S64, S64, S64), clip)
    add("opj_uint_min lfs_min tu_min32", "scalar.minimum", (U32, U32), min)
    add("opj_uint_max lfs_max tu_max32", "scalar.maximum", (U32, U32), max)
    for w in (8, 16):
        add(f"tu_min{w}", "scalar.minimum", (unsigned(w),)*2, min)
        add(f"tu_max{w}", "scalar.maximum", (unsigned(w),)*2, max)
    add("opj_uint_adds", "saturate.add", (U32, U32), lambda a, b: min(M32, a+b))
    add("opj_uint_subs", "saturate.sub", (U32, U32), lambda a, b: max(0, a-b))
    add("opj_int_ceildiv", "math.ceildiv", ((0, S32[1]), (1, S32[1])), ceil_ratio)
    add("opj_uint_ceildiv", "math.ceildiv", (U32, (1, M32)), ceil_ratio)
    add("opj_uint64_ceildiv_res_uint32", "math.ceildiv", (U32, (1, M32)), ceil_ratio)
    add("jdiv_round_up", "math.ceildiv", ((0, 2**48), (1, 65535)), ceil_ratio)
    add("jround_up", "align.ceiling", ((0, 2**48), (1, 65535)), lambda x, y: ceil_ratio(x, y)*y)
    add("opj_int_ceildivpow2 opj_int64_ceildivpow2", "math.ceilshift", (S32, (0, 31)),
        lambda x, n: ceil_ratio(x, 1 << n))
    add("opj_uint_ceildivpow2", "math.ceilshift", (U32, (0, 31)), lambda x, n: ceil_ratio(x, 1 << n))
    add("opj_int_floordivpow2", "math.floorshift", (S32, (0, 31)), lambda x, n: x//(1 << n))
    add("opj_uint_floordivpow2", "math.floorshift", (U32, (0, 31)), lambda x, n: x//(1 << n))

    add("rtc_time_us_to_slowclk", "time.rtc", (U32, (1, M32)), lambda t, p: t*524288//p)
    add("rtc_time_slowclk_to_us", "time.rtc", (U32, U32), lambda t, p: t*p//524288)
    add("lfs_aligndown", "align.floor", (U32, (1, M32)), lambda x, y: x//y*y)
    add("lfs_scmp", "scalar.distance", (U32, U32), lambda a, b: sign(a-b, 32))
    add("tu_u32_from_u16", "pack.pair", (U16, U16), lambda x, y: x*65536+y)
    add("tu_u16", "pack.pair", (U8, U8), lambda x, y: x*256+y)
    for i in range(4):
        add(f"tu_u32_byte{i}", "pack.lane", (U32,), lambda x, i=i: x.to_bytes(4, "little")[i])
    add("tu_u32_high16", "pack.lane", (U32,), lambda x: x//65536)
    add("tu_u32_low16", "pack.lane", (U32,), lambda x: x % 65536)
    add("tu_u16_high", "pack.lane", (U16,), lambda x: x//256)
    add("tu_u16_low", "pack.lane", (U16,), lambda x: x % 256)
    add("tu_bit_set", "bit.modify", (U32, (0, 31)), lambda x, i: x | (1 << i))
    add("tu_bit_clear", "bit.modify", (U32, (0, 31)), lambda x, i: x & ~(1 << i))
    add("tu_bit_test", "bit.test", (U32, (0, 31)), lambda x, i: (x//(1 << i)) % 2)
    add("tu_align", "align.floor", (U32, tuple(2**i for i in range(32))), lambda x, y: x//y*y)
    for i in (4, 8, 16, 32, 4096):
        add("tu_align" + ("4k" if i == 4096 else str(i)), "align.fixed", (U32,), lambda x, i=i: x//i*i)
    add("tu_offset4k", "align.offset", (U32,), lambda x: x % 4096)
    add("tu_is_aligned32", "align.test", (U32,), lambda x: x % 32 == 0)
    add("tu_is_aligned64", "align.test", (U32,), lambda x: x % 64 == 0)
    add("tu_div_ceil", "math.ceildiv", (U16, (1, 65535)), ceil_ratio)
    add("tu_log2 opj_uint_floorlog2 FT_MSB", "bit.log", (U32,), lambda x: max(0, x.bit_length()-1))
    add("opj_int_floorlog2", "bit.log", ((1, S32[1]),), lambda x: x.bit_length()-1)
    add("FLAC__bitmath_ilog2_wide Log2FloorNonZero", "bit.log", ((1, M64),), lambda x: x.bit_length()-1)
    add("is_power_of_two SDL_HasExactlyOneBitSet32 tu_is_power_of_two", "bit.power2",
        (U32,), lambda x: x.bit_count() == 1)
    add("SDL_MostSignificantBitIndex32 stbi__high_bit", "bit.log", (U32,), lambda x: x.bit_length()-1)
    add("__clzsi2", "bit.leading", (S32,), lambda x: 32-(x & M32).bit_length() if x else None)
    add("__ctzsi2", "bit.trailing", (S32,), lambda x: (x & -x).bit_length()-1 if x else None)
    add("__negdi2", "scalar.negate", (S64,), lambda x: sign(-x, 64))
    add("__paritysi2", "bit.parity", (S32,), lambda x: (x & M32).bit_count() % 2)
    add("__popcountsi2", "bit.population", (S32,), lambda x: (x & M32).bit_count())
    add("__popcountdi2", "bit.population", (S64,), lambda x: (x & M64).bit_count())
    add("stbi__bitcount lfs_popc _Py_popcount32", "bit.population", (U32,), int.bit_count)
    add("_Py_bit_length", "bit.length", (U64,), int.bit_length)
    add("stbi__bitreverse16", "bit.reverse", (U16,), lambda x: int(f"{x:016b}"[::-1], 2))
    add("stbiw__zlib_bitrev", "bit.reverse", (U16, (1, 16)), lambda x, n: int(f"{x:016b}"[::-1][:n], 2))
    add("_Py_bswap16 lv_color_swap_16", "byte.swap", (U16,), partial(reverse_bytes, 2))
    add("_Py_bswap32 MEM_swap32_fallback", "byte.swap", (U32,), partial(reverse_bytes, 4))
    add("_Py_bswap64 MEM_swap64_fallback", "byte.swap", (U64,), partial(reverse_bytes, 8))
    add("silk_ROR32", "bit.rotate", (S32, (-31, 31)), lambda x, n: sign(rotate(32, True, x, n), 32))
    for n in (8, 16, 32, 64):
        word = f"wuffs_base__u{n}__"
        add(word+"sat_add", "saturate.add", (unsigned(n),)*2, lambda x, y, n=n: min(x+y, 2**n-1))
        add(word+"sat_sub", "saturate.sub", (unsigned(n),)*2, lambda x, y: max(x-y, 0))
        if n > 8:
            add(f"ZSTD_rotateRight_U{n}", "bit.rotate", (unsigned(n), (0, n-1)), partial(rotate, n, True))
        # Avoid the word-sized shift at count zero in the 16/32/64-bit bodies.
        for direction in ("left", "right"):
            add(word+"rotate_"+direction, "bit.rotate", (unsigned(n), (1, n-1)),
                partial(rotate, n, direction == "right"))

    add("WrapPosition", "compression.window", (U64,),
        lambda x: x if x < 1 << 30 else (1 << 30) + (x-(1 << 30)) % (1 << 31))
    add("BrotliEncoderMaxCompressedSize", "compression.bound", (U64,),
        lambda x: 2 if not x else (x+6+4*(x//16384) if x+6+4*(x//16384) <= M64 else 0))
    add("LZ4_compressBound", "compression.bound", (S32,),
        lambda n: n + n//255 + 16 if 0 <= n <= 0x7e000000 else 0)
    add("LZ4_decoderRingBufferSize", "compression.ring", (S32,),
        lambda n: max(16, n) + 65550 if 0 <= n <= 0x7e000000 else 0)
    add("ZSTD_sequenceBound", "compression.sequence", (U64,), lambda n: 2+n//3+n//1024)
    add("stbi__addsizes_valid", "size.add", (S32, S32), lambda a, b: b >= 0 and a+b <= S32[1])
    add("stbi__mul2sizes_valid", "size.product", (S32, S32),
        lambda a, b: min(a, b) >= 0 and a*b <= S32[1])
    add("stbi__addints_valid", "size.signed", (S32, S32), lambda a, b: S32[0] <= a+b <= S32[1])
    add("stbiw__validate_dimensions", "size.image", (S32, S32, (-1, 6)),
        lambda x, y, c: c in range(1, 5) and min(x, y) > 0 and max(x, y) <= S32[1]//4)
    add("stbi__compute_y", "color.luma", (U8,)*3, lambda r, g, b: (77*r+150*g+29*b)//256)
    add("stbi__compute_y_16", "color.luma", (U16,)*3, lambda r, g, b: (77*r+150*g+29*b)//256)
    add("stbi__clamp", "color.clip", (S32,), lambda a: clip(a, 0, 255))
    add("stbi__blinn_8x8", "color.alpha", (U8, U8), lambda x, y: round_ratio(x*y, 255))
    add("stbi__paeth", "color.paeth", (U8,)*3, paeth)
    add("GradientPredictor_C", "color.gradient", (U8,)*3, lambda a, b, c: clip(a+b-c, 0, 255))
    add("Average2", "color.average", (U32, U32), partial(pixel, lambda a, b: (a+b)//2))
    add("VP8LAddPixels", "color.add", (U32, U32), partial(pixel, int.__add__))
    add("VP8LSubPixels", "color.subtract", (U32, U32), partial(pixel, int.__sub__))
    add("Clip255", "color.clip", (tuple(list(range(511)) + list(range(2**32-255, 2**32))),),
        lambda x: clip(sign(x, 32), 0, 255))
    add("ColorTransformDelta", "color.delta", (S8, S8), lambda a, b: a*b//32)
    add("VP8GetARGBIndex VP8GetAlphaValue", "pack.lane", (U32,), lambda x: x//256 % 256)
    add("VP8LSubSampleSize", "math.ceilshift", (U16, (0, 16)), lambda x, n: ceil_ratio(x, 2**n))
    add("VP8LNearLosslessBits", "color.quality", ((0, 100),), lambda x: (119-x)//20)
    add("RightShiftRound", "math.roundshift", ((0, 2**48-1), (0, 31)),
        lambda x, n: round_ratio(x, 2**n))
    add("DivRound", "math.rounddiv", (S32, S32), round_ratio)
    add("MultHi", "color.mulhi", (U8, U16), lambda x, k: x*k//256)
    add("VP8Clip8", "color.clip", (S32,), lambda x: clip(x//64, 0, 255))
    add("VP8ClipUV", "color.chroma", ((-1 << 27, 1 << 27), (0, 1 << 18)),
        lambda x, r: clip((x+r)//262144+128, 0, 255))
    add("softfloat_shiftRightJam32", "bit.sticky", (U32, (1, 65)),
        lambda a, n: (a >> n) | int(a % (2**n) != 0))
    add("softfloat_shiftRightJam64", "bit.sticky", (U64, (1, 129)),
        lambda a, n: (a >> n) | int(a % (2**n) != 0))
    add("softfloat_shortShiftRightJam64", "bit.sticky", (U64, (1, 63)),
        lambda a, n: (a >> n) | int(a % (2**n) != 0))
    add("get_prob", "video.probability", (U32, (1, M32)),
        lambda n, d: clip(round_ratio(n*256, d), 1, 255) if n <= d else None)
    add("weighted_prob", "video.mix", (U8, U8, (0, 256)),
        lambda p, q, f: round_ratio(256*p + f*(q-p), 256))
    add("get_min_log2_tile_cols", "video.tile", ((1, 65535),), lambda n: ((n-1)//64).bit_length())
    add("get_max_log2_tile_cols", "video.tile", ((1, 65535),),
        lambda n: max(0, (n//4).bit_length()-1))
    add("combine_entropy_contexts", "video.context", (S8, S8), lambda a, b: int(a != 0) + int(b != 0))
    add("apply_sign", "scalar.polarity", ((-S32[1], S32[1]), S32), lambda a, s: -a if s < 0 else a)
    add("apply_sign64", "scalar.polarity", ((-S32[1], S32[1]), S64), lambda a, s: -a if s < 0 else a)
    add("inv_recenter", "video.recenter", ((0, 2**29),)*2,
        lambda r, v: v if v > 2*r else r + (-1)**v * ((v+1)//2))

    codepoint = (0, 0x10ffff)
    add("lit_char_is_line_terminator duk_unicode_is_line_terminator", "unicode.line", (U16,), lambda c: c in (10, 13, 0x2028, 0x2029))
    add("lit_char_is_octal_digit", "ascii.digit", (U16,), lambda c: chr(c) in "01234567")
    add("lit_char_is_decimal_digit", "ascii.digit", (U16,), lambda c: chr(c) in "0123456789")
    add("lit_char_is_binary_digit", "ascii.digit", (U16,), lambda c: chr(c) in "01")
    add("lit_char_is_hex_digit", "ascii.digit", (U16,), lambda c: chr(c) in "0123456789aAbBcCdDeEfF")
    add("lit_char_is_word_char duk_unicode_re_is_wordchar", "ascii.word", (codepoint,), word_char)
    add("lit_code_point_get_cesu8_length duk_unicode_get_cesu8_length", "unicode.cesu",
        (codepoint,), cesu_length)
    add("is_surrogate", "unicode.surrogate", (codepoint,), lambda c: 0xd800 <= c < 0xe000)
    add("lit_is_code_point_utf16_high_surrogate is_hi_surrogate", "unicode.surrogate",
        (codepoint,), lambda c: 0xd800 <= c < 0xdc00)
    add("lit_is_code_point_utf16_low_surrogate is_lo_surrogate", "unicode.surrogate",
        (codepoint,), lambda c: 0xdc00 <= c < 0xe000)
    add("get_hi_surrogate", "unicode.pair", ((65536, 0x10ffff),), lambda c: surrogate_pair(c)[0])
    add("get_lo_surrogate", "unicode.pair", ((65536, 0x10ffff),), lambda c: surrogate_pair(c)[1])
    add("lit_convert_surrogate_pair_to_code_point from_surrogate combine_surrogate_pair", "unicode.pair",
        ((0xd800, 0xdbff), (0xdc00, 0xdfff)), join_pair)
    add("from_hex", "ascii.hex", (ASCII,),
        lambda c: int(chr(c), 16) if c >= 0 and chr(c) in "0123456789ABCDEFabcdef" else -1)
    add("isfp16nan", "float.classify", (U16,), lambda n: math.isnan(struct.unpack(">e", n.to_bytes(2))[0]))
    add("isfp16zero", "float.classify", (U16,), lambda n: struct.unpack(">e", n.to_bytes(2))[0] == 0.0)
    add("luaO_fb2int", "size.bucket", ((0, 223),), unpack_bucket)
    add("luaO_int2fb", "size.bucket", ((0, 1 << 28),),
        lambda n: next(i for i in range(224) if unpack_bucket(i) >= n))
    add("u_posrelat", "string.relative", (S32, U32),
        lambda pos, n: pos if pos >= 0 else max(n+pos+1, 0))

    add("jpeg_quality_scaling", "color.quality", ((-50, 150),),
        lambda q: 5000//max(q, 1) if q < 50 else max(200-2*q, 0))
    add("dither_hi", "color.expand", (U8,), lambda x: x//16*17)
    add("dither_lo", "color.expand", (U8,), lambda x: x % 16*17)
    add("multiply", "color.mulhi", (U8, (0, 65536)), lambda a, m: a*m//65536)
    add("U32ToS8", "pack.lane", (U32,), lambda x: sign(x, 8))
    add("FindClosestDiscretized", "color.quantize", (U8, (1, 5)),
        lambda a, b: min(255, round(a/2**b) * 2**b))
    add("IsNear", "color.near", (U32, U32, (1, 255)),
        lambda a, b, l: all(abs(x-y) < l for x, y in zip(a.to_bytes(4), b.to_bytes(4))))
    add("stb__Lerp13", "color.interpolate", (U8, U8), lambda a, b: (2*a+b)//3)
    for width in (8, 16, 32, 64):
        limits = signed(width)
        add(f"simde_math_adds_i{width}", "saturate.add", (limits, limits),
            lambda a, b, bounds=limits: clip(a+b, *bounds))
        add(f"simde_math_subs_i{width}", "saturate.sub", (limits, limits),
            lambda a, b, bounds=limits: clip(a-b, *bounds))
    add("compressBound", "compression.bound", (U32,),
        lambda n: n+n//4096+n//16384+n//33554432+13)
    add("clock_gregorian2utc", "date.civil", (YEAR, (1, 12), (1, 28)),
        lambda y, m, d: date(y, m, d).toordinal()+1721425)
    add("clock_julian2utc", "date.julian", (YEAR, (1, 12), (1, 28)), julian_day)
    add("clock_isleapyear", "date.leap", (YEAR,), calendar.isleap)
    add("arm_nn_doubling_high_mult", "fixed.q31", (S32, S32),
        lambda a, b: min(S32[1], (a*b+2**30)//2**31))
    add("arm_nn_divide_by_power_of_two", "math.roundshift", (S32, (0, 30)),
        lambda d, n: round_ratio(d, 2**n))
    add("lv_anim_speed_to_time", "time.animation", ((1, M32), S16, S16),
        lambda s, a, b: max(1, abs(a-b)*1000//s))
    add("BIT_getUpperBits", "math.floorshift", (U64, (0, 63)), lambda x, k: x//2**k)
    add("wrenUtf8EncodeNumBytes", "unicode.length", ((0, 0x110020),),
        lambda c: len(chr(c).encode("utf-8", "surrogatepass")) if c <= 0x10ffff else 0)
    add("wrenUtf8DecodeNumBytes", "unicode.lead", (U8,),
        lambda c: 0 if 128 <= c < 192 else 2 if 192 <= c < 224 else 3 if 224 <= c < 240
        else 4 if 240 <= c < 248 else 1)
    add("wrenPowerOf2Ceil", "bit.nextpow", ((0, 2**30),), lambda n: 2**(n-1).bit_length() if n else 0)
    add("wrenValidateIndex", "string.relative", (U32, S32),
        lambda n, k: k % n if -n <= k < n else M32)
    add("duk_unicode_get_xutf8_length", "unicode.length", (U32,),
        lambda c: 1+sum(c >= 2**k for k in (7, 11, 16, 21, 26, 31)))
    add("HexToInt", "ascii.hex", (S8,),
        lambda c: int(chr(c), 16) if c >= 0 and chr(c) in "0123456789ABCDEFabcdef" else 0)
    add("_ipow", "scalar.power", ((-10, 10), (0, 15)), pow)
    add("_hasGoodTopBits", "geo.kind", (U64,), lambda h: h//2**56 == 8)
    add("_hasAny7UptoRes", "geo.digits", (U64, (0, 15)),
        lambda h, n: any(h//8**i % 8 == 7 for i in range(15-n, 15)))
    add("_hasAll7AfterRes", "geo.digits", (U64, (0, 15)), lambda h, n: (h+1) % 8**(15-n) == 0)
    add("_firstOneIndex", "bit.log", ((1, M64),), lambda h: h.bit_length()-1)
    add("icaltime_leap_days", "date.leap", (YEAR, YEAR), calendar.leapdays)
    add("icaltime_is_leap_year", "date.leap", (YEAR,), lambda y: y % 4 == 0 if y <= 1752 else calendar.isleap(y))
    add("icalrecurrencetype_month_is_leap", "date.month", ((1, 8191),), lambda x: x//4096*4096)
    add("icalrecurrencetype_month_month", "date.month", ((1, 8191),), lambda x: x % 4096)

    add("ilog ov_ilog", "bit.length", (U32,), int.bit_length)
    add("oc_q57_to_q24", "fixed.round", ((-2**62, 2**62),), lambda x: (x+2**32)//2**33)
    add("icount", "bit.population", (U32,), int.bit_count)
    add("bitreverse", "bit.reverse", (U32,), lambda n: int(format(n, "032b")[::-1], 2))
    add("compute_gcd ma_gcf_u32 drmp3_gcf_u32", "math.gcd", (U32, U32), math.gcd)
    add("spx_ilog2", "bit.log", (U32,), lambda n: max(0, n.bit_length()-1))
    add("spx_ilog4", "bit.log4", (U32,), lambda n: max(0, n.bit_length()-1)//2)
    add("overflowsInt32", "size.width", (S64,), lambda x: not S32[0] <= x <= S32[1])
    add("calcGCD", "math.gcd", (S32, S32), math.gcd)
    for suffix in ("Y", "UV"):
        for conversion in ("LimitedToFull", "FullToLimited"):
            add("avif" + conversion + suffix, "video.range", ((8, 10, 12), (0, 4095)),
                partial(video_scale, luma=suffix == "Y", to_full=conversion == "LimitedToFull"))
    add("ma_next_power_of_2", "bit.nextpow", (U32,),
        lambda x: (2**(x-1).bit_length()) % 2**32 if x else 0)
    add("ma_clip_u8", "audio.clip", (S32,), lambda x: clip(x+128, 0, 255))
    add("ma_clip_s16", "audio.clip", (S32,), lambda x: clip(x, *S16))
    add("ma_clip_s24", "audio.clip", (S64,), lambda x: clip(x, *signed(24)))
    add("ma_slot_allocator_calculate_group_capacity", "math.ceilshift", (U32,), lambda n: ceil_ratio(n, 32))
    add("ma_calculate_buffer_size_in_milliseconds_from_frames", "audio.period", (U16, U16),
        lambda n, rate: ceil_ratio(n*1000, rate) if rate else 0)
    add("ma_calculate_buffer_size_in_frames_from_milliseconds", "audio.period", (U16, U16),
        lambda ms, rate: ms*rate//1000)
    add("ma_pcm_sample_u8_to_s16_no_scale", "audio.pcm", (U8,), lambda v: v-128)
    add("ma_rb__extract_offset_in_bytes", "audio.offset", (U32,), lambda v: v % 2**31)
    add("ma_rb__extract_offset_loop_flag", "audio.offset", (U32,), lambda v: v//2**31*2**31)
    add("ma_rb__construct_offset", "audio.offset", ((0, S32[1]), [0, 2**31]), lambda v, flag: v+flag)
    add("drwav__chunk_padding_size_riff", "align.offset", (U64,), lambda v: v % 2)
    add("drwav__chunk_padding_size_w64", "align.offset", (U64,), lambda v: v % 8)
    add("drwav__data_chunk_size_riff", "size.audio", (U64,), lambda v: min(M32, v))
    add("drwav__data_chunk_size_w64", "size.audio", ((0, M64-24),), lambda v: v+24)
    add("drflac__unsynchsafe_32", "audio.syncsafe", (U32,),
        lambda v: sum(x % 128 * 128**i for i, x in enumerate(v.to_bytes(4, "little"))))
    add("psf_isprint", "ascii.print", (ASCII,), lambda c: 32 <= c < 127)
    add("arith_shift_left", "math.leftshift", (S32, (0, 31)), lambda x, n: sign(x*2**n, 32))
    add("arith_shift_right", "math.floorshift", (S32, (0, 31)), lambda x, n: x//2**n)
    add("size_add_is_overflow", "size.add", (U64, U64), lambda n, m: n+m > M64)
    add("size_is_pow2", "bit.power2", (U64,), lambda n: n.bit_count() <= 1)
    add("u64_lz_bits", "bit.leading", ((1, M64),), lambda n: 64-n.bit_length())
    add("u64_tz_bits", "bit.trailing", ((1, M64),), lambda n: (n & -n).bit_length()-1)
    add("trailing_zero_bytes", "bit.zerobytes", (U32,),
        lambda n: 4-len(n.to_bytes(4, "little").lstrip(b"\x00")))
    add("FT_MulFix", "fixed.product", (S32, S32), lambda a, b: round_ratio(a*b, 65536))
    add("positive_mod", "signed.mod", (S64, (1, S64[1])), lambda x, y: x % y)
    add("timelib_valid_time", "time.valid", ((-2, 25), (-2, 61), (-2, 61)),
        lambda h, m, s: h in range(24) and m in range(60) and s in range(60))
    add("timelib_hms_to_seconds", "time.convert", ((0, 23), (0, 59), (0, 59)),
        lambda h, m, s: timedelta(hours=h, minutes=m, seconds=s).seconds)
    add("WebRtcSpl_DivU32U16", "math.division", (U32, U16), lambda n, d: n//d if d else M32)
    add("WebRtcSpl_DivW32W16", "math.division", (S32, S16), partial(signed_div, 32))
    add("WebRtcSpl_DivW32W16ResW16", "math.division", (S32, S16), partial(signed_div, 16))
    add("WebRtcSpl_DivResultInQ31", "fixed.division", ((-2**25, 2**25),)*2,
        lambda n, d: trunc_ratio(n*2**31, d) if abs(n) < abs(d) else None)
    add("WebRtcSpl_SatW32ToW16", "audio.clip", (S32,), lambda n: clip(n, *S16))
    add("WebRtcSpl_AddSatW32", "saturate.add", (S32, S32), lambda a, b: clip(a+b, *S32))
    add("WebRtcSpl_SubSatW32", "saturate.sub", (S32, S32), lambda a, b: clip(a-b, *S32))
    add("WebRtc_MulAccumW16", "audio.accumulate", (S16, S16, S32), lambda a, b, c: sign(a*b+c, 32))
    add("ulaw_to_linear", "audio.compand", (U8,), decode_ulaw)
    add("alaw_to_linear", "audio.compand", (U8,), decode_alaw)
    add("av_zero_extend_c", "scalar.extend", (U32, (0, 31)), lambda x, n: x % 2**n)
    add("bcd2uint", "decimal.bcd", (U8,), lambda x: int(f"{x:x}") if f"{x:x}".isdigit() else 0)
    add("av_compare_mod", "math.cyclic", (U64, U64, tuple(2**i for i in range(1, 63))),
        lambda a, b, m: (a-b+m//2-1) % m+1-m//2)
    add("MULH", "math.producthigh", (S32, S32), lambda a, b: (a*b)//2**32)
    add("UMULH", "math.producthigh", (U32, U32), lambda a, b: (a*b)//2**32)
    add("mid_pred", "math.median", (S32,)*3, lambda a, b, c: sorted((a, b, c))[1])
    add("utf8codepointsize", "unicode.length", (codepoint,),
        lambda n: len(chr(n).encode("utf8", "surrogatepass")))
    add("g_date_valid_day", "date.day", (U8,), lambda d: d in range(1, 32))
    add("g_bit_nth_lsf_impl", "bit.scan", (U64, (-2, 65)), partial(closest_bit, ascending=True))
    add("g_bit_nth_msf_impl", "bit.scan", (U64, (-2, 65)), partial(closest_bit, ascending=False))
    for width, char in zip((8, 16, 32, 64), "bhsd"):
        bounds = signed(width)
        add(f"simde_vqabs{char}_s{width}", "saturate.abs", (bounds,),
            lambda x, maximum=bounds[1]: min(abs(x), maximum))
        add(f"simde_vqneg{char}_s{width}", "saturate.negate", (bounds,),
            lambda x, maximum=bounds[1]: min(-x, maximum))
    for width in (8, 16):
        add(f"avg{width}", "scalar.average", (unsigned(width),)*2, lambda x, y: (x+y)//2)
        add(f"avg{width}r", "scalar.average", (unsigned(width),)*2, lambda x, y: round_ratio(x+y, 2))
        add(f"avg{width-1}", "scalar.average", (signed(width),)*2, lambda x, y: ceil_ratio(x, 2)+y//2)
    add("mod8", "scalar.mod8", (U8, (1, 255)), lambda a, m: a % m)
    add("addmod8", "scalar.mod8", (U8, U8, (1, 255)), lambda a, b, m: (a+b) % 256 % m)
    add("submod8", "scalar.mod8", (U8, U8, (1, 255)), lambda a, b, m: (a-b) % 256 % m)
    add("mul8", "scalar.product", (U8, U8), lambda x, y: (x*y) % 256)
    add("qmul8", "saturate.product", (U8, U8), lambda x, y: min(x*y, 255))
    add("scale8_video", "color.scale", (U8, U8), lambda a, b: (a*b)//256 + int(a*b > 0))
    add("uint32_log2", "bit.log", (U32,), lambda n: max(0, n.bit_length()-1))
    add("__isleap", "date.leap", (YEAR,), calendar.isleap)
    add("lv_text_unicode_to_iso8859_1", "unicode.latin", (codepoint,),
        lambda c: c if 0 <= c <= 255 else 32)
    add("bsr32", "bit.log", ((1, M32),), lambda n: n.bit_length()-1)
    add("clz32", "bit.leading", ((1, M32),), lambda n: 32-n.bit_length())
    add("ctz32", "bit.trailing", ((1, M32),), lambda n: (n & -n).bit_length()-1)
    add("count_set_bits", "bit.population", (U64,), int.bit_count)
    add("long_add_would_overflow", "size.signed", (S64, S64), lambda a, b: not S64[0] <= a+b <= S64[1])
    add("png_gamma_significant", "color.gamma", ((90000, 110000),), lambda n: abs(n-100000) > 5000)
    return table
