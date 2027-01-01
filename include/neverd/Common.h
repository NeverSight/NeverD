//===- Common.h - Common types and constants -----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// This file defines fundamental types, enumerations, and data structures
/// shared across the entire NeverD decompiler framework.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_COMMON_H
#define NEVERD_COMMON_H

#include "neverd/ReleaseIdentity.h"

#include "llvm/ADT/StringExtras.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace neverd {

inline constexpr const char *ProjectName = "NeverD";
inline constexpr const char *VersionString = "3389.0.1";
inline constexpr const char *ModuleName = "neverd_output";

using va_t = uint64_t;
constexpr va_t InvalidVA = ~va_t(0);
inline constexpr unsigned kBitsPerByte = 8;

/// Default prefix for auto-generated function symbols (e.g. "sub_1234").
inline constexpr llvm::StringLiteral kAutoFuncPrefix("sub_");

/// The EVM analyzer's spelling of the same idea, used for a contract function
/// the dispatcher exposes under a selector no known signature hashes to
/// (e.g. "func_a9059cbb").  Kept here rather than shared with
/// evm::kRecoveredFunctionPrefix so this header stays free of target headers.
inline constexpr llvm::StringLiteral kAutoFuncPrefixEVM("func_");

/// Ranked origins of a function name, ordered weakest to strongest.  Every
/// source that can name a function agrees on this order, so a weaker source
/// never displaces what a stronger one already said:
///
///   Synthesized  NeverD had nothing to go on and minted `sub_<va>`.
///   Analysis     A guess NeverD derived from the code — a FLIRT signature
///                hit, a personality-routine classification, a thunk that
///                borrows its target's name.
///   Stated       The image or a companion file said so: symbol table,
///                exports, DWARF, PDB, or a linker MAP.
///   User         An explicit rename, which overrides everything.
///
/// \sa isSynthesizedFuncName
enum class NameOrigin { Synthesized, Analysis, Stated, User };

/// Recognize the conventional spelling of an unnamed function. This is a
/// formatting query, not identity evidence: use the producer's NameOrigin
/// before replacing a name. A symbol table can state sub_1234 verbatim.
///
/// A placeholder is a prefix followed by the hex that identifies it and
/// nothing else, which is what every mint site produces.  Requiring the exact
/// shape keeps a binary that genuinely exports `sub_total` or `func_ptr` from
/// having its own name treated as up for grabs.
/// MSVC RTTI `TypeDescriptor` name (`.?AVInner@Outer@Ns@@`) →
/// `Ns::Outer::Inner`. Templates and other non-identifier decorations stay
/// empty so callers can keep the raw string rather than invent a spelling.
inline std::string msvcRttiTypeSpelling(llvm::StringRef Raw) {
  if (Raw.starts_with(".?AV") || Raw.starts_with(".?AU") ||
      Raw.starts_with(".?AT"))
    Raw = Raw.drop_front(4);
  else if (Raw.starts_with(".?AW4"))
    Raw = Raw.drop_front(5);
  else
    return {};
  std::vector<llvm::StringRef> Parts;
  while (!Raw.empty()) {
    const size_t At = Raw.find('@');
    const llvm::StringRef Part =
        At == llvm::StringRef::npos ? Raw : Raw.take_front(At);
    if (Part.empty())
      break;
    const unsigned char Front = static_cast<unsigned char>(Part.front());
    if (Front == '?' || (Front >= '0' && Front <= '9'))
      return {};
    bool Ident = true;
    for (unsigned char Ch : Part.bytes()) {
      if (!((Ch >= 'a' && Ch <= 'z') || (Ch >= 'A' && Ch <= 'Z') ||
            (Ch >= '0' && Ch <= '9') || Ch == '_')) {
        Ident = false;
        break;
      }
    }
    if (!Ident)
      return {};
    Parts.push_back(Part);
    if (At == llvm::StringRef::npos)
      break;
    Raw = Raw.drop_front(At + 1);
  }
  if (Parts.empty())
    return {};
  std::string Out;
  for (size_t I = Parts.size(); I > 0; --I) {
    if (!Out.empty())
      Out += "::";
    Out += Parts[I - 1];
  }
  return Out;
}

/// LF_CLASS/STRUCT display name without template arguments.
/// `ATL::CStringT<wchar_t, ...>` → `ATL::CStringT`. Nested members after a
/// template (`ATL::CAtlMap<...>::CNode`) stay `ATL::CAtlMap::CNode` so
/// `cNamedTypeSpelling` can keep `CNode`. Cutting at the first `<` used
/// to leave `ATL::CAtlMap` and type map-node pointers as `CAtlMap*`.
/// Invalid ident parts stay empty so a decoration is not a type spelling.
inline std::string msvcUdtDisplayName(llvm::StringRef Name) {
  auto TemplateStem = [](llvm::StringRef Raw) -> std::string {
    Raw.consume_front(".?AV");
    Raw.consume_front(".?AU");
    Raw.consume_front(".?AT");
    if (!Raw.consume_front("?$"))
      return {};
    const size_t At = Raw.find('@');
    if (At == llvm::StringRef::npos || At == 0)
      return {};
    const llvm::StringRef Ident = Raw.take_front(At);
    if (!((Ident.front() >= 'A' && Ident.front() <= 'Z') ||
          (Ident.front() >= 'a' && Ident.front() <= 'z') ||
          Ident.front() == '_'))
      return {};
    for (unsigned char Ch : Ident.bytes()) {
      if (!((Ch >= 'a' && Ch <= 'z') || (Ch >= 'A' && Ch <= 'Z') ||
            (Ch >= '0' && Ch <= '9') || Ch == '_'))
        return {};
    }
    return Ident.str();
  };
  if (const std::string Stem = TemplateStem(Name); !Stem.empty())
    return Stem;
  std::string Buf;
  Buf.reserve(Name.size());
  unsigned Depth = 0;
  for (unsigned char Ch : Name.bytes()) {
    if (Ch == '<') {
      ++Depth;
      continue;
    }
    if (Ch == '>') {
      if (Depth)
        --Depth;
      continue;
    }
    if (Depth == 0)
      Buf.push_back(static_cast<char>(Ch));
  }
  llvm::StringRef Stripped = Buf;
  if (Stripped.empty())
    return {};
  llvm::StringRef Rest = Stripped;
  while (!Rest.empty()) {
    const size_t Sep = Rest.find("::");
    const llvm::StringRef Part =
        Sep == llvm::StringRef::npos ? Rest : Rest.take_front(Sep);
    if (Part.empty())
      return {};
    const unsigned char Front = static_cast<unsigned char>(Part.front());
    if (Front == '?' || (Front >= '0' && Front <= '9'))
      return {};
    for (unsigned char Ch : Part.bytes()) {
      if (!((Ch >= 'a' && Ch <= 'z') || (Ch >= 'A' && Ch <= 'Z') ||
            (Ch >= '0' && Ch <= '9') || Ch == '_'))
        return {};
    }
    if (Sep == llvm::StringRef::npos)
      break;
    Rest = Rest.drop_front(Sep + 2);
  }
  return Stripped.str();
}

inline bool isSynthesizedFuncName(llvm::StringRef Name) {
  if (Name.empty())
    return true;
  if (!Name.consume_front(kAutoFuncPrefix) &&
      !Name.consume_front(kAutoFuncPrefixEVM))
    return false;
  if (Name.empty())
    return false;
  for (char C : Name)
    if (!llvm::isHexDigit(C))
      return false;
  return true;
}

/// Names of the synthetic frame-setup block and the initial stack-pointer value
/// the LLVM emitter materializes for a lifted function.  The optimizer keys
/// frame-pointer recovery (fixLiftedStackPointers) off these names, so the
/// emitter (producer) and the pipeline (consumer) must agree on the spelling.
inline constexpr llvm::StringLiteral kFrameSetupBlock("frame_setup");
inline constexpr llvm::StringLiteral kRspInitValue("rsp_init");

/// Prefix for auto-generated TLS callback symbols.
inline constexpr llvm::StringLiteral kTLSCallbackPrefix("TlsCallback_");

/// Prefix for ordinal-only import symbols.
inline constexpr llvm::StringLiteral kOrdinalPrefix("ord_");

/// Default module name for imports without a library name.
inline constexpr llvm::StringLiteral kExternModule("extern");

/// Prefix for unnamed ELF PT_LOAD segments.
inline constexpr llvm::StringLiteral kLoadSegmentPrefix("LOAD_");

/// Suffix appended to delay-load DLL names.
inline constexpr llvm::StringLiteral kDelayImportSuffix(" [delay]");

/// Prefix for ELF build-id stored in DynInfo.PDBPath.
inline constexpr llvm::StringLiteral kBuildIdPrefix("build-id:");

/// Prefix for synthesized global data symbols that encode original VA.
/// Used to produce relocatable references instead of absolute addresses.
inline constexpr llvm::StringLiteral kNdDataPrefix("__nd_data_");

/// Default synthetic code section appended by patch-mode rewriters (ELF/COFF).
inline constexpr llvm::StringLiteral kNdTextSection(".ndtext");
/// Mach-O spelling of \c kNdTextSection.
inline constexpr llvm::StringLiteral kNdTextSectionMachO("__ndtext");

/// Stable names shared by the EVM loader, generic image model, and public API.
/// Protocol-only constants remain in neverd/evm/EVMConstants.h.
inline constexpr llvm::StringLiteral kEVMArchName("evm");
inline constexpr llvm::StringLiteral kEVMFormatName("EVM");
inline constexpr llvm::StringLiteral kEVMCodeSegmentName("EVM_CODE");
inline constexpr llvm::StringLiteral kEVMCodeSectionName(".evm.code");
inline constexpr llvm::StringLiteral kEVMEntrySymbolName("evm_entry");

/// Stable SBF architecture name shared by the loader and public API.  Solana
/// protocol constants live in neverd/sbf/SBFConstants.h.
inline constexpr llvm::StringLiteral kSBFArchName("sbf");

/// Prefix for synthesized function-pointer dispatch tables recovered from a
/// `.data.rel.ro` code-pointer array (callback table / vtable / threaded
/// dispatch).  Each entry is `ptrtoint @func`, so the recompiled object's
/// indirect call reaches the recompiled function rather than the stale
/// original VA (which points nowhere after relinking).
/// A `.bytes` suffix names a relocation-free subrange of that storage used by
/// finite direct accesses. Single-function C declares either form as original
/// image storage rather than defining a private snapshot.
inline constexpr llvm::StringLiteral kNdCodePtrPrefix("__nd_codeptr_");

/// Build the canonical `__nd_data_<hex VA>` symbol name that encodes an
/// absolute in-image address as a relocatable (symbol) reference. The rewrite
/// backend's address-model `resolve` callback maps it back to \p VA, letting
/// codegen emit PC-relative addressing instead of an ASLR-fragile absolute
/// constant.
inline std::string makeNdDataSymbol(va_t VA) {
  return (kNdDataPrefix + llvm::utohexstr(VA)).str();
}

/// Inverse of makeNdDataSymbol(): parse a `__nd_data_<hex>` symbol back to its
/// VA. Tolerates the Mach-O global-symbol underscore mangling (`_` + prefix)
/// and a trailing section suffix (`.data` / `.bss` / `.rodata`).
inline std::optional<va_t> parseNdDataSymbol(llvm::StringRef Name) {
  if (!Name.consume_front(kNdDataPrefix)) {
    if (!(Name.consume_front("_") && Name.consume_front(kNdDataPrefix)))
      return std::nullopt;
  }
  Name = Name.take_front(Name.find('.'));
  va_t VA = 0;
  if (Name.getAsInteger(16, VA))
    return std::nullopt;
  return VA;
}

/// Parse a `__nd_codeptr_<hex>` symbol back to its run-start VA. Tolerates the
/// Mach-O global-symbol underscore mangling (`_` + prefix). The encoded VA is
/// the start of the original (preserved) read-only-after-relocation run that
/// the code-pointer table mirror covers. In a real patch the original run
/// survives at this VA with its loader relocations intact, so a patch-time
/// externalized reference to it slides correctly under ASLR (its code-pointer
/// slots resolve to original function VAs, which carry trampolines into the
/// rewritten code).
inline std::optional<va_t> parseNdCodePtrSymbol(llvm::StringRef Name) {
  if (!Name.consume_front(kNdCodePtrPrefix)) {
    if (!(Name.consume_front("_") && Name.consume_front(kNdCodePtrPrefix)))
      return std::nullopt;
  }
  Name = Name.take_front(Name.find('.'));
  va_t VA = 0;
  if (Name.getAsInteger(16, VA))
    return std::nullopt;
  return VA;
}

/// Strip the leading underscore(s) a platform prepends to C symbol names
/// (Mach-O adds one `_`; runtime/intrinsic names such as `____chkstk_darwin`
/// carry several). Yields the bare C name the libc registries expect
/// (isKnownFunction / headerFor / varArgFixedCount / libcArity all take the
/// name with its leading underscores already removed). No-op on ELF/COFF.
inline llvm::StringRef stripLeadingUnderscores(llvm::StringRef Name) {
  while (Name.starts_with("_"))
    Name = Name.drop_front(1);
  return Name;
}

/// MSVC `_CxxThrowException` after platform and emitter prefixes.
inline bool isMsvcCxxThrowCallName(llvm::StringRef Name) {
  Name = stripLeadingUnderscores(Name);
  if (Name.consume_front("nd"))
    Name = stripLeadingUnderscores(Name);
  return Name == "CxxThrowException";
}

/// True if \p Name is the Apple/Darwin prologue stack-probe routine
/// (`____chkstk_darwin` and the like). The rewrite backend elides this
/// GOT-indirect probe call: it is invoked with its allocation size in a fixed
/// register the lifter does not model, so re-emitting it would walk off the
/// stack and fault, and the dynamic allocation it guards is independently
/// lowered to a real alloca.
inline bool isDarwinStackProbeName(llvm::StringRef Name) {
  return stripLeadingUnderscores(Name).contains("chkstk");
}

/// Native ISA targets plus the Ethereum VM and Solana SBF virtual machines.
/// Backend support (lift/codegen/patch): neverd/ArchSupport.h.
enum class Arch : uint8_t {
  X64,
  AArch64,
  X86,
  ARM,
  EVM,
  SBF,
  Unknown,
#define NEVERD_MIPS_TARGET(Name, Spelling, Triple) Name,
#define NEVERD_MIPS_APPENDED_TARGET(Name, Spelling, Triple)
#include "neverd/MIPSTargets.def"
#define NEVERD_ELF_INTEGER_TARGET(Name, LLVMArch, Spelling) Name,
#define NEVERD_ELF_INTEGER_APPENDED_TARGET(Name, LLVMArch, Spelling)
#include "neverd/ELFIntegerTargets.def"
#define NEVERD_MIPS_TARGET(Name, Spelling, Triple)
#define NEVERD_MIPS_APPENDED_TARGET(Name, Spelling, Triple) Name,
#include "neverd/MIPSTargets.def"
#define NEVERD_ELF_INTEGER_TARGET(Name, LLVMArch, Spelling)
#define NEVERD_ELF_INTEGER_APPENDED_TARGET(Name, LLVMArch, Spelling) Name,
#include "neverd/ELFIntegerTargets.def"
};

constexpr bool isRISCV32(Arch A) {
  return A == Arch::RISCV32 || A == Arch::RISCV32D;
}

constexpr bool isRISCV64(Arch A) {
  return A == Arch::RISCV64 || A == Arch::RISCV64D;
}

constexpr bool isRISCV(Arch A) { return isRISCV32(A) || isRISCV64(A); }

constexpr bool hasRISCVDoubleABI(Arch A) {
  return A == Arch::RISCV32D || A == Arch::RISCV64D;
}

constexpr bool isPowerPC64ELFv1(Arch A) {
  return A == Arch::PPC64ELFv1 || A == Arch::PPC64LEELFv1;
}

constexpr bool isPowerPC64ELFv2(Arch A) {
  return A == Arch::PPC64 || A == Arch::PPC64LE;
}

constexpr bool isPowerPC64(Arch A) {
  return isPowerPC64ELFv2(A) || isPowerPC64ELFv1(A);
}

constexpr bool isPowerPC(Arch A) {
  return A == Arch::PPC32 || A == Arch::PPC32LE || isPowerPC64(A);
}

constexpr bool isSPARC(Arch A) {
  return A == Arch::SPARC32 || A == Arch::SPARC64;
}

constexpr bool isXtensa(Arch A) {
  return A == Arch::XTENSA || A == Arch::XTENSACALL0;
}

/// AVR: 8-bit registers, 16-bit data addresses, a program counter of words.
constexpr bool isAVR(Arch A) { return A == Arch::AVR; }

/// ELF targets sharing physical integer instruction and control dispatch.
constexpr bool isELFIntegerTarget(Arch A) {
  switch (A) {
#define NEVERD_ELF_INTEGER_TARGET(Name, LLVMArch, Spelling) case Arch::Name:
#include "neverd/ELFIntegerTargets.def"
    return true;
  default:
    return false;
  }
}

constexpr bool isMIPSN32(Arch A) {
  return A == Arch::MIPS64N32 || A == Arch::MIPS64N32EL;
}

constexpr bool isMIPSN64(Arch A) {
  return A == Arch::MIPS64 || A == Arch::MIPS64EL;
}

constexpr bool isMIPS64O32(Arch A) {
  return A == Arch::MIPS64O32 || A == Arch::MIPS64O32EL;
}

/// Little-endian EABI with 64-bit registers and 32-bit addresses.
constexpr bool isMIPSEABI(Arch A) { return A == Arch::MIPS64EABIEL; }

/// ELF32 pointers held sign-extended in full-width GPRs.
constexpr bool hasMIPS32BitAddressIn64BitGPR(Arch A) {
  return isMIPSN32(A) || isMIPS64O32(A) || isMIPSEABI(A);
}

constexpr bool isMIPSO32(Arch A) {
  return A == Arch::MIPS32 || A == Arch::MIPS32EL || isMIPS64O32(A);
}

constexpr bool isMIPS64(Arch A) {
  return isMIPSN64(A) || isMIPSN32(A) || isMIPS64O32(A) || isMIPSEABI(A);
}

constexpr bool isMIPS(Arch A) {
  return A == Arch::MIPS32 || A == Arch::MIPS32EL || isMIPS64(A);
}

enum class InstructionMode : uint8_t {
#define NEVERD_INSTRUCTION_MODE(Name, Spelling, Concrete, Alignment) Name,
#include "neverd/InstructionModes.def"
};

inline bool isSingleInstructionMode(InstructionMode Mode) {
  switch (Mode) {
#define NEVERD_INSTRUCTION_MODE(Name, Spelling, Concrete, Alignment)           \
  case InstructionMode::Name:                                                  \
    return Concrete;
#include "neverd/InstructionModes.def"
  }
  return false;
}

inline bool isLaterM68KMode(InstructionMode Mode) {
  return Mode == InstructionMode::M68010 || Mode == InstructionMode::M68020;
}

inline bool isMIPSCompressedMode(InstructionMode Mode) {
  return Mode == InstructionMode::MicroMIPS || Mode == InstructionMode::MIPS16;
}

inline bool hasCompressedMIPSCode(InstructionMode Mode) {
  return Mode == InstructionMode::MixedMIPS || isMIPSCompressedMode(Mode);
}

inline unsigned instructionModeAlignment(InstructionMode Mode) {
  switch (Mode) {
#define NEVERD_INSTRUCTION_MODE(Name, Spelling, Concrete, Alignment)           \
  case InstructionMode::Name:                                                  \
    return Alignment;
#include "neverd/InstructionModes.def"
  }
  return 0;
}

inline const char *getInstructionModeName(InstructionMode Mode) {
  switch (Mode) {
#define NEVERD_INSTRUCTION_MODE(Name, Spelling, Concrete, Alignment)           \
  case InstructionMode::Name:                                                  \
    return Spelling;
#include "neverd/InstructionModes.def"
  }
  return "unknown";
}

inline const char *getArchName(Arch A) {
  switch (A) {
  case Arch::X64:
    return "x86_64";
  case Arch::AArch64:
    return "aarch64";
  case Arch::X86:
    return "x86";
  case Arch::ARM:
    return "arm";
#define NEVERD_MIPS_TARGET(Name, Spelling, Triple)                             \
  case Arch::Name:                                                             \
    return Spelling;
#include "neverd/MIPSTargets.def"
#define NEVERD_ELF_INTEGER_TARGET(Name, LLVMArch, Spelling)                    \
  case Arch::Name:                                                             \
    return Spelling;
#define NEVERD_ELF_INTEGER_ABI_TARGET(Name, LLVMArch, Spelling, Suffix)        \
  case Arch::Name:                                                             \
    return Spelling Suffix;
#include "neverd/ELFIntegerTargets.def"
  case Arch::EVM:
    return kEVMArchName.data();
  case Arch::SBF:
    return kSBFArchName.data();
  default:
    return "unknown";
  }
}

/// The container a binary came in.  Raw is a file no header describes, read
/// as one processor's code at an address the user names; it follows Unknown
/// so the other formats keep their numbers.
enum class BinaryFormat : uint8_t { ELF, COFF, MachO, EVM, Unknown, Raw };

enum class Bitness : uint8_t { Bits32, Bits64, Bits256, Unknown };

/// How execution reaches a function's first instruction, which decides what
/// the ABI guarantees about the stack pointer there.
enum class StackEntryKind : uint8_t {
  /// A call.  On x86 the return address it pushed is on the stack.
  Call,
  /// The kernel starting a System V process at its entry point (an ELF
  /// `e_entry` such as `_start`): the stack pointer addresses argc, 16-byte
  /// aligned, with no return address.
  ProcessEntry,
};

inline constexpr unsigned getBitnessValue(Bitness B) {
  switch (B) {
  case Bitness::Bits32:
    return 32;
  case Bitness::Bits64:
    return 64;
  case Bitness::Bits256:
    return 256;
  default:
    return 0;
  }
}

inline const char *getBitnessName(Bitness B) {
  switch (B) {
  case Bitness::Bits32:
    return "32";
  case Bitness::Bits64:
    return "64";
  case Bitness::Bits256:
    return "256";
  default:
    return "unknown";
  }
}

inline bool is64Bit(Bitness B) { return B == Bitness::Bits64; }
inline bool is32Bit(Bitness B) { return B == Bitness::Bits32; }
inline bool is256Bit(Bitness B) { return B == Bitness::Bits256; }

enum class SegmentFlags : uint32_t {
  None = 0,
  Readable = 1 << 0,
  Writable = 1 << 1,
  Executable = 1 << 2,
};

inline SegmentFlags operator|(SegmentFlags A, SegmentFlags B) {
  return static_cast<SegmentFlags>(static_cast<uint32_t>(A) |
                                   static_cast<uint32_t>(B));
}
inline SegmentFlags operator&(SegmentFlags A, SegmentFlags B) {
  return static_cast<SegmentFlags>(static_cast<uint32_t>(A) &
                                   static_cast<uint32_t>(B));
}
inline bool hasFlag(SegmentFlags Flags, SegmentFlags Test) {
  return (static_cast<uint32_t>(Flags) & static_cast<uint32_t>(Test)) != 0;
}

struct Segment {
  std::string Name;
  va_t VA = 0;
  uint64_t Size = 0;
  uint64_t FileOff = 0;
  uint64_t FileSz = 0;
  SegmentFlags Flags = SegmentFlags::None;
  std::vector<uint8_t> Data;
  /// Loader guarantee that this mapping becomes read-only after fixups.
  /// Flags retain the original mapping permissions.
  bool ReadOnlyAfterRelocations = false;

  bool isExecutable() const { return hasFlag(Flags, SegmentFlags::Executable); }
  bool isWritable() const { return hasFlag(Flags, SegmentFlags::Writable); }
  bool isReadable() const { return hasFlag(Flags, SegmentFlags::Readable); }
  bool contains(va_t Addr) const { return Addr >= VA && Addr - VA < Size; }
};

struct Import {
  std::string Module;
  std::string Name;
  uint16_t Ordinal = 0;
  va_t IATAddr = 0;
  /// A PE delay descriptor names a guest-helper binding, rather than a cell
  /// the OS loader must bind at image admission. Display names are not proof
  /// of this distinction.
  bool IsDelayImport = false;
  /// A direct stub with a known narrow format parameter. A display name
  /// alone does not establish that its argument stops at the first NUL.
  std::optional<uint8_t> NarrowFormatArgument = std::nullopt;
};

struct Export {
  std::string Name;
  uint32_t Ordinal = 0;
  va_t Addr = 0;
  /// Only the static symbol table of a linked image names it (an ELF
  /// `.symtab` global its `.dynsym` lacks): no other module binds to it.
  bool StaticOnly = false;
};

struct Symbol {
  std::string Name;
  va_t Addr = 0;
  uint64_t Size = 0;
  bool IsFunc = false;
  /// The only evidence for this start is a prologue-looking instruction
  /// after padding or at an address-valued, unrelocated data word. A hot/cold
  /// chunk or an instruction operand can look the same. Decoded ownership
  /// may absorb this candidate instead of asserting an independent function.
  bool IsBoundaryGuess = false;
  /// A linked COFF image's symbol for a section an object contributed, which
  /// GNU ld keeps at that object's first function or variable.  It bounds
  /// the contribution as any symbol does, but names nothing: findSymbolAt
  /// and the function names pass over it, as IDA does.
  bool IsSection = false;
  /// Set at the producer, independently of the bytes in Name. A linker may
  /// legitimately publish a symbol spelled sub_1234.
  NameOrigin Origin = NameOrigin::Stated;

  static Symbol makeFunc(va_t Addr, uint64_t Size = 0) {
    Symbol S;
    S.Addr = Addr;
    S.Size = Size;
    S.IsFunc = true;
    S.Origin = NameOrigin::Synthesized;
    S.Name = (kAutoFuncPrefix + llvm::utohexstr(Addr)).str();
    return S;
  }
};

/// Register offset constants for the unified register space.
/// Used across IR passes to identify frame-related registers.
namespace reg {
/// x86-64
constexpr uint64_t RBX = 24;
constexpr uint64_t RSP = 32;
constexpr uint64_t RBP = 40;
constexpr uint64_t R12 = 96;
constexpr uint64_t R13 = 104;
constexpr uint64_t R14 = 112;
constexpr uint64_t R15 = 120;
/// AArch64
constexpr uint64_t X28_A64 = 224;
constexpr uint64_t X29_A64 = 232;
constexpr uint64_t LR_A64 = 240;
constexpr uint64_t SP_A64 = 248;
/// ARM 32-bit
constexpr uint64_t R4_ARM = 16;
constexpr uint64_t R11_ARM = 44;
constexpr uint64_t SP_ARM = 52;
constexpr uint64_t LR_ARM = 56;
} // namespace reg

} // namespace neverd

#endif // NEVERD_COMMON_H
