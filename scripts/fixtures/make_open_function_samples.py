#!/usr/bin/env python3
"""Prepare reviewed upstream integer definitions without building the upstream projects.

Reads an offline source cache, verifies the pinned bytes including notices,
and retains each upstream body. No pointer, state, or missing helper is
replaced by a guessed answer. The source and vectors are private P0 inputs.
"""
from __future__ import annotations

import argparse
from collections import Counter
from hashlib import sha256
import json
from math import prod
from pathlib import Path
from random import Random
import re

if __package__:
    from . import make_function_samples
    from .open_integer_cases import cases
else:
    import make_function_samples
    from open_integer_cases import cases


CATALOG = Path(__file__).with_name("open_integer_sources.json")
# LP64 scalar bindings only. Export, visibility and inline decorations are
# removed at the declaration boundary. Macros implementing arithmetic are
# read from pinned files below, not inferred from the symbol name.
TYPES = """typedef signed char int8_t;
typedef unsigned char uint8_t;
typedef short int16_t;
typedef unsigned short uint16_t;
typedef int int32_t;
typedef unsigned int uint32_t;
typedef long int64_t;
typedef unsigned long uint64_t;
typedef unsigned long size_t;
typedef _Bool bool;
#define true 1
#define false 0
#define NDEBUG 1
#define assert(x)
#define INT_MAX __INT_MAX__
#define INT_MIN (-__INT_MAX__-1)
"""
BINDINGS = {
    "timelib": "typedef long long timelib_sll;",
    "webrtc": "#define INT32_MIN INT_MIN\n#define INT32_MAX INT_MAX",
    "utf8.h": "typedef int32_t utf8_int32_t;",
    "glib": ("typedef int gint; typedef int gboolean; typedef unsigned long gulong;\n"
             "typedef uint8_t GDateDay;\n#define GLIB_SIZEOF_LONG 8\n#define G_UNLIKELY(x) (x)"),
    "FastLED": ("typedef uint8_t fract8;\n" +
                "\n".join(f"#define {op}_C 1" for op in
                          ("AVG8", "AVG8R", "AVG16", "AVG16R", "AVG7", "AVG15", "MUL8", "QMUL8", "SCALE8"))),
    "xz": ("#define TUKLIB_GNUC_REQ(major, minor) 0\n"
           "#define UINT_MAX __UINT32_MAX__\n#define UINT32_MAX __UINT32_MAX__"),
    "libpng": "typedef int32_t png_fixed_point;",
    "wren": "#define ASSERT(condition, message)\n#define UINT32_MAX __UINT32_MAX__",
    "h3": "typedef uint64_t H3Index;",
    "theora": "typedef int32_t ogg_int32_t; typedef int64_t ogg_int64_t;",
    "vorbis": "typedef uint32_t ogg_uint32_t;",
    "speexdsp": "typedef int16_t spx_int16_t; typedef int32_t spx_int32_t; typedef uint32_t spx_uint32_t;",
    "libavif": "typedef int avifBool;\n#define INT32_MIN INT_MIN\n#define INT32_MAX INT_MAX",
    "miniaudio": ("typedef uint8_t ma_uint8; typedef uint32_t ma_uint32;\n"
                  "typedef int16_t ma_int16; typedef int32_t ma_int32; typedef int64_t ma_int64;"),
    "dr_libs": ("typedef unsigned long long drwav_uint64; typedef unsigned drwav_uint32;\n"
                "typedef unsigned drflac_uint32; typedef unsigned drmp3_uint32;"),
    "duktape": ("typedef int duk_small_int_t; typedef int duk_codepoint_t;\n"
                "typedef unsigned duk_ucodepoint_t; typedef __UINT_FAST32_TYPE__ duk_uint_fast32_t;"),
    "yyjson": ("typedef size_t usize; typedef uint64_t u64; typedef uint32_t u32;\n"
               "#define GCC_HAS_CLZLL 1\n#define GCC_HAS_CTZLL 1"),
    # This header checks __arm64__, not __aarch64__.
    "lzfse": ("#if defined(__x86_64__) || defined(__arm64__)\ntypedef int64_t lzvn_offset;\n"
              "#else\ntypedef int32_t lzvn_offset;\n#endif"),
    "utf8proc": "typedef bool utf8proc_bool; typedef int utf8proc_int32_t; typedef unsigned utf8proc_uint32_t;",
    "libfixmath": "typedef int fix16_t;\n#define fix16_one 65536\n#define fix16_overflow INT_MIN",
    "zstd": ("typedef uint16_t U16; typedef uint32_t U32; typedef uint64_t U64;\n"
             "typedef size_t BitContainerType;"),
    "berkeley-softfloat-3": "\n".join(
        f"typedef __UINT_FAST{n}_TYPE__ uint_fast{n}_t;" for n in (8, 16, 32, 64)),
    "libvpx": "typedef uint8_t vpx_prob; typedef char ENTROPY_CONTEXT;",
    "jerryscript": ("typedef uint16_t ecma_char_t; typedef uint32_t lit_code_point_t;\n"
                    "#define JERRY_ASSERT(x)"),
    "quickjs": "typedef int BOOL;",
    "lua": "typedef long long lua_Integer;",
    "simde": ("#define HEDLEY_STATIC_CAST(T, expr) ((T) (expr))\n" +
              "\n".join(f"#define INT{n}_MAX __INT{n}_MAX__\n#define INT{n}_MIN (-INT{n}_MAX-1)"
                        for n in (8, 16, 32, 64))),
    "zlib": "typedef unsigned long uLong;",
    "nuttx": "typedef long time_t;",
    "freetype": ("typedef long FT_Fixed; typedef int FT_Int; typedef uint32_t FT_UInt32; typedef int64_t FT_Int64;\n"
                 "typedef long FT_Long; typedef unsigned long FT_ULong;\n"
                 "#define FT_EXPORT_DEF(T) T\n#define FT_BASE_DEF(T) T"),
    "musl": "typedef unsigned int wint_t;",
    "libjpeg-turbo": "#define GLOBAL(T) T",
    "SDL": "typedef unsigned int Uint32;",
    "littlefs": "#define LFS_NO_INTRINSICS 1",
    "llvm-project": ("typedef int32_t si_int; typedef uint32_t su_int;\n"
                     "typedef int64_t di_int; typedef uint64_t du_int;"),
    "micropython": "typedef long mp_int_t; typedef unsigned long mp_uint_t;",
    "stb": "typedef uint8_t stbi_uc; typedef uint16_t stbi__uint16;",
    "cpython": ("#define LONG_MAX __LONG_MAX__\n#define LONG_MIN (-LONG_MAX-1)\n"
                "#define _Py__has_builtin(x) __has_builtin(x)\n#define SIZEOF_INT 4\n"
                "#define Py_BUILD_ASSERT(c) _Static_assert(c, \"unexpected type width\")"),
    "openjpeg": ("typedef int OPJ_INT32; typedef unsigned OPJ_UINT32;\n"
                 "typedef long OPJ_INT64; typedef unsigned long OPJ_UINT64;"),
    "libwebp": "#define YUV_FIX 16\n#define YUV_FIX2 6\n#define YUV_MASK2 ((256 << YUV_FIX2) - 1)",
    "flac": "typedef uint64_t FLAC__uint64;\n#define FLAC__ASSERT(x)",
    "opus": "typedef int opus_int; typedef int32_t opus_int32; typedef uint32_t opus_uint32;",
    "zephyr": "typedef long time_t;\n#define __ASSERT_NO_MSG(x)",
}
DECORATIONS = set("""
    __inline av_always_inline av_const utf8_constexpr14_impl LIB8STATIC_ALWAYS_INLINE LIB8STATIC
    HEDLEY_DIAGNOSTIC_PUSH SIMDE_DISABLE_UNWANTED_DIAGNOSTICS SIMDE_BEGIN_DECLS_ SIMDE_FUNCTION_ATTRIBUTES
    MA_INLINE MA_API DRWAV_PRIVATE DRFLAC_INLINE DRMP3_INLINE ALWAYS_INLINE DUK_INTERNAL static_inline
    ZEXPORT HEDLEY_INLINE __STATIC_FORCEINLINE FORCE_INLINE_TEMPLATE
    static inline UTF8PROC_DLLEXPORT MEM_STATIC SOKOL_API_IMPL _SOKOL_PRIVATE BROTLI_INLINE
    TU_ATTR_ALWAYS_INLINE FASTCALL SDL_FORCE_INLINE COMPILER_RT_ABI LV_ATTRIBUTE_FAST_MEM
    stbi_inline INLINE WEBP_INLINE WEBP_UBSAN_IGNORE_UNSIGNED_OVERFLOW OPUS_INLINE
""".split())
MACROS = {
    "timelib": ["SECS_PER_HOUR"],
    "webrtc": ["ULAW_BIAS", "ALAW_AMI_MASK"],
    "FFmpeg": ["MUL64"],
    "glib": ["G_DATE_BAD_DAY"],
    "libpng": ["PNG_FP_1", "PNG_GAMMA_THRESHOLD_FIXED"],
    "libical": ["LEAP_MONTH"],
    "theora": ["OC_MAXI", "OC_MINI", "OC_CLAMPI"],
    "libavif": ["AVIF_CLAMP", "LIMITED_TO_FULL", "FULL_TO_LIMITED"],
    "miniaudio": ["ma_max", "ma_min", "ma_clamp"],
    "esp-idf": ["RTC_CLK_CAL_FRACT"],
    "libvpx": ["ROUND_POWER_OF_TWO", "MIN_TILE_WIDTH_B64", "MAX_TILE_WIDTH_B64"],
    "jerryscript": """
        LIT_CHAR_LF LIT_CHAR_CR LIT_CHAR_LS LIT_CHAR_PS LIT_CHAR_SP LIT_CHAR_UNDERSCORE
        LIT_CHAR_0 LIT_CHAR_1 LIT_CHAR_7 LIT_CHAR_9 LIT_CHAR_UPPERCASE_A LIT_CHAR_UPPERCASE_Z
        LIT_CHAR_LOWERCASE_A LIT_CHAR_LOWERCASE_Z LIT_CHAR_LOWERCASE_F
        LIT_CHAR_ASCII_DIGITS_BEGIN LIT_CHAR_ASCII_DIGITS_END LIT_CHAR_ASCII_OCTAL_DIGITS_BEGIN
        LIT_CHAR_ASCII_OCTAL_DIGITS_END LIT_CHAR_ASCII_LOWERCASE_LETTERS_BEGIN
        LIT_CHAR_ASCII_LOWERCASE_LETTERS_END LIT_CHAR_ASCII_UPPERCASE_LETTERS_BEGIN
        LIT_CHAR_ASCII_UPPERCASE_LETTERS_END LIT_CHAR_ASCII_LOWERCASE_LETTERS_HEX_BEGIN
        LIT_CHAR_ASCII_LOWERCASE_LETTERS_HEX_END LEXER_TO_ASCII_LOWERCASE
        LIT_UTF8_2_BYTE_CODE_POINT_MIN LIT_UTF8_3_BYTE_CODE_POINT_MIN LIT_UTF8_4_BYTE_CODE_POINT_MIN
        LIT_UTF16_HIGH_SURROGATE_MIN LIT_UTF16_HIGH_SURROGATE_MAX LIT_UTF16_LOW_SURROGATE_MIN
        LIT_UTF16_LOW_SURROGATE_MAX LIT_UTF16_BITS_IN_SURROGATE LIT_UTF16_FIRST_SURROGATE_CODE_POINT
    """.split(),
    "lua": ["cast", "cast_int"],
    "CMSIS-NN": ["NN_Q31_MIN", "NN_Q31_MAX"],
    "lvgl": ["LV_ABS"],
    "zstd": ["ZSTD_MINMATCH_MIN", "ZSTD_BLOCKSIZE_MAX_MIN"],
    "freetype": ["ADD_LONG"],
    "tinyusb": ["TU_DIV_CEIL", "TU_BIT", "TU_U16_LOW", "TU_U16_HIGH",
                "TU_U32_BYTE0", "TU_U32_BYTE1", "TU_U32_BYTE2", "TU_U32_BYTE3"],
    "lz4": ["LZ4_COMPRESSBOUND", "LZ4_DECODER_RING_BUFFER_SIZE", "LZ4_MAX_INPUT_SIZE"],
    "zephyr": ["IS_POWER_OF_TWO"],
}


def digest(data):
    return sha256(data).hexdigest()


def bindings(repo, files):
    lines = [TYPES, BINDINGS.get(repo, "")]
    for name in MACROS.get(repo, []):
        found = set()
        for path, raw in files.items():
            if path.endswith((".h", ".c", ".h.prebuilt")):
                joined = raw.decode("latin1").replace("\\\r\n", " ").replace("\\\n", " ")
                found.update(re.findall(r"^#\s*define\s+" + name + r"\b[^\n]*", joined, re.M))
        if len(found) != 1:
            raise ValueError(f"{repo}: expected one definition of {name}")
        lines.append(found.pop())
    return "\n".join(lines) + "\n"


def extracted(raw, first, last, symbol):
    fragment = b"".join(raw.splitlines(keepends=True)[first-1:last])
    head, brace, tail = fragment.partition(b"{")
    if (not brace or not re.search(rb"\b" + re.escape(symbol.encode()) + rb"\s*\(", head)
            or not re.search(rb"}\s*(?:/\*[^*]*\*/\s*)?\Z", tail)
            or re.search(rb"^\s*#\s*(include|pragma|embed)", fragment, re.M)):
        raise ValueError("invalid pinned definition for " + symbol)
    header = re.sub(r"\b\w+\b", lambda m: "" if m[0] in DECORATIONS else m[0], head.decode("ascii"))
    return b"__attribute__((noinline, used)) " + header.strip().encode() + b" " + brace + tail, digest(fragment)


def interval(d):
    return isinstance(d, tuple) and len(d) == 2


def column(d):
    if interval(d):
        lo, hi = d
        interesting = [lo, hi, 0, -1, 1, lo+1, hi-1, 9, 10, 13, 16, 31, 32, 33, 48, 49, 57, 64,
                       65, 90, 97, 122, 126, 127, 128, 255, 256, 1900, 2000, 2024, 0xd7ff, 0xd800,
                       0xdbff, 0xdc00, 0xdfff, 0xe000, 0x2028, 0x2029, 0x10ffff, 0x110000, 0xfff9,
                       0x7e000000, 8 << 56, (9 << 56)-1, 0x7c00, 0x7e00, 0x8000, 0xfc00, 0xfe00]
        interesting += [sign * (2**i + offset) for i in (8, 15, 16, 31, 32, 47, 63)
                        for sign in (1, -1) for offset in (-1, 0, 1)]
        return list(dict.fromkeys(x for x in interesting if lo <= x <= hi))
    return [d[0], d[-1], *d[1:-1]]


def vectors(name, case):
    """Use a finite input domain and independent, deterministic expectations."""
    _, domains, oracle = case
    rng = Random(int(digest(("neverd/open/v1/"+name).encode()), 16))
    edges = [column(d) for d in domains]
    count = min(64, prod((d[1]-d[0]+1 if interval(d) else len(d)) for d in domains)//2)
    if count < 32:
        raise ValueError(f"{name}: fewer than 64 distinct inputs")
    rows = {}
    for i in range(5000):
        if i < min(54, count):
            args = tuple(e[(i*(2*j+1)+j) % len(e)] for j, e in enumerate(edges))
        else:
            args = tuple(rng.choice(e) if rng.randrange(4) == 0 else
                         (rng.randint(*d) if interval(d) else rng.choice(d))
                         for d, e in zip(domains, edges))
        if args in rows:
            continue
        if name in ("mp_small_int_modulo", "mp_small_int_floor_divide", "DivRound") and not args[1]:
            continue
        if name in ("opj_int_clamp", "opj_int64_clamp") and args[1] > args[2]:
            continue
        value = oracle(*args)
        if value is None:
            continue
        if type(value) not in (int, bool):
            raise ValueError(f"{name}: invalid oracle result")
        rows[args] = {"args": list(args), "expected": int(value)}
        if len(rows) == count*2:
            break
    if len(rows) != count*2 or len({v["expected"] for v in rows.values()}) < 2:
        raise ValueError(f"{name}: inadequate vector diversity")
    items = list(rows.values())
    # Distribute rare return classes across both suites. In particular, +0
    # and -0 are the only two binary16 encodings for which isfp16zero is true.
    if len({row["expected"] for row in items}) <= 8:
        items.sort(key=lambda row: row["expected"])
    items = items[::2] + items[1::2]
    suites = {"primary": items[:count], "replay": items[count:]}
    if any(len({v["expected"] for v in suite}) < 2 for suite in suites.values()):
        raise ValueError(f"{name}: constant outcome suite")
    return suites


def partition(plan, catalog, symbols, allow_training):
    if plan is None:
        return {name: "regression" for name in catalog}, {}
    if (not isinstance(plan, dict) or set(plan) != {"catalog", "projects", "quarantine"}
            or plan["catalog"] != digest(CATALOG.read_bytes())):
        raise ValueError("partition does not match the reviewed catalog")
    splits, quarantine = plan["projects"], plan["quarantine"]
    if (not isinstance(splits, dict) or set(splits) != set(catalog)
            or not all(s in ("train", "valid", "test", "regression") for s in splits.values())):
        raise ValueError("partition must cover exactly the reviewed projects")
    if (not isinstance(quarantine, dict) or set(quarantine) - symbols
            or not all(isinstance(reason, str) and reason.strip() for reason in quarantine.values())):
        raise ValueError("quarantine needs reviewed symbols and nonempty reasons")
    if "train" in splits.values() and not allow_training:
        raise ValueError("review notices and permissions before using --allow-training")
    return splits, quarantine


def generate(cache, output, plan=None, *, allow_training=False, with_fixtures=False):
    catalog = json.loads(CATALOG.read_text())
    table = cases()
    splits, quarantine = partition(plan, catalog, table.keys(), allow_training)
    if with_fixtures and not (plan and allow_training):
        raise ValueError("the extended fixture split requires --partition and --allow-training")
    output.mkdir(parents=True, exist_ok=False)
    units, seen = [], set()

    def write(path, data):
        local = output / path
        local.parent.mkdir(parents=True, exist_ok=True)
        with local.open("xb") as out:
            out.write(data)
        return dict(path=path, sha256=digest(data))

    for project, record in catalog.items():
        files = {}
        for path, sha in record["files"].items():
            raw = (cache / project / path).read_bytes()
            if digest(raw) != sha:
                raise ValueError("unreviewed source or notice: " + project + "/" + path)
            files[path] = raw
        if not record["notices"] or not all(f in files for f in record["notices"]):
            raise ValueError("missing attribution for " + project)
        # Retain verbatim file-level notices, complete originals and headers
        # privately, separate from model input and anonymous answers.
        for path, data in files.items():
            write("upstream/" + project + "/" + path, data)
        repo = project.split("/")[1]
        prefix = f"https://github.com/{project}/blob/{record['revision']}/"
        notes = (f"// Modified for standalone LP64 checks: linkage, inlining, isolated headers.\n"
                 f"// Original files and notices: upstream/{project}/\n")
        code = (notes + bindings(repo, files)).encode()
        checks, families, origin = {}, {}, {}
        for path, spans in record["slices"].items():
            for name, (first, last) in spans.items():
                if name in seen:
                    raise ValueError("ambiguous reviewed symbol: " + name)
                seen.add(name)
                if name in quarantine:
                    continue
                definition, sha = extracted(files[path], first, last, name)
                code += b"\n" + definition + b"\n"
                checks[name] = vectors(name, table[name])
                families[name] = table[name][0]
                origin[name] = dict(path=path, first=first, last=last, sha256=sha,
                                    url=f"{prefix}{path}#L{first}-L{last}")
        if not origin:
            continue
        uid = project.replace("/", "-")
        split = splits[project]
        units.append(dict(id=uid, project=project, revision=record["revision"], family=uid,
                          license=record["license"], profile="integer-lp64", families=families,
                          usage="training" if split == "train" else "evaluation", split=split,
                          source_url=prefix + next(iter(record["slices"])), origin=origin,
                          upstream=record["files"], notices=record["notices"],
                          source=write(uid+".c", code),
                          vectors=write(uid+".json", (json.dumps(checks, sort_keys=True)+"\n").encode())))
    if table.keys() != seen:
        raise ValueError("case definitions and reviewed sources differ")
    spec = dict(schema="neverd.function.sources.v1", units=units, catalog=digest(CATALOG.read_bytes()),
                generator=digest(Path(__file__).read_bytes()),
                oracles=digest(Path(__file__).with_name("open_integer_cases.py").read_bytes()))
    result = dict(projects=len(units), functions=len(seen)-len(quarantine), quarantined=len(quarantine),
                  families=len({table[name][0] for name in seen if name not in quarantine}),
                  projects_by_split=dict(Counter(u["split"] for u in units)))
    if plan:
        spec["partition"] = plan
    if with_fixtures:
        folder = output / "fixtures"
        make_function_samples.generate(folder, extended=True)
        extra = json.loads((folder / "spec.json").read_text())["units"]
        for unit in extra:
            for field in ("source", "vectors"):
                unit[field]["path"] = "fixtures/" + unit[field]["path"]
        units.extend(extra)
        spec["fixture_generator"] = digest(Path(make_function_samples.__file__).read_bytes())
        result["additional_fixture_units"] = len(extra)
    write("spec.json", (json.dumps(spec, indent=2, sort_keys=True)+"\n").encode())
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache", type=Path, required=True, help="reviewed <owner>/<repo>/<path> files")
    parser.add_argument("--output-dir", type=Path, required=True)
    parser.add_argument("--partition", type=Path, help="frozen project splits and source exclusions")
    parser.add_argument("--allow-training", action="store_true", help="confirm train permissions were reviewed")
    parser.add_argument("--with-fixtures", action="store_true", help="also check the existing extended split")
    args = parser.parse_args()
    try:
        plan = json.loads(args.partition.read_text()) if args.partition else None
        result = generate(args.cache, args.output_dir, plan, allow_training=args.allow_training,
                          with_fixtures=args.with_fixtures)
        print(json.dumps(result, sort_keys=True))
    except (OSError, KeyError, ValueError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
