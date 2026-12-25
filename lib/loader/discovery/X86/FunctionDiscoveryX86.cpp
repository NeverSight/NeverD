//===- FunctionDiscoveryX86.cpp - x86/x86-64 import thunk scan ---*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// x86 and x86-64 import thunk recognition for heuristic function discovery.
/// Recognizes the indirect-jump trampolines emitted for PE IAT entries and
/// ELF PLT slots (jmp [rip+disp32] on x86-64, jmp [abs32] on x86, and the
/// PIC PLT entry's jmp [ebx+disp32] from the DT_PLTGOT base in EBX), including
/// the indirect-branch-tracking form that starts with an endbr marker and may
/// give the jump a bnd prefix (`.plt.sec`).  Also tells the string literals
/// an executable section keeps from the functions a padding scan looks for.
///
//===----------------------------------------------------------------------===//

#include "../FunctionDiscoveryDetail.h"

#include "neverd/loader/Limits.h"
#include "neverd/loader/LinkerThunk.h"
#include "neverd/loader/PointerRelocation.h"
#include "neverd/loader/RelocationProvenance.h"
#include "neverd/loader/StringLiteralSymbols.h"
#include "neverd/support/ISAEncoding.h"
#include "neverd/support/ProloguePatterns.h"

#include <algorithm>
#include <capstone/capstone.h>
#include <capstone/x86.h>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

namespace neverd {

void forEachX86ImportThunk(
    const BinaryImage &Img, const uint8_t *D, size_t N, uint64_t VA,
    llvm::function_ref<void(uint64_t Thunk, size_t ThunkSize, uint64_t Slot)>
        Found) {
  if (!D || N < x86::kJmpIndirectLen)
    return;
  const bool Is64 = Img.Arch == Arch::X64;
  // An i386 PIC PLT entry jumps through its GOT entry by the base the
  // dynamic section names, DT_PLTGOT, which its caller holds in EBX.
  const va_t PltGot = Is64 ? 0 : Img.DynInfo.PltGotAddr;
  // The memory-jump ModRM byte is much rarer than FF (also common in negative
  // displacements). PIC i386 accepts two ModRM forms, so it searches FF.
  const size_t SearchOffset = PltGot ? 0 : 1;
  const uint8_t SearchByte =
      PltGot ? x86::kJmpIndirectOp : x86::kJmpIndirectModRM;
  for (size_t I = 0; I + x86::kJmpIndirectLen <= N; ++I) {
    // Keep the final complete instruction and overlapping candidates.
    const auto *Match = static_cast<const uint8_t *>(std::memchr(
        D + I + SearchOffset, SearchByte, N - x86::kJmpIndirectLen + 1 - I));
    if (!Match)
      break;
    I = static_cast<size_t>(Match - D) - SearchOffset;
    if (D[I] != x86::kJmpIndirectOp)
      continue;
    const bool ThroughGOT = PltGot && D[I + 1] == x86::kJmpIndirectGOTModRM;
    if (!ThroughGOT && D[I + 1] != x86::kJmpIndirectModRM)
      continue;
    va_t InsnVA = VA + I;
    va_t Target;
    if (ThroughGOT) {
      int32_t Disp;
      std::memcpy(&Disp, D + I + x86::kJmpIndirectDispOffset, sizeof(Disp));
      Target = static_cast<uint32_t>(PltGot + static_cast<int64_t>(Disp));
    } else if (Is64) {
      int32_t Disp;
      std::memcpy(&Disp, D + I + x86::kJmpIndirectDispOffset, sizeof(Disp));
      Target = InsnVA + x86::kJmpIndirectLen + static_cast<int64_t>(Disp);
    } else {
      uint32_t AbsAddr;
      std::memcpy(&AbsAddr, D + I + x86::kJmpIndirectDispOffset,
                  sizeof(AbsAddr));
      Target = AbsAddr;
    }
    // An endbr marker right before the jump starts the thunk, and a bnd
    // prefix between them belongs to the jump.  A lone F2 byte may end the
    // previous instruction, so it only counts after an endbr.
    size_t Start = I;
    const auto EndbrBefore = [&](size_t At) {
      if (At < x86::kEndbrLen)
        return false;
      uint32_t Word;
      std::memcpy(&Word, D + At - x86::kEndbrLen, sizeof(Word));
      return Word == (Is64 ? x86::kEndbr64Word : x86::kEndbr32Word);
    };
    if (EndbrBefore(Start))
      Start -= x86::kEndbrLen;
    else if (Start > 0 && D[Start - 1] == x86::kBndPrefix &&
             EndbrBefore(Start - 1))
      Start -= 1 + x86::kEndbrLen;
    Found(VA + Start, I + x86::kJmpIndirectLen - Start, Target);
  }
}

size_t scanImportThunksX86(BinaryImage &Img, const Segment &Seg,
                           const std::map<va_t, size_t> &Targets,
                           std::set<va_t> &Existing,
                           const ImportThunkCandidates &Candidates) {
  size_t Added = 0;
  forEachX86ImportThunk(Img, Seg.Data.data(), Seg.Data.size(), Seg.VA,
                        [&](uint64_t ThunkVA, size_t ThunkLen, uint64_t Slot) {
                          auto TargetIt = Targets.find(Slot);
                          if (TargetIt == Targets.end())
                            return;
                          if (!Img.isCodeRange(ThunkVA, ThunkLen) ||
                              !Candidates.allows(ThunkVA, ThunkLen))
                            return;
                          Img.recordImportStub(ThunkVA, TargetIt->second);
                          if (!Existing.insert(ThunkVA).second)
                            return;
                          Img.Symbols.push_back(
                              Symbol::makeFunc(ThunkVA, ThunkLen));
                          ++Added;
                        });
  return Added;
}

namespace {
/// A character the text of a string literal holds: printable ASCII, tab,
/// line feed or carriage return.  None is a byte x86 begins a return, a call
/// or an unconditional jump with.
bool isLiteralTextByte(uint8_t Byte) {
  return (Byte >= 0x20 && Byte < 0x7f) || Byte == '\t' || Byte == '\n' ||
         Byte == '\r';
}

// Return a whole UTF-16 literal, including its terminator. As for narrow
// text, a scan of executable bytes accepts only the ASCII subset.
size_t wideLiteralSize(const uint8_t *Bytes, size_t Limit) {
  size_t I = 0;
  while (I + 1 < Limit && isLiteralTextByte(Bytes[I]) && !Bytes[I + 1])
    I += 2;
  return I && I + 1 < Limit && !Bytes[I] && !Bytes[I + 1] ? I + 2 : 0;
}

bool stableLiteralBytes(const BinaryImage &Img, va_t Begin, size_t Size,
                        const RelocationProvenanceIndex *Relocations) {
  const va_t Reach = Img.getPointerSize() - 1;
  return !Img.hasBytePatchIn(Begin, Size) &&
         !hasRelocationProvenanceIn(Img, Begin - std::min(Begin, Reach),
                                    Begin + Size, Relocations) &&
         !overlapsRuntimeCallablePointerSlot(Img, Begin, Size, Relocations);
}

bool isLegacyPrefix(uint8_t Byte) {
  switch (Byte) {
#define NEVERD_X86_LEGACY_PREFIX(Value) case Value:
#include "X86LiteralRunBytes.def"
    return true;
  default:
    return false;
  }
}

/// Whether 64-bit mode rejects the instruction whose opcode byte is at
/// \p Opcode of \p Data: an opcode invalid there, or an EVEX prefix that
/// selects the reserved map 0.
bool isRejectedIn64BitMode(const uint8_t *Data, size_t Size, size_t Opcode) {
  if (Opcode >= Size)
    return false;
  switch (Data[Opcode]) {
#define NEVERD_X86_INVALID_IN_64BIT(Value) case Value:
#include "X86LiteralRunBytes.def"
    return true;
  default:
    break;
  }
#define NEVERD_X86_EVEX_RESERVED_MAP(Prefix, MapMask)                          \
  if (Data[Opcode] == Prefix)                                                  \
    return Opcode + 1 < Size && (Data[Opcode + 1] & MapMask) == 0;
#include "X86LiteralRunBytes.def"
  return false;
}

} // namespace

struct X86StringLiteralRuns::Decoder {
  csh Handle = 0;
  cs_insn *Insn = nullptr;
  ~Decoder() {
    if (Insn)
      cs_free(Insn, 1);
    if (Handle)
      cs_close(&Handle);
  }
};

X86StringLiteralRuns::X86StringLiteralRuns(const BinaryImage &Image)
    : Img(Image) {}

X86StringLiteralRuns::~X86StringLiteralRuns() = default;

bool X86StringLiteralRuns::at(const Segment &Seg, size_t Offset) {
  const uint8_t *Data = Seg.Data.data();
  const size_t Size = Seg.Data.size();
  // A literal begins there: text, then the zero that ends it.
  size_t TextEnd = Offset;
  while (TextEnd < Size && isLiteralTextByte(Data[TextEnd]))
    ++TextEnd;
  if (TextEnd == Offset || TextEnd >= Size || Data[TextEnd] != 0)
    return false;
  // What execution entered there could run through: literals, the zeros
  // after them, and the int3 padding between them.
  size_t RegionEnd = TextEnd;
  while (RegionEnd < Size &&
         RegionEnd - Offset <
             ::neverd::limits::loader::kFunctionDiscoveryX86MaxLiteralRegion &&
         (isLiteralTextByte(Data[RegionEnd]) || Data[RegionEnd] == 0 ||
          Data[RegionEnd] == x86::kInt3))
    ++RegionEnd;

  return trapsWithin(Seg, Offset, RegionEnd);
}

bool X86StringLiteralRuns::trapsWithin(const Segment &Seg, size_t Offset,
                                       size_t RegionEnd) {
  const uint8_t *Data = Seg.Data.data();
  const size_t Size = Seg.Data.size();
  if (!Dec) {
    auto Opened = std::make_unique<Decoder>();
    if (cs_open(CS_ARCH_X86, Img.Arch == Arch::X64 ? CS_MODE_64 : CS_MODE_32,
                &Opened->Handle) != CS_ERR_OK ||
        cs_option(Opened->Handle, CS_OPT_DETAIL, CS_OPT_ON) != CS_ERR_OK ||
        !(Opened->Insn = cs_malloc(Opened->Handle)))
      return false;
    Dec = std::move(Opened);
  }
  // Every path execution entered at Offset can take must end in a trap: an
  // int3, or an opcode the processor rejects.  Text holds no return, call or
  // unconditional jump, but a conditional jump may lead out of the region,
  // and an instruction may take bytes past it for operands.
  std::vector<bool> Seen(RegionEnd - Offset, false);
  std::vector<size_t> Pending{Offset};
  size_t Followed = 0;
  while (!Pending.empty()) {
    const size_t At = Pending.back();
    Pending.pop_back();
    if (Seen[At - Offset])
      continue;
    Seen[At - Offset] = true;
    if (Data[At] == x86::kInt3)
      continue;
    if (++Followed >
        ::neverd::limits::loader::kFunctionDiscoveryX86MaxLiteralInstructions)
      return false;
    const uint8_t *Bytes = Data + At;
    size_t Remaining = Size - At;
    uint64_t Address = Seg.VA + At;
    cs_insn *Insn = Dec->Insn;
    if (!cs_disasm_iter(Dec->Handle, &Bytes, &Remaining, &Address, Insn)) {
      // No instruction decodes there: an opcode 64-bit mode rejects, after
      // any prefixes, raises #UD.
      size_t Opcode = At;
      while (Opcode < RegionEnd &&
             (isLegacyPrefix(Data[Opcode]) ||
              (Img.Arch == Arch::X64 && (Data[Opcode] & 0xF0) == 0x40)))
        ++Opcode;
      if (Img.Arch == Arch::X64 && Opcode < RegionEnd &&
          isRejectedIn64BitMode(Data, RegionEnd, Opcode))
        continue;
      return false;
    }
    if (At + Insn->size > RegionEnd)
      return false;
    const cs_detail &Detail = *Insn->detail;
    bool Jump = false;
    for (uint8_t Index = 0; Index < Detail.groups_count; ++Index)
      switch (Detail.groups[Index]) {
      case CS_GRP_JUMP:
        Jump = true;
        break;
      case CS_GRP_CALL:
      case CS_GRP_RET:
      case CS_GRP_INT:
      case CS_GRP_IRET:
        return false;
      default:
        break;
      }
    if (Jump) {
      if (Insn->id == X86_INS_JMP || Insn->id == X86_INS_LJMP ||
          Detail.x86.op_count != 1 || Detail.x86.operands[0].type != X86_OP_IMM)
        return false;
      const uint64_t Target = static_cast<uint64_t>(Detail.x86.operands[0].imm);
      if (Target <= Seg.VA + At || Target - Seg.VA >= RegionEnd)
        return false;
      Pending.push_back(static_cast<size_t>(Target - Seg.VA));
    }
    const size_t Next = At + Insn->size;
    if (Next >= RegionEnd)
      return false;
    Pending.push_back(Next);
  }
  return true;
}

// x64 leaf functions need not have unwind records. A candidate pool can
// stop before one only if the whole suffix consists of straight-line
// returning bodies separated by padding. It remains code, not pool data.
bool X86StringLiteralRuns::endsInLeaves(const uint8_t *Bytes, size_t Size,
                                        va_t Address) {
  size_t Count = 0;
  while (Size) {
    if (!isPrologueAt(Bytes, Size, Img.Arch))
      return false;
    for (;;) {
      if (!Size || *Bytes == x86::kInt3 ||
          ++Count >
              limits::loader::kFunctionDiscoveryX86MaxLiteralInstructions ||
          !cs_disasm_iter(Dec->Handle, &Bytes, &Size, &Address, Dec->Insn))
        return false;
      if (Dec->Insn->id == X86_INS_RET)
        break;
      const cs_detail &Detail = *Dec->Insn->detail;
      for (uint8_t Index = 0; Index < Detail.groups_count; ++Index)
        switch (Detail.groups[Index]) {
        case CS_GRP_JUMP:
        case CS_GRP_CALL:
        case CS_GRP_RET:
        case CS_GRP_INT:
        case CS_GRP_IRET:
          return false;
        default:
          break;
        }
    }
    if (Size && *Bytes != x86::kInt3)
      return false;
    while (Size && *Bytes == x86::kInt3) {
      ++Bytes;
      ++Address;
      --Size;
    }
  }
  return true;
}

// A linked x64 image need not relocate a RIP-relative address. In a gap
// between unwind ranges, accept a pool only as a whole: int3 padding before
// every literal, complete little-endian text including the terminator, no
// mutable bytes, and no way to enter a literal and leave it as code.
void X86StringLiteralRuns::collectPaddedWidePools(
    std::vector<DataInCodePool> &Pools) {
  if (Img.Format != BinaryFormat::COFF || Img.IsRelocatable ||
      Img.Arch != Arch::X64 || Img.KnownCodeRanges.size() < 2)
    return;
  std::optional<RelocationProvenanceIndex> Relocations;
  std::vector<va_t> Exports;
  const auto Gap = [&](va_t Begin, va_t End) {
    // Even one aligned character needs padding, a code unit and a terminator.
    if (End <= Begin || End - Begin < 1 + 2 * sizeof(uint16_t) ||
        End - Begin > limits::loader::kFunctionDiscoveryX86MaxLiteralRegion)
      return;
    const auto *Bytes = Img.readVA(Begin, End - Begin);
    if (!Bytes || Bytes[0] != x86::kInt3)
      return;

    const size_t Size = End - Begin;
    std::vector<va_t> Starts;
    size_t I = 0;
    while (I < Size) {
      if (Bytes[I] != x86::kInt3)
        return;
      while (I < Size && Bytes[I] == x86::kInt3)
        ++I;
      if (I == Size)
        break;
      const size_t Start = I;
      if ((Begin + Start) % 2)
        return;
      const size_t LiteralSize = wideLiteralSize(Bytes + I, Size - I);
      if (!LiteralSize)
        break;
      I += LiteralSize;
      Starts.push_back(Begin + Start);
    }
    if (Starts.empty())
      return;
    const Segment *Seg = Img.getSegmentFor(Begin);
    const Section *Sec = Img.getSectionFor(Begin);
    if (!Seg || !Seg->isReadable() || !Seg->isExecutable() ||
        Seg->isWritable() || !Img.isCodeRange(Begin, Size) ||
        End - Seg->VA > Seg->FileSz || (Sec && Sec->isWritable()))
      return;
    if (!Relocations) {
      Relocations.emplace(Img);
      for (const auto &Export : Img.Exports)
        Exports.push_back(Export.Addr);
      std::sort(Exports.begin(), Exports.end());
    }
    const va_t PoolEnd = Begin + I;
    const auto Export = std::lower_bound(Exports.begin(), Exports.end(), Begin);
    if (Export != Exports.end() && *Export < PoolEnd)
      return;
    if (!stableLiteralBytes(Img, Begin, Size, &*Relocations))
      return;
    // Bound each walk by the next literal. A large pool must not cause
    // quadratic rescans of its suffix.
    for (size_t J = 0; J < Starts.size(); ++J) {
      const va_t Limit = J + 1 < Starts.size() ? Starts[J + 1] : PoolEnd;
      if (!trapsWithin(*Seg, Starts[J] - Seg->VA, Limit - Seg->VA))
        return;
    }
    if (I != Size && !endsInLeaves(Bytes + I, Size - I, PoolEnd))
      return;
    Pools.push_back({Begin, PoolEnd, std::move(Starts)});
  };

  // The loader sorts ranges by start. Nested or overlapping entries own
  // their union; their interior is not padding.
  va_t PreviousEnd = 0;
  for (const auto &[Begin, End] : Img.KnownCodeRanges) {
    if (PreviousEnd && PreviousEnd < Begin)
      Gap(PreviousEnd, Begin);
    PreviousEnd = std::max(PreviousEnd, End);
  }
}

std::optional<SymbolStringLiteral>
paddedWideLiteralAt(const BinaryImage &Img, va_t Addr,
                    const RelocationProvenanceIndex *Relocations) {
  if (Img.Format != BinaryFormat::COFF || Img.IsRelocatable ||
      Img.Arch != Arch::X64 || Addr % 2 || !Img.DataInCode.count(Addr))
    return std::nullopt;
  const Segment *Seg = Img.getSegmentFor(Addr);
  if (!Seg || !Seg->isExecutable() || !Seg->isReadable() || Seg->isWritable() ||
      Addr == Seg->VA)
    return std::nullopt;
  const size_t Offset = Addr - Seg->VA;
  const size_t Limit = std::min<size_t>(Seg->FileSz, Seg->Data.size());
  if (Offset >= Limit || Seg->Data[Offset - 1] != x86::kInt3)
    return std::nullopt;
  const size_t Size = wideLiteralSize(
      Seg->Data.data() + Offset,
      std::min(Limit - Offset,
               limits::loader::kFunctionDiscoveryX86MaxLiteralRegion));
  if (!Size || !Img.isCodeRange(Addr, Size) ||
      !stableLiteralBytes(Img, Addr, Size, Relocations))
    return std::nullopt;
  return SymbolStringLiteral{Size - 2, 2, Size};
}

} // namespace neverd
