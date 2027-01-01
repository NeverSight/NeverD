# SPDX-License-Identifier: GPL-3.0-only
# Zenella v2.2.0 by Kaya Ercihan; see NOTICE.
# Modified 2026-12-31 by NeverD contributors: extract only the opcode and bitfield tables.
ZEN_OPCODE_ENUM = {
    # Opcodes whose meaning depends on the instruction class
    "AMD_ZEN_UOP_LD_ST_00":        0x00,
    # LdStOp resolves to a concrete LD/ST by the ldst bit (bit45). Synthetic values (>0xFF)
    # never collide with the 8-bit [47:55] opcode slice used by RegOps; the 16-bit-wide enum
    # holds them fine. A LdStOp is identified by class (bits 59..61), not by these values.
    "AMD_ZEN_LD":                  0x100,
    "AMD_ZEN_ST":                  0x101,
    "AMD_ZEN_BR_JMP":              0x05,

    # RegOp and RegX opcodes
    "AMD_ZEN_REG_NSUB":             0x19,
    "AMD_ZEN_REG_AND":              0x30,
    "AMD_ZEN_REG_SHL":              0x40,
    "AMD_ZEN_REG_BLL":              0x41,
    "AMD_ZEN_REG_ROL":              0x42,
    "AMD_ZEN_REG_RLC":              0x44,
    "AMD_ZEN_REG_RRD":              0x46,
    "AMD_ZEN_REG_SRC":              0x47,
    "AMD_ZEN_REG_SHR":              0x48,
    "AMD_ZEN_REG_ROR":              0x4A,
    "AMD_ZEN_REG_RRC":              0x4C,
    "AMD_ZEN_REG_SRD":              0x4F,
    "AMD_ZEN_REG_SUB":              0x50,
    "AMD_ZEN_REG_SBB":              0x52,
    "AMD_ZEN_REG_NADD":             0x55,
    "AMD_ZEN_REG_ADD2":             0x5C,
    "AMD_ZEN_REG_ADC":              0x5D,
    "AMD_ZEN_REG_ADD3":             0x5E,
    "AMD_ZEN_REG_ADD":              0x5F,
    "AMD_ZEN_REG_VZEROUPPER_64B":   0x6F,
    "AMD_ZEN_REG_POPCNT":           0x70,
    "AMD_ZEN_REG_SBIT":             0x72,
    "AMD_ZEN_REG_VZEROUPPER_32B":   0x7F,
    "AMD_ZEN_REG_MOV2":             0x93,
    "AMD_ZEN_REG_MOV_SREG":         0xA0,
    "AMD_ZEN_REG_BSWAP":            0xA9,
    "AMD_ZEN_REG_XOR":              0xB5,
    "AMD_ZEN_REG_OR":               0xBE,
    "AMD_ZEN_REG_SRC_CF_CANDIDATE": 0x47,

    # Confirmed by the dynamic ISA differential testing (microcode-isa.md): register
    # 3-operand functions not previously tagged. Values are the 8-bit [47:55] slice.
    "AMD_ZEN_REG_SUB2":             0x25,
    "AMD_ZEN_REG_AND2":             0x34,
    "AMD_ZEN_REG_ROL1":             0x43,
    "AMD_ZEN_REG_MOVA":             0x4D,
    "AMD_ZEN_REG_SAR":              0x4E,
    "AMD_ZEN_REG_SUBB":             0x51,
    "AMD_ZEN_REG_RSUB":             0x54,
    "AMD_ZEN_REG_RSBB":             0x56,
    "AMD_ZEN_REG_LZCNT":            0x73,
    "AMD_ZEN_REG_MOVXY_A":          0x90,
    "AMD_ZEN_REG_MOVXY_B":          0x91,
    "AMD_ZEN_REG_MOVXY_CF":         0x92,
    "AMD_ZEN_REG_MOVXY_Z":          0x94,
    "AMD_ZEN_REG_MOVXY_NZ":         0x95,
    "AMD_ZEN_REG_MOVXY_Z2":         0x96,
    "AMD_ZEN_REG_MOVXY_NZ2":        0x97,
    "AMD_ZEN_REG_LAND":             0xB0,
    "AMD_ZEN_REG_ANDN":             0xB1,
    "AMD_ZEN_REG_ANDN2":            0xB3,
    "AMD_ZEN_REG_MOVB6":            0xB6,
    "AMD_ZEN_REG_MOVB":             0xC2,
    "AMD_ZEN_REG_MOVD0":            0xD0,

    # SpecOp opcode
    "AMD_ZEN_SPEC_NOP":             0xFF,

    "AMD_ZEN_TYPE5_READ":           0xDE,
}

# Absolute little-endian bit positions; preserved from the supplied Zenella mapping.
ZEN5_UOP_FIELDS = (
    ("imm16", 0, 16), ("imm_flags", 16, 5), ("rt", 21, 5),
    ("rs", 26, 5), ("rd", 31, 5), ("flags", 36, 6),
    ("size", 42, 3), ("load", 45, 1), ("store", 46, 1),
    ("opcode", 47, 8), ("mid", 55, 4), ("exec_unit", 59, 3),
    ("hi", 62, 2),
)
