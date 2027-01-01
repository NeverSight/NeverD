//===- TargetRegInfo.cpp - Architecture register information ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/TargetRegInfo.h"

#include "TargetRegInfoDetail.h"

#include "neverd/ArchSupport.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/lift/IntegerRegisters.h"
#include "neverd/lift/PowerPC/PowerPCFloatingRegisters.h"
#include "neverd/lift/PowerPC/PowerPCVMXRegisters.h"
#include "neverd/lift/SPU/SPURegisters.h"
#include "neverd/lift/X86/X86Regs.h"

#include "llvm/ADT/DenseMapInfo.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <limits>
#include <utility>
#include <vector>

namespace neverd {
namespace {
constexpr uint64_t PreservedCRBegin = integerreg::ppc::crBit(8); // CR2.LT
constexpr uint64_t PreservedCREnd = integerreg::ppc::crBit(20);  // CR5.LT
} // namespace

//===----------------------------------------------------------------------===//
// CondCode helpers
//===----------------------------------------------------------------------===//

CondCode invertCond(CondCode CC) {
  switch (CC) {
  case CondCode::EQ:
    return CondCode::NE;
  case CondCode::NE:
    return CondCode::EQ;
  case CondCode::SLT:
    return CondCode::SGE;
  case CondCode::SLE:
    return CondCode::SGT;
  case CondCode::SGT:
    return CondCode::SLE;
  case CondCode::SGE:
    return CondCode::SLT;
  case CondCode::ULT:
    return CondCode::UGE;
  case CondCode::ULE:
    return CondCode::UGT;
  case CondCode::UGT:
    return CondCode::ULE;
  case CondCode::UGE:
    return CondCode::ULT;
  default:
    return CondCode::Invalid;
  }
}

NdOp condToOpcode(CondCode CC) {
  switch (CC) {
  case CondCode::EQ:
    return NdOp::INT_EQUAL;
  case CondCode::NE:
    return NdOp::INT_NOTEQUAL;
  case CondCode::SLT:
  case CondCode::SGT:
    return NdOp::INT_SLESS;
  case CondCode::SLE:
  case CondCode::SGE:
    return NdOp::INT_SLESSEQUAL;
  case CondCode::ULT:
  case CondCode::UGT:
    return NdOp::INT_LESS;
  case CondCode::ULE:
  case CondCode::UGE:
    return NdOp::INT_LESSEQUAL;
  case CondCode::VS:
    return NdOp::INT_SOVF;
  default:
    return NdOp::NOP;
  }
}

bool condSwapsOperands(CondCode CC) {
  return CC == CondCode::SGT || CC == CondCode::SGE || CC == CondCode::UGT ||
         CC == CondCode::UGE;
}

CondCode TargetRegInfo::singleFlagCond(uint64_t FlagOff, bool Inverted) const {
  CondCode Base = CondCode::Invalid;
  if (FlagOff == FlagCF)
    Base = CfCondCode;
  else if (FlagOff == FlagZF)
    Base = CondCode::EQ;
  else if (FlagOff == FlagNF)
    Base = CondCode::SLT;
  else if (FlagOff == FlagVF)
    Base = CondCode::VS;
  else
    return CondCode::Invalid;
  return Inverted ? invertCond(Base) : Base;
}

//===----------------------------------------------------------------------===//
// Sub-register query implementations
//===----------------------------------------------------------------------===//

using NarrowView = std::pair<uint64_t, uint16_t>;

/// A sub-register table's entries by narrow view: those whose views have the
/// same hash form a chain, in table order. Every program builds one, so that
/// it takes a few steps an entry and no sorting.
struct SubRegIndex {
  /// The table indexed.
  llvm::ArrayRef<SubRegEntry> Table;
  /// By hash, the position after that of a chain's first entry; zero for none.
  /// Its size is a power of two.
  std::vector<uint32_t> First;
  /// By position, the same of the next entry in its chain.
  std::vector<uint32_t> Next;

  size_t hash(NarrowView View) const {
    return llvm::DenseMapInfo<uint64_t>::getHashValue(View.first << 16 ^
                                                      View.second) &
           (First.size() - 1);
  }
};

namespace {

NarrowView narrowView(const SubRegEntry &E) {
  return {E.NarrowRegOff, E.NarrowSize};
}

/// Calls \p Visit on each entry of TRI.SubRegs whose narrow view is
/// (\p Off, \p Size), in table order, until it returns false.
template <typename VisitFn>
void visitNarrowView(const TargetRegInfo &TRI, uint64_t Off, uint16_t Size,
                     VisitFn Visit) {
  const NarrowView View{Off, Size};
  const SubRegIndex *Index = TRI.SubRegLookup;
  if (!Index || Index->Table.data() != TRI.SubRegs.data() ||
      Index->Table.size() != TRI.SubRegs.size()) {
    for (const SubRegEntry &E : TRI.SubRegs)
      if (narrowView(E) == View && !Visit(E))
        return;
    return;
  }
  for (uint32_t At = Index->First[Index->hash(View)]; At;
       At = Index->Next[At - 1])
    if (const SubRegEntry &E = TRI.SubRegs[At - 1];
        narrowView(E) == View && !Visit(E))
      return;
}

} // namespace

void forEachSubRegOfNarrowView(
    const TargetRegInfo &TRI, uint64_t NarrowOff, uint16_t NarrowSize,
    llvm::function_ref<void(const SubRegEntry &)> Visit) {
  visitNarrowView(TRI, NarrowOff, NarrowSize, [&](const SubRegEntry &E) {
    Visit(E);
    return true;
  });
}

bool TargetRegInfo::isSubRegOf(uint64_t NarrowOff, uint16_t NarrowSz,
                               uint64_t WideOff, uint16_t WideSz) const {
  if (NarrowOff == WideOff && NarrowSz < WideSz)
    return true;
  bool Found = false;
  visitNarrowView(*this, NarrowOff, NarrowSz, [&](const SubRegEntry &E) {
    Found = E.WideRegOff == WideOff && E.WideSize == WideSz;
    return !Found;
  });
  return Found;
}

bool isSameRegisterLowSlice(uint64_t OutputOffset, uint16_t OutputSize,
                            uint64_t InputOffset, uint16_t InputSize,
                            uint64_t SliceOffset) {
  return OutputOffset == InputOffset && InputSize >= OutputSize &&
         SliceOffset == 0;
}

bool TargetRegInfo::writeZeroExtends(uint64_t RegOff, uint16_t Size) const {
  const uint16_t MaxWidth = maxRegisterWidth(RegOff);
  bool Extends = false;
  visitNarrowView(*this, RegOff, Size, [&](const SubRegEntry &E) {
    Extends = E.WideSize <= MaxWidth && E.WriteZeroExtends;
    return !Extends;
  });
  return Extends;
}

int TargetRegInfo::subRegByteOffset(uint64_t NarrowOff, uint16_t NarrowSz,
                                    uint64_t WideOff, uint16_t WideSz) const {
  if (NarrowOff == WideOff && NarrowSz < WideSz)
    return 0;
  int ByteOffset = -1;
  visitNarrowView(*this, NarrowOff, NarrowSz, [&](const SubRegEntry &E) {
    if (E.WideRegOff != WideOff || E.WideSize != WideSz)
      return true;
    ByteOffset = E.ByteOffset;
    return false;
  });
  return ByteOffset;
}

std::pair<uint64_t, uint16_t> TargetRegInfo::findWideReg(uint64_t RegOff,
                                                         uint16_t Size) const {
  uint64_t BestOff = RegOff;
  uint16_t BestSz = Size;
  const uint16_t MaxWidth = maxRegisterWidth(RegOff);
  // Neither a subregister entry nor the general-register fallback can widen it.
  if (Size >= MaxWidth && Size >= FullRegWidth)
    return {RegOff, Size};
  // The first of the widest containers wins.
  visitNarrowView(*this, RegOff, Size, [&](const SubRegEntry &E) {
    if (E.WideSize <= MaxWidth && E.WideSize > BestSz) {
      BestOff = E.WideRegOff;
      BestSz = E.WideSize;
    }
    return true;
  });
  const bool MayUseLegacyFallback =
      GeneralRegs.empty() && RegOff % FullRegWidth == 0;
  if (BestSz == Size && Size < FullRegWidth &&
      (isGeneralReg(RegOff) || MayUseLegacyFallback)) {
    BestOff = RegOff;
    BestSz = FullRegWidth;
  }
  return {BestOff, BestSz};
}

//===----------------------------------------------------------------------===//
// Fallback
//===----------------------------------------------------------------------===//

static const TargetRegInfo UnknownRegInfo = {};

/// Indexes TRI.SubRegs by narrow view into \p Index and lets the
/// sub-register queries search it.
static void indexSubRegs(TargetRegInfo &TRI, SubRegIndex &Index) {
  Index.Table = TRI.SubRegs;
  Index.First.assign(llvm::PowerOf2Ceil(2 * TRI.SubRegs.size()), 0);
  Index.Next.resize(TRI.SubRegs.size());
  // From the end, as each entry goes before those its chain has.
  for (size_t I = TRI.SubRegs.size(); I-- > 0;)
    Index.Next[I] =
        std::exchange(Index.First[Index.hash(narrowView(TRI.SubRegs[I]))],
                      static_cast<uint32_t>(I + 1));
  TRI.SubRegLookup = &Index;
}

static void initSubRegs() {
  // The pipeline's first getTargetRegInfo() call comes from CFGBuilder inside
  // the parallel buildLowIR phase (nothing on the path before it — decoder init
  // and function detection — touches this), so several worker threads race to
  // initialize.  A plain `bool` flag let a losing thread see the flag already
  // set while the stores below were still in flight and read a zero
  // MinInsnAlign or an empty SubRegs table; function-local static
  // initialization blocks the other threads until the lambda completes.
  [[maybe_unused]] static const bool Initialized = [] {
    // NOTE: these RegInfo objects must be non-const.  Assigning SubRegs through
    // a const_cast on a genuinely `const` object is UB and the store may be
    // dropped under optimization, leaving SubRegs empty (which silently broke
    // high-byte registers AH/BH/CH/DH and other table-driven sub-reg lookups).
    initX86RegInfoTables();
    initAArch64RegInfoTables();
    initARMRegInfoTables();
    return true;
  }();
}

/// \p TRI, its tables set and its sub-registers indexed. The index is built
/// when a program first asks for the architecture: one that reads code of a
/// single architecture builds one.
template <TargetRegInfo &TRI> static const TargetRegInfo &indexed() {
  [[maybe_unused]] static const bool Indexed = [] {
    initSubRegs();
    static SubRegIndex Index;
    indexSubRegs(TRI, Index);
    return true;
  }();
  return TRI;
}

const TargetRegInfo &getTargetRegInfo(Arch TheArch) {
  switch (TheArch) {
  case Arch::X64:
    return indexed<X64RegInfo>();
  case Arch::X86:
    return indexed<X86RegInfo>();
  case Arch::AArch64:
    return indexed<A64RegInfo>();
  case Arch::ARM:
    return indexed<ARMRegInfo>();
#define NEVERD_ELF_INTEGER_TARGET(Name, LLVMArch, Spelling) case Arch::Name:
#include "neverd/ELFIntegerTargets.def"
    return getELFIntegerRegInfo(TheArch);
  case Arch::MIPS32:
  case Arch::MIPS32EL:
  case Arch::MIPS64O32:
  case Arch::MIPS64O32EL:
  case Arch::MIPS64EABIEL:
  case Arch::MIPS64:
  case Arch::MIPS64N32:
  case Arch::MIPS64N32EL:
  case Arch::MIPS64EL:
    return getMIPSRegInfo(TheArch);
  default:
    return UnknownRegInfo;
  }
}

//===----------------------------------------------------------------------===//
// regToArgIdx
//===----------------------------------------------------------------------===//

bool TargetRegInfo::isX87StackReg(uint64_t RegOff) const {
  if (TheArch != Arch::X86 && TheArch != Arch::X64)
    return false;
  return RegOff >= x86reg::ST0 && RegOff <= x86reg::ST7 &&
         (RegOff - x86reg::ST0) % x86reg::FPURegStride == 0;
}

bool TargetRegInfo::isUnspecifiedAtEntry(uint64_t RegOff,
                                         BinaryFormat Format) const {
  switch (TheArch) {
  case Arch::X64:
    return (RegOff >= x86reg::RAX && RegOff < x86reg::RAX + 8) ||
           RegOff == x86reg::R11 ||
           (Format == BinaryFormat::COFF && RegOff == x86reg::R10);
  case Arch::AArch64:
    return RegOff >= a64reg::X9 && RegOff <= a64reg::X17 &&
           (RegOff - a64reg::X9) % (a64reg::X10 - a64reg::X9) == 0;
  default:
    return false;
  }
}

bool TargetRegInfo::isCallPreserved(uint64_t RegOff, uint16_t Size) const {
  if (isPowerPC(TheArch) && RegOff >= PreservedCRBegin &&
      RegOff < PreservedCREnd)
    return Size <= PreservedCREnd - RegOff;
  // An AVR register is a byte of its pair, which the convention keeps whole.
  if (isAVR(TheArch) && RegOff >= integerreg::gpr(0)) {
    const uint64_t Byte = (RegOff - integerreg::gpr(0)) % 8;
    if (Byte == 1 && isCalleeSaveReg(RegOff - 1))
      return Size == 1;
  }
  if (isCalleeSaveReg(RegOff))
    return !isMIPS64O32(TheArch) || Size <= 4;

  // AAPCS-VFP preserves d8-d15.  S-register views and aligned Q4-Q7 views are
  // preserved exactly when their complete byte range is inside that bank.
  if (TheArch == Arch::ARM) {
    constexpr uint64_t PreservedBegin = armreg::D(8);
    constexpr uint64_t PreservedEnd = armreg::D(16);
    return RegOff >= PreservedBegin && RegOff < PreservedEnd &&
           Size <= PreservedEnd - RegOff;
  }

  if (hasRISCVDoubleABI(TheArch) && isVectorReg(RegOff)) {
    const unsigned Index = (RegOff - VecRegBase) / VecRegStride;
    return Size <= 8 &&
           (Index == 8 || Index == 9 || (Index >= 18 && Index <= 27));
  }
  if (isPowerPC(TheArch) && isVectorReg(RegOff))
    return Size <= ppc::VectorBytes && RegOff >= ppc::vr(ppc::FirstSavedVector);
  if (isPowerPC(TheArch) && ppc::isFPR(RegOff))
    return Size <= 8 && RegOff >= ppc::fpr(14);
  if (isMIPS(TheArch) && isVectorReg(RegOff)) {
    const unsigned Index = (RegOff - VecRegBase) / VecRegStride;
    return Size <= 8 &&
           (isMIPSN64(TheArch) ? Index >= 24 : Index >= 20 && Index % 2 == 0);
  }

  // AAPCS64 requires callees to preserve only the low 64 bits of v8-v15.
  // Treating the whole Q register as callee-saved would retain an upper half
  // the callee may overwrite; treating it as volatile loses valid D-register
  // values, which clang commonly uses to save HFA results across calls.
  if (TheArch != Arch::AArch64 || Size > 8 || !isVectorReg(RegOff))
    return false;
  unsigned VecIdx = static_cast<unsigned>((RegOff - VecRegBase) / VecRegStride);
  return VecIdx >= 8 && VecIdx <= 15;
}

uint16_t TargetRegInfo::callPreservedPrefixSize(uint64_t RegOff,
                                                uint16_t Size) const {
  if (isPowerPC(TheArch) && RegOff >= PreservedCRBegin &&
      RegOff < PreservedCREnd)
    return std::min<uint64_t>(Size, PreservedCREnd - RegOff);
  if (isCallPreserved(RegOff, Size))
    return Size;
  if (isMIPS64O32(TheArch) && Size > 4 && isCalleeSaveReg(RegOff))
    return 4;
  if (isMIPS(TheArch) && Size > 8 && isCallPreserved(RegOff, 8))
    return 8;
  if (TheArch != Arch::AArch64 || Size <= 8 || !isVectorReg(RegOff))
    return 0;
  unsigned VecIdx = static_cast<unsigned>((RegOff - VecRegBase) / VecRegStride);
  return VecIdx >= 8 && VecIdx <= 15 ? 8 : 0;
}

// Additional Win64 GPRs, including the nonvolatile APX pair. Both
// single-view queries and range enumeration use this same ABI table.
static constexpr uint64_t Win64ExtraPreservedGPRs[] = {
    x86reg::RSI, x86reg::RDI, x86reg::R30, x86reg::R31};

uint16_t TargetRegInfo::callPreservedPrefixSize(uint64_t RegOff, uint16_t Size,
                                                BinaryFormat Format) const {
  if (isPlatformRegister(PlatformRegister, Format) &&
      RegOff >= PlatformRegister && RegOff - PlatformRegister < FullRegWidth &&
      Size <= FullRegWidth - (RegOff - PlatformRegister))
    return Size;
  const uint16_t Base = callPreservedPrefixSize(RegOff, Size);
  if (Base == Size || TheArch != Arch::X64 || Format != BinaryFormat::COFF)
    return Base;
  for (uint64_t Reg : Win64ExtraPreservedGPRs)
    if (RegOff >= Reg && RegOff - Reg < FullRegWidth &&
        Size <= FullRegWidth - (RegOff - Reg))
      return Size;
  if (isVectorReg(RegOff)) {
    const uint64_t Index = (RegOff - VecRegBase) / VecRegStride;
    if (Index >= 6 && Index <= 15)
      return std::min<uint16_t>(Size, 16);
  }
  return Base;
}

std::vector<TargetRegisterRange>
TargetRegInfo::callPreservedRanges(BinaryFormat Format) const {
  std::vector<TargetRegisterRange> Ranges;
  auto Add = [&](uint64_t Offset, uint16_t Bytes) {
    if (Bytes == 0)
      return;
    auto It = std::find_if(Ranges.begin(), Ranges.end(),
                           [Offset](const TargetRegisterRange &Range) {
                             return Range.Offset == Offset;
                           });
    if (It == Ranges.end())
      Ranges.push_back({Offset, Bytes});
    else
      It->Bytes = std::max(It->Bytes, Bytes);
  };

  // i386 conventions may release incoming arguments with RET imm. Its ESP
  // is therefore not an unchanged value at the caller's CALL boundary.
  // A known cleanup or a later explicit restoration needs separate evidence.
  const uint16_t FrameBytes =
      isMIPS64O32(TheArch) ? PointerSize : addressRegisterBytes();
  if (TheArch != Arch::X86)
    Add(StackPointer, FrameBytes);
  Add(FramePointer, FrameBytes);
  if (isPlatformRegister(PlatformRegister, Format))
    Add(PlatformRegister, FullRegWidth);
  for (uint64_t Reg : CalleeSaveRegs)
    Add(Reg, callPreservedPrefixSize(Reg, FullRegWidth, Format));
  if (TheArch == Arch::PPC32 || TheArch == Arch::PPC32LE)
    for (unsigned I = 14; I != 32; ++I)
      Add(ppc::fpr(I), 8);
  if (isPowerPC(TheArch))
    for (uint64_t Bit = PreservedCRBegin; Bit != PreservedCREnd; ++Bit)
      Add(Bit, 1);

  if (VecRegStride <= std::numeric_limits<uint16_t>::max()) {
    const auto VecBytes = static_cast<uint16_t>(VecRegStride);
    for (unsigned I = 0; I < VecRegCount; ++I) {
      const uint64_t Reg = VecRegBase + uint64_t(I) * VecRegStride;
      Add(Reg, callPreservedPrefixSize(Reg, VecBytes));
    }
  }

  if (TheArch == Arch::X64 && Format == BinaryFormat::COFF) {
    for (uint64_t Reg : Win64ExtraPreservedGPRs)
      Add(Reg, FullRegWidth);
    for (unsigned I = 6; I <= 15 && I < VecRegCount; ++I)
      Add(VecRegBase + uint64_t(I) * VecRegStride, 16);
  }

  return Ranges;
}

uint64_t TargetRegInfo::indirectResultReg() const {
  // AArch64 AAPCS returns a >16-byte aggregate through the buffer pointed to by
  // the indirect-result register x8.  x86-64 (RDI) and ARM (r0) use an ordinary
  // argument register, recovered through the normal argument path.
  return TheArch == Arch::AArch64 ? a64reg::X8 : 0;
}

llvm::ArrayRef<uint64_t>
TargetRegInfo::integerParamRegs(BinaryFormat Format) const {
  return integerArgumentLayout(Format == BinaryFormat::COFF).Registers;
}

llvm::ArrayRef<uint64_t>
TargetRegInfo::floatingParamRegs(BinaryFormat Format) const {
  if (!FloatingParamRegCount)
    return FPParamRegs;
  return FPParamRegs.take_front(
      std::min(FPParamRegs.size(), FloatingParamRegCount(Format)));
}

int IntegerArgumentLayout::registerIndex(uint64_t RegOff) const {
  for (size_t I = 0; I < Registers.size(); ++I)
    if (Registers[I] == RegOff)
      return static_cast<int>(I);
  return -1;
}

IntegerArgumentLayout TargetRegInfo::integerArgumentLayout(bool IsWin64) const {
  const bool Win64 = TheArch == Arch::X64 && IsWin64 && !Win64ParamRegs.empty();
  IntegerArgumentLayout Layout;
  Layout.Registers = Win64 ? Win64ParamRegs : IntParamRegs;
  Layout.SlotBytes =
      TheArch == Arch::SPU ? spu::kQuadwordBytes : integerRegisterWordBytes();
  Layout.CallStackBase = Win64 ? int64_t(Layout.Registers.size()) * PointerSize
                               : CallStackArgumentBase;
  Layout.EntryStackBase =
      Layout.CallStackBase + (CallPushesReturnAddress ? PointerSize : 0);
  // An AVR call pushes a two-byte return address, narrower than the image's
  // addresses (avr6's three bytes are the image's to say: avr::Profile).
  if (isAVR(TheArch))
    Layout.EntryStackBase = Layout.CallStackBase + 2;
  return Layout;
}

int TargetRegInfo::regToArgIdx(uint64_t RegOff) const {
  for (size_t I = 0; I < IntParamRegs.size(); ++I)
    if (IntParamRegs[I] == RegOff)
      return static_cast<int>(I);
  if (TheArch == Arch::AArch64 || TheArch == Arch::ARM) {
    // Stride-based: param regs are contiguous at FullRegWidth intervals
    if (RegOff <= IntParamRegs.back() && RegOff % FullRegWidth == 0)
      return static_cast<int>(RegOff / FullRegWidth);
  }
  return -1;
}

int TargetRegInfo::regToArgIdx(uint64_t RegOff, bool IsWin64) const {
  if (TheArch == Arch::X64 && IsWin64 && !Win64ParamRegs.empty()) {
    int Idx = integerArgumentLayout(IsWin64).registerIndex(RegOff);
    if (Idx >= 0)
      return Idx;
    const auto Floating = floatingParamRegs(BinaryFormat::COFF);
    for (size_t I = 0; I < Floating.size(); ++I)
      if (Floating[I] == RegOff)
        return static_cast<int>(I);
    return -1;
  }
  int Idx = regToArgIdx(RegOff);
  if (Idx >= 0)
    return Idx;
  for (size_t I = 0; I < FPParamRegs.size(); ++I)
    if (FPParamRegs[I] == RegOff)
      return static_cast<int>(IntParamRegs.size() + I);
  for (size_t I = 0; I < VectorParamRegs.size(); ++I)
    if (VectorParamRegs[I] == RegOff)
      return static_cast<int>(IntParamRegs.size() + I);
  return -1;
}

} // namespace neverd
