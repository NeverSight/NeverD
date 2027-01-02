//===- CallRegisterEffects.cpp - Callee GPR write summaries -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/CallRegisterEffects.h"

#include "../CallbackReturnPath.h"
#include "ArgumentRegisterOrigins.h"
#include "BodyBlockIndex.h"
#include "CallArgumentSlots.h"
#include "NumberResult.h"
#include "PrologueStackAllocation.h"
#include "StackAddressFlow.h"
#include "X86/X64AddressWalk.h"
#include "X86/X64ArgumentBytes.h"

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/X86/X86CpuidLeaves.h"
#include "neverd/ir/intrinsics/X86/X64Syscall.h"
#include "neverd/ir/low/BlockRegisterConstant.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/low/GoInlinedRoutine.h"
#include "neverd/ir/low/GuardedZeroSelect.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/low/LowAlignmentGuard.h"
#include "neverd/ir/low/LowLandingPad.h"
#include "neverd/ir/low/LowMaskedMerges.h"
#include "neverd/ir/low/LowScalarConstant.h"
#include "neverd/ir/low/RetainedCallReads.h"
#include "neverd/ir/low/SourceFrameAnalysis.h"
#include "neverd/ir/low/X86/X64EntryFrame.h"
#include "neverd/ir/low/X86/X64HomeSlots.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/libc/StackProbeIndex.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/MsvcCxxStates.h"
#include "neverd/loader/ELF/ELFOperatingSystem.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <array>
#include <bit>
#include <deque>
#include <limits>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd {

namespace {
constexpr unsigned kX64StackPointerFamily = 4; // RSP

GPRFamilyMask familyBit(Arch A, uint64_t RegOff) {
  auto Family = registerFamilyOf(A, RegOff);
  // Family 4 is RSP on x86-64. On AArch64 it is X4, which this summary tracks.
  if (!Family ||
      Family->first >= kX64VectorFamilyBase + kX64VectorArgumentFamilies ||
      (A == Arch::X64 && Family->first == kX64StackPointerFamily))
    return 0;
  return GPRFamilyMask(1) << Family->first;
}

/// The bytes a family's register holds.
unsigned familyBytes(unsigned Family) {
  return Family >= kX64VectorFamilyBase ? 16 : 8;
}

/// Record a read of \p Size bytes at \p RegOff.
void addRead(Arch A, GPRReadWidths &Reads, uint64_t RegOff, uint64_t Size) {
  auto Family = registerFamilyOf(A, RegOff);
  if (!Family || Family->first >= Reads.size() ||
      (A == Arch::X64 && Family->first == kX64StackPointerFamily))
    return;
  const uint64_t End =
      std::min<uint64_t>(Family->second + Size, familyBytes(Family->first));
  Reads[Family->first] =
      std::max(Reads[Family->first], static_cast<uint8_t>(End));
}

/// The vector argument family \p V names as a whole register, if any.
std::optional<unsigned> wholeVectorFamily(Arch A, const NdVar &V) {
  const auto Family = V.isReg() ? registerFamilyOf(A, V.Offset) : std::nullopt;
  if (!Family || Family->first < kX64VectorFamilyBase || Family->second ||
      V.Size != 16)
    return std::nullopt;
  return Family->first;
}

/// The families the bitwise operation \p Op reads and writes, where it writes
/// a whole vector argument register and reads one or two
/// (RegisterStep::Bitwise).
std::optional<RegisterStep::VectorBitwise> vectorBitwise(Arch A,
                                                         const LowOp &Op) {
  if ((Op.Opcode != NdOp::INT_XOR && Op.Opcode != NdOp::INT_AND &&
       Op.Opcode != NdOp::INT_OR) ||
      Op.NumInputs != 2)
    return std::nullopt;
  const auto Output = wholeVectorFamily(A, Op.Output);
  const auto Left = wholeVectorFamily(A, Op.Inputs[0]);
  const auto Right = wholeVectorFamily(A, Op.Inputs[1]);
  if (!Output || (!Left && !Right))
    return std::nullopt;
  return RegisterStep::VectorBitwise{
      static_cast<uint8_t>(*Output),
      static_cast<uint8_t>(Left ? *Left : *Right),
      static_cast<uint8_t>(Right ? *Right : *Left)};
}

void joinReads(GPRReadWidths &Into, const GPRReadWidths &From) {
  for (size_t I = 0; I < Into.size(); ++I)
    Into[I] = std::max(Into[I], From[I]);
}

/// Copies whose destination is overwritten before any observation in this
/// block. A syntactic read is not an argument use when, for example, XCHG
/// copies an incoming scratch register into RBX just before CPUID defines
/// EBX. Keep all bytes live at block exits and calls: this local proof never
/// assumes a return convention or an omitted callee's register contract.
std::set<size_t> overwrittenRegisterCopies(
    Arch A, const LowBlock &Block, const std::map<size_t, uint8_t> &MergeWrites,
    const std::map<size_t, uint8_t> &LocalBytes,
    std::map<std::pair<size_t, unsigned>, uint8_t> &MaskedInputs) {
  std::set<size_t> Copies;
  if (A != Arch::X64 || !Block.ExceptionalSuccs.empty())
    return Copies;
  std::array<uint8_t, kX64GPRBytes / 8> Dead{};
  auto Slice =
      [&](const NdVar &V) -> std::optional<std::pair<unsigned, uint8_t>> {
    const auto Family = V.isReg() ? gprFamilyOf(A, V.Offset) : std::nullopt;
    if (!Family || !V.Size || V.Size > 8 || V.Offset % 8 + V.Size > 8)
      return std::nullopt;
    return std::pair{
        *Family, static_cast<uint8_t>(((1u << V.Size) - 1) << (V.Offset % 8))};
  };
  for (size_t I = Block.Ops.size(); I-- > 0;) {
    const LowOp &Op = Block.Ops[I];
    switch (Op.Opcode) {
    case NdOp::CALL:
    case NdOp::INDIR_CALL:
    case NdOp::BRANCH:
    case NdOp::COND_BR:
    case NdOp::INDIR_BR:
    case NdOp::RETURN:
      Dead.fill(0);
      continue;
    case NdOp::INTRINSIC:
      // An intrinsic reads only its explicit inputs. Its register results
      // are the writes after it, so CPUID still ends a copy into RBX.
      break;
    default:
      break;
    }
    const auto Output = Slice(Op.Output);
    const bool Unobserved =
        Output && Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
        Op.Inputs[0].isReg() && Op.Output.Size == Op.Inputs[0].Size &&
        Op.MemoryOrdering == NdMemoryOrdering::None &&
        Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
        !MergeWrites.count(I) &&
        (Dead[Output->first] & Output->second) == Output->second;
    if (Unobserved)
      Copies.insert(I);
    // An in-place complement and a zero extension transport each low byte
    // independently. A subsequent mask can therefore leave the original
    // high bytes unread even though the register was named at full width.
    if (Output && Op.NumInputs == 1 && Op.Inputs[0].isReg() &&
        Op.Inputs[0].Offset == Op.Output.Offset && Op.Output.Offset % 8 == 0 &&
        Op.MemoryOrdering == NdMemoryOrdering::None &&
        Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
        ((Op.Opcode == NdOp::INT_NOT && Op.Inputs[0].Size == Op.Output.Size) ||
         (Op.Opcode == NdOp::INT_ZEXT && Op.Inputs[0].Size < Op.Output.Size))) {
      unsigned Bytes = Op.Inputs[0].Size;
      while (Bytes && (Dead[Output->first] & (1u << (Bytes - 1))))
        --Bytes;
      // An actual incoming parameter retains its original access width.
      // Only shorten a use satisfied entirely by earlier local writes.
      if (const auto Local = LocalBytes.find(I); Local != LocalBytes.end() &&
                                                 Bytes <= Local->second &&
                                                 Bytes < Op.Inputs[0].Size)
        MaskedInputs[{I, 0}] = static_cast<uint8_t>(Bytes);
    }
    if (Output) {
      uint8_t Written = Output->second;
      if (const auto Merge = MergeWrites.find(I); Merge != MergeWrites.end())
        Written = static_cast<uint8_t>((1u << Merge->second) - 1);
      else if (Op.Output.Offset % 8 == 0 && Op.Output.Size == 4)
        Written = 0xFF; // x86-64's 32-bit writes also define the high half.
      Dead[Output->first] |= Written;
    }
    if (!Unobserved)
      for (unsigned In = 0; In < Op.NumInputs; ++In)
        if (const auto Input = Slice(Op.Inputs[In])) {
          uint8_t Read = Input->second;
          if (const auto At = MaskedInputs.find({I, In});
              At != MaskedInputs.end())
            Read &= static_cast<uint8_t>((1u << At->second) - 1);
          Dead[Input->first] &= ~Read;
        }
  }
  return Copies;
}

// MSVC 19.44 crashes when this helper type is function-local.
struct Spill {
  size_t Block = 0;
  size_t Op = 0;
  int64_t Displacement = 0;
};

// A list used only for integer arguments need not initialize fp_offset
// or test AL. Look for the three ordered va_start stores in the same
// entry block as the register saves. Spills on their own prove nothing.
struct IntegerListStart {
  static constexpr int64_t Word = sizeof(uint64_t);
  // gp_offset and the unused fp_offset occupy the first word.
  static constexpr int64_t ListBytes = 3 * Word;
  size_t Named = 0;
  int64_t List = 0;
  bool Overflow = false;
  bool Interrupted = false;
  bool Complete = false;

  void store(const LowOp &Op, std::optional<int64_t> To,
             std::optional<int64_t> Pointer,
             llvm::ArrayRef<std::optional<Spill>> Saved, int64_t StackBase) {
    const auto &V = Op.Inputs[1];
    if (Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default || !To ||
        !V.Size) {
      Interrupted = true;
      return;
    }
    // No partial overwrite of an incoming word can reach va_start.
    for (const auto &S : Saved)
      if (S && (*To <= S->Displacement
                    ? uint64_t(S->Displacement) - uint64_t(*To) < V.Size
                    : uint64_t(*To) - uint64_t(S->Displacement) < Word)) {
        Interrupted = true;
        return;
      }
    if (Named && V.Size == Word && Pointer) {
      if (!Overflow && *To == List + Word && *Pointer == StackBase) {
        Overflow = true;
        return;
      }
      const auto Span = int64_t(Saved.size()) * Word;
      if (Overflow && *To == List + 2 * Word && *Pointer <= -Span &&
          *Pointer % Word == 0 &&
          (List + ListBytes <= *Pointer || *Pointer + Span <= List)) {
        for (size_t K = Named; K < Saved.size(); ++K)
          if (!Saved[K] ||
              Saved[K]->Displacement != *Pointer + int64_t(K) * Word) {
            Interrupted = true;
            return;
          }
        Complete = true;
        return;
      }
    }
    // Other writes break the sequence, but can themselves start a list.
    Overflow = false;
    Named = 0;
    if (V.isConst() && V.Size == sizeof(uint32_t) &&
        !isAddressProvenance(V.Provenance) && V.Offset % Word == 0 &&
        V.Offset && V.Offset / Word < Saved.size() && *To <= -ListBytes &&
        *To % Word == 0) {
      Named = V.Offset / Word;
      List = *To;
    }
  }
};

/// A page-probe loop can split the variadic prologue before its test of AL.
/// Only cross the simple entry -> loop -> exit chain. The ordinary body
/// scan still sees all the loop's operations.
std::optional<std::pair<size_t, NdVar>>
probedPrologue(CallRegisterBodyView F, const BodyBlockIndex &Blocks,
               const NdVar &SP) {
  const LowBlock &Entry = F.Blocks.front();
  if (Entry.Succs.size() != 1)
    return std::nullopt;
  const auto Next = Blocks.indexOf(Entry.Succs.front());
  if (!Next || !*Next)
    return std::nullopt;
  const LowBlock &Loop = F.Blocks[*Next];
  if (Loop.Preds.size() != 2 || Loop.Succs.size() != 2 ||
      !Loop.hasSucc(Loop.Id) || !Loop.ExceptionalPreds.empty() ||
      !Loop.ExceptionalSuccs.empty())
    return std::nullopt;
  const int ExitId =
      Loop.Succs.front() == Loop.Id ? Loop.Succs.back() : Loop.Succs.front();
  const auto Exit = Blocks.indexOf(ExitId);
  if (!Exit || !*Exit || *Exit == *Next || F.Blocks[*Exit].Preds.size() != 1 ||
      F.Blocks[*Exit].Preds.front() != Loop.Id ||
      !F.Blocks[*Exit].ExceptionalPreds.empty())
    return std::nullopt;
  const auto Limit = stackProbeExitRegister(Loop, SP);
  if (!Limit)
    return std::nullopt;
  auto Interrupts = [](const LowOp &Op) {
    return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
           Op.Opcode == NdOp::INTRINSIC;
  };
  if (llvm::any_of(Entry.Ops, Interrupts))
    return std::nullopt;
  bool Stepped = false, Touched = false;
  const LowOp *Previous = nullptr;
  for (const LowOp &Op : Loop.Ops) {
    if (Interrupts(Op))
      return std::nullopt;
    if (Op.Output == SP) {
      if (Stepped || Op.Opcode != NdOp::INT_SUB || Op.NumInputs != 2 ||
          Op.Inputs[0] != SP || !Op.Inputs[1].isConst() ||
          !llvm::isPowerOf2_64(Op.Inputs[1].Offset))
        return std::nullopt;
      Stepped = true;
    } else if (Op.Output.isReg() &&
               registerFamilyOf(Arch::X64, Op.Output.Offset))
      return std::nullopt;
    if (Op.Opcode == NdOp::STORE) {
      if (!Stepped || Touched || Op.NumInputs != 2)
        return std::nullopt;
      // Effective addresses can be copied to an instruction temporary.
      if (Op.Inputs[0] != SP &&
          !(Previous && Previous->Opcode == NdOp::COPY &&
            Previous->Output.isTemp() && Previous->Output == Op.Inputs[0] &&
            Previous->NumInputs == 1 && Previous->Inputs[0] == SP))
        return std::nullopt;
      Touched = true;
    }
    Previous = &Op;
  }
  if (!Touched)
    return std::nullopt;
  return std::pair{*Exit, *Limit};
}

/// The stores of \p F, a System V function, that spill the incoming argument
/// registers to the register save area of a variadic prologue, as (block,
/// op) indices.  The prologue reads AL, the count of vector registers the
/// caller set, before writing RAX, branches on it around the vector register
/// spills, and stores the argument registers from the first variadic
/// position through the last, each still unwritten, to consecutive slots in
/// the same frame, in the entry block (GCC, optimizing Clang) or
/// where the branch rejoins (Clang -O0).  Such a spill reads no parameter: a
/// caller passes exactly the variadic arguments it sets.  The vector argument
/// registers spilled in the block a test of AL alone branches around are the
/// save area's too, which \p Effect records: a caller passes the vector
/// arguments AL counts.  Go code has no such prologue: Go passes a variadic
/// argument as a slice, and RAX is its first argument register, which
/// `runtime.spillArgs` stores with R8 and R9 into consecutive words.
std::set<std::pair<size_t, size_t>>
findRegisterSaveAreaSpills(const BinaryImage &Img, CallRegisterBodyView F,
                           const BodyBlockIndex &Blocks,
                           LocalRegisterEffect &Effect) {
  std::set<std::pair<size_t, size_t>> Spills;
  if (Img.Arch != Arch::X64 || Img.abiFormat() == BinaryFormat::COFF ||
      F.Blocks.empty() || isGoCode(Img, F.Blocks.front().StartAddr))
    return Spills;
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  const auto Layout = TRI.integerArgumentLayout(Img.abiFormat());
  const auto Registers = Layout.Registers;
  auto WritesGPR = [&](const LowBlock &Block) {
    return llvm::any_of(Block.Ops, [&](const LowOp &Op) {
      return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
             (Op.Output.isReg() && gprFamilyOf(Img.Arch, Op.Output.Offset));
    });
  };
  // Visit the entry, the optional vector stores and their join in order.
  // The skipped block leaves every integer register unchanged.
  llvm::SmallVector<size_t, 4> Prologue{0};
  const NdVar Stack = NdVar::reg(TRI.StackPointer, TRI.PointerSize);
  const auto Probe = probedPrologue(F, Blocks, Stack);
  if (Probe)
    Prologue.push_back(Probe->first);
  const size_t Test = Prologue.back();
  std::optional<size_t> VectorSpillBlock;
  const LowBlock &Entry = F.Blocks[Test];
  if (Entry.Succs.size() == 2)
    if (auto A = Blocks.indexOf(Entry.Succs[0]),
        B = Blocks.indexOf(Entry.Succs[1]);
        A && B)
      for (const auto &[Around, Join] :
           {std::pair{*A, *B}, std::pair{*B, *A}}) {
        const LowBlock &Skipped = F.Blocks[Around];
        if (Around != 0 && Join != 0 && Around != Test && Join != Test &&
            Skipped.Succs.size() == 1 &&
            Blocks.indexOf(Skipped.Succs.front()) == Join &&
            Skipped.Preds.size() == 1 && F.Blocks[Join].Preds.size() == 2 &&
            !WritesGPR(Skipped)) {
          Prologue.push_back(Around);
          Prologue.push_back(Join);
          VectorSpillBlock = Around;
          break;
        }
      }
  // Every nonempty integer suffix contains the last register. Without
  // that store or a conditional vector save, no slot needs tracking.
  const auto MaySpill = [&](size_t BI) {
    for (const LowOp &Op : F.Blocks[BI].Ops) {
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
        break;
      if (Op.Opcode == NdOp::STORE && Op.NumInputs >= 2 &&
          Op.Inputs[1].isReg() &&
          (BI == VectorSpillBlock ||
           (!Registers.empty() && Op.Inputs[1].Offset == Registers.back())))
        return true;
    }
    return false;
  };
  if (!llvm::any_of(Prologue, MaySpill))
    return Spills;
  // An optimizing compiler can form the save area's address once in an
  // argument register. Compare exact offsets from the entry stack pointer,
  // including stores that still use the stack or frame pointer directly.
  // Keep this local to the prologue: a variable offset would require the
  // whole body's scalar range analysis and cannot establish a fixed slot.
  const StackKey SP{false, TRI.StackPointer};
  StackAddressFlow Flow(Img, F, SP);
  StackState Frame{{SP, StackValue::at(0)}};
  auto SlotOf = [&](const NdVar &V) { return stackValueOf(Frame, V).exact(); };
  auto TrackAddress = [&](const LowOp &Op) {
    if ((Op.Opcode == NdOp::COPY && Op.NumInputs == 1) ||
        ((Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
         Op.NumInputs == 2 && Op.Inputs[1].isConst()))
      Flow.compute(Op, Frame);
    else
      Flow.set(Frame, Op.Output, {});
  };
  GPRFamilyMask Written = 0;
  bool ReadsVectorCount = false;
  // `test al, al` reads AL alone, where an alignment `push rax` reads RAX.
  bool TestsAL = false;
  std::vector<std::optional<Spill>> Stored(Registers.size());
  IntegerListStart IntegerList;
  const bool SingleEntry =
      Img.Format == BinaryFormat::ELF && Img.is64Bit() && Prologue.size() == 1;
  // The stack slots holding a register's incoming value, by family: GCC's
  // `push rax; pop rax` puts RAX back unchanged before `test al, al`.
  std::map<int64_t, unsigned> EntryValueSlots;
  // The temporaries a pop loads such an incoming value into, by family.
  std::map<uint64_t, unsigned> EntryValueTemps;
  auto EntryValueAt = [&](const NdVar &Address) -> std::optional<unsigned> {
    if (auto Slot = SlotOf(Address))
      if (auto It = EntryValueSlots.find(*Slot); It != EntryValueSlots.end())
        return It->second;
    return std::nullopt;
  };
  const std::optional<unsigned> VectorCount =
      gprFamilyOf(Img.Arch, x86reg::RAX);
  for (const size_t BI : Prologue) {
    const LowBlock &Block = F.Blocks[BI];
    if (Probe && BI == Test) {
      const auto Base = SlotOf(Probe->second), Before = SlotOf(Stack);
      if (!Base || !Before || *Base >= *Before)
        return {};
      // The loop may have touched old stack slots. Only use the stores
      // after it and restart with the stack offset proved on its exit.
      EntryValueSlots.clear();
      std::fill(Stored.begin(), Stored.end(), std::nullopt);
      ReadsVectorCount = false;
      Flow.set(Frame, Stack, StackValue::at(*Base));
    }
    EntryValueTemps.clear();
    std::erase_if(Frame, [](const auto &It) { return It.first.first; });
    if (BI == VectorSpillBlock && !TestsAL)
      continue;
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      const LowOp &Op = Block.Ops[I];
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
        break;
      if (BI == VectorSpillBlock) {
        if (Op.Output.isTemp())
          TrackAddress(Op);
        if (Op.Opcode != NdOp::STORE || Op.NumInputs < 2 ||
            !Op.Inputs[1].isReg() || !SlotOf(Op.Inputs[0]))
          continue;
        if (const auto Family = registerFamilyOf(Img.Arch, Op.Inputs[1].Offset);
            Family && Family->first >= kX64VectorFamilyBase &&
            Family->first < kX64VectorFamilyBase + kX64VectorArgumentFamilies &&
            Family->second == 0) {
          Spills.insert({BI, I});
          Effect.SavesVectorArguments = true;
        }
        continue;
      }
      for (uint8_t In = 0; In < Op.NumInputs; ++In)
        if (Op.Inputs[In].isReg() && VectorCount &&
            gprFamilyOf(Img.Arch, Op.Inputs[In].Offset) == VectorCount &&
            !((Written >> *VectorCount) & 1)) {
          ReadsVectorCount = true;
          TestsAL |= BI == Test && Op.Inputs[In].Offset == x86reg::RAX &&
                     Op.Inputs[In].Size == 1;
        }
      if (SingleEntry && !IntegerList.Interrupted && !IntegerList.Complete &&
          Op.Opcode == NdOp::STORE && Op.NumInputs >= 2)
        IntegerList.store(Op, SlotOf(Op.Inputs[0]), SlotOf(Op.Inputs[1]),
                          Stored, Layout.EntryStackBase);
      if (Op.Opcode == NdOp::STORE && Op.NumInputs >= 2 &&
          Op.Inputs[1].isReg() && Op.Inputs[1].Size == TRI.PointerSize)
        if (const auto Family = gprFamilyOf(Img.Arch, Op.Inputs[1].Offset);
            Family && !((Written >> *Family) & 1))
          if (auto Address = SlotOf(Op.Inputs[0]))
            EntryValueSlots[*Address] = *Family;
      if (Op.Opcode == NdOp::STORE && Op.NumInputs >= 2 &&
          Op.Inputs[1].isReg() && Op.Inputs[1].Size == TRI.PointerSize)
        for (size_t K = 0; K < Registers.size(); ++K)
          if (Op.Inputs[1].Offset == Registers[K] && !Stored[K] &&
              !((Written >> (Registers[K] / 8)) & 1))
            if (auto Address = SlotOf(Op.Inputs[0]))
              Stored[K] = Spill{BI, I, *Address};
      if (Op.Output.isTemp()) {
        EntryValueTemps.erase(Op.Output.Offset);
        if (Op.Opcode == NdOp::LOAD && Op.NumInputs >= 1 &&
            Op.Output.Size == TRI.PointerSize)
          if (auto Family = EntryValueAt(Op.Inputs[0]))
            EntryValueTemps[Op.Output.Offset] = *Family;
        TrackAddress(Op);
      }
      if (Op.Output.isReg())
        if (const auto Family = gprFamilyOf(Img.Arch, Op.Output.Offset)) {
          // Reloading a register's own incoming value leaves it unwritten.
          std::optional<unsigned> Reloaded;
          if (Op.Opcode == NdOp::LOAD && Op.NumInputs >= 1)
            Reloaded = EntryValueAt(Op.Inputs[0]);
          else if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
                   Op.Inputs[0].isTemp())
            if (auto It = EntryValueTemps.find(Op.Inputs[0].Offset);
                It != EntryValueTemps.end())
              Reloaded = It->second;
          if (Reloaded == *Family && Op.Output.Size == TRI.PointerSize &&
              !((Written >> *Family) & 1))
            continue;
          TrackAddress(Op);
          Written |= GPRFamilyMask(1) << *Family;
        }
    }
  }
  if (!ReadsVectorCount && !IntegerList.Complete)
    return Spills;
  // The save area holds the variadic registers through the last one; a named
  // parameter's own home slot lies elsewhere (GCC -O0).
  size_t First = Registers.size();
  while (First > 0 && Stored[First - 1]) {
    if (First < Registers.size()) {
      int64_t Next = 0;
      if (llvm::AddOverflow(Stored[First - 1]->Displacement,
                            int64_t(TRI.PointerSize), Next) ||
          Next != Stored[First]->Displacement)
        break;
    }
    --First;
  }
  if (!ReadsVectorCount && First != IntegerList.Named)
    return Spills;
  for (size_t K = First; K < Registers.size(); ++K)
    Spills.insert({Stored[K]->Block, Stored[K]->Op});
  // A later read of the whole RAX hides the initial AL test in a width
  // summary. Keep the independently established integer suffix so a caller
  // cannot treat the remaining reads as a fixed signature.
  if ((Effect.SavesVectorArguments ||
       (IntegerList.Complete && IntegerList.Named == First)) &&
      First > 0 && First < Registers.size())
    Effect.VariadicFrom = static_cast<int>(First);
  return Spills;
}

/// The register inputs of the ANDs in \p Block whose high bytes the other
/// operand masks: where that operand holds zero in every byte from some byte
/// up, the AND reads only the input's bytes below it (`xor eax, eax; sete
/// al; and eax, edx` reads DL of EDX, which `sete dl` wrote, and nothing it
/// was entered with).  Maps an op index and input to the bytes it reads.
/// Zero bytes are known only within the block, from constants no relocation
/// moves, zero extensions, copies, ANDs, ORs and XORs; a call or an opaque
/// operation forgets every register's, as blockScalarFacts does.  Only an
/// input whose remaining bytes the block wrote itself is narrowed: an
/// argument masked as it came (`and edi, 0xf`) keeps the width its own
/// definition types it at, so callers pass what they set.  A masked merge
/// (findMaskedMerges, \p MergeWrites) writes only its low bytes.
std::map<std::pair<size_t, unsigned>, uint8_t>
maskedAndInputBytes(const BinaryImage &Img, const LowBlock &Block,
                    const std::map<size_t, uint8_t> &MergeWrites,
                    std::map<size_t, uint8_t> &LocalBytes) {
  std::map<std::pair<size_t, unsigned>, uint8_t> Bytes;
  if ((Img.Arch != Arch::X64 && Img.Arch != Arch::X86) ||
      llvm::none_of(Block.Ops, [](const LowOp &Op) {
        return Op.Opcode == NdOp::INT_AND && Op.NumInputs == 2 &&
               (Op.Inputs[0].isReg() || Op.Inputs[1].isReg());
      }))
    return Bytes;
  constexpr size_t Families = kX64GPRBytes / 8;
  // A bit for each byte known to hold zero, by register family and by temp,
  // and how many low bytes of each family the block has written.
  std::array<uint8_t, Families> Registers{};
  std::array<uint8_t, Families> Written{};
  std::map<uint64_t, std::pair<uint16_t, uint8_t>> Temps;
  const auto Low = [](unsigned Count) {
    return static_cast<uint8_t>(Count >= 8 ? 0xFF : (1u << Count) - 1);
  };
  const auto Zero = [&](const NdVar &V) -> uint8_t {
    if (!V.Size || V.Size > 8)
      return 0;
    if (V.isConst()) {
      if (isAddressProvenance(V.Provenance) ||
          (V.Provenance == ConstantAddressProvenance::Unknown &&
           Img.isPotentiallyRelocatableAddress(V.Offset)))
        return 0;
      uint8_t Known = 0;
      for (unsigned Byte = 0; Byte < V.Size; ++Byte)
        if (!((V.Offset >> (Byte * 8)) & 0xFF))
          Known |= static_cast<uint8_t>(1u << Byte);
      return Known;
    }
    if (V.isTemp()) {
      const auto It = Temps.find(V.Offset);
      return It != Temps.end() && It->second.first == V.Size ? It->second.second
                                                             : 0;
    }
    if (V.isReg() && V.Offset < kX64GPRBytes && V.Offset % 8 + V.Size <= 8)
      return (Registers[V.Offset / 8] >> (V.Offset % 8)) & Low(V.Size);
    return 0;
  };
  va_t Address = InvalidVA;
  for (size_t I = 0; I < Block.Ops.size(); ++I) {
    const LowOp &Op = Block.Ops[I];
    if (Op.Addr != Address) {
      Temps.clear();
      Address = Op.Addr;
    }
    if (Op.Opcode == NdOp::INT_AND && Op.NumInputs == 2)
      for (unsigned K = 0; K < 2; ++K) {
        const NdVar &In = Op.Inputs[K];
        if (!In.isReg() || In.Offset >= kX64GPRBytes || In.Offset % 8 ||
            !In.Size || In.Size > 8)
          continue;
        const uint8_t Masked = Zero(Op.Inputs[1 - K]);
        unsigned Read = In.Size;
        while (Read && ((Masked >> (Read - 1)) & 1))
          --Read;
        if (Read < In.Size && Read <= Written[In.Offset / 8])
          Bytes[{I, K}] = static_cast<uint8_t>(Read);
      }
    uint8_t Result = 0;
    if (Op.Output.Size && Op.Output.Size <= 8) {
      if (isLowSelfXor(Op))
        Result = Low(Op.Output.Size);
      else if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1)
        Result = Zero(Op.Inputs[0]);
      else if (Op.Opcode == NdOp::INT_ZEXT && Op.NumInputs == 1 &&
               Op.Inputs[0].Size < Op.Output.Size)
        Result = Zero(Op.Inputs[0]) |
                 (Low(Op.Output.Size) & ~Low(Op.Inputs[0].Size));
      else if (Op.Opcode == NdOp::INT_AND && Op.NumInputs == 2)
        Result = Zero(Op.Inputs[0]) | Zero(Op.Inputs[1]);
      else if ((Op.Opcode == NdOp::INT_OR || Op.Opcode == NdOp::INT_XOR) &&
               Op.NumInputs == 2)
        Result = Zero(Op.Inputs[0]) & Zero(Op.Inputs[1]);
      Result &= Low(Op.Output.Size);
    }
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
        Op.Opcode == NdOp::INTRINSIC)
      Registers.fill(0);
    if (Op.Output.isReg() && Op.Output.Offset < kX64GPRBytes) {
      const unsigned Shift = Op.Output.Offset % 8;
      if (Shift + Op.Output.Size <= 8) {
        if (!Shift) {
          if ((Op.Opcode == NdOp::INT_NOT || Op.Opcode == NdOp::INT_ZEXT) &&
              Written[Op.Output.Offset / 8])
            LocalBytes.emplace(I, Written[Op.Output.Offset / 8]);
          const auto Merge = MergeWrites.find(I);
          Written[Op.Output.Offset / 8] =
              std::max<uint8_t>(Written[Op.Output.Offset / 8],
                                Merge != MergeWrites.end()
                                    ? Merge->second
                                    : static_cast<uint8_t>(Op.Output.Size));
        }
        uint8_t &Known = Registers[Op.Output.Offset / 8];
        Known = static_cast<uint8_t>((Known & ~(Low(Op.Output.Size) << Shift)) |
                                     (Result << Shift));
      } else
        for (uint64_t Family = Op.Output.Offset / 8;
             Family < Families &&
             Family * 8 < Op.Output.Offset + Op.Output.Size;
             ++Family)
          Registers[Family] = 0;
    } else if (Op.Output.isTemp()) {
      Temps.erase(Op.Output.Offset);
      if (Op.Output.Size && Op.Output.Size <= 8)
        Temps[Op.Output.Offset] = {Op.Output.Size, Result};
    }
  }
  return Bytes;
}

/// The argument registers each Linux syscall in \p Block names without
/// reading them.  The lifter keeps all six live so that each consumer can
/// choose; a syscall whose number the block sets before it, and whose arity
/// LinuxSyscallArguments.def verifies, reads only its own arguments (`exit`
/// reads RDI), as the emitters pass them.  Maps each op of such an
/// instruction to the registers it names but does not read.
std::map<size_t, llvm::ArrayRef<uint64_t>>
unreadSyscallArguments(const BinaryImage &Img, const LowBlock &Block) {
  std::map<size_t, llvm::ArrayRef<uint64_t>> Unread;
  if (Img.Arch != Arch::X64 || !runsUnderLinux(Img))
    return Unread;
  for (const LowInstructionBoundary &Boundary : Block.InstructionBoundaries) {
    const size_t First = Boundary.FirstOp;
    const size_t End =
        std::min<size_t>(First + Boundary.OpCount, Block.Ops.size());
    const bool Syscall =
        std::any_of(Block.Ops.begin() + First, Block.Ops.begin() + End,
                    [](const LowOp &Op) {
                      return Op.Opcode == NdOp::INTRINSIC && Op.NumInputs > 0 &&
                             Op.Inputs[0].isConst() &&
                             static_cast<Intrinsic>(Op.Inputs[0].Offset) ==
                                 Intrinsic::X64Syscall;
                    });
    if (!Syscall)
      continue;
    const std::optional<uint64_t> Number =
        blockRegisterConstant(Block.Ops, First, x86reg::RAX, 8);
    const std::optional<unsigned> Count =
        Number ? linuxX64SyscallArgumentCount(*Number) : std::nullopt;
    if (!Count || *Count >= std::size(kLinuxX64SyscallArgumentRegisters))
      continue;
    // The lift passes RDX:RSI and R8:R10 as one operand each, and LowToMed
    // passes zero in an operand, or a pair's half, the call does not read.
    const llvm::ArrayRef<uint64_t> Rest =
        llvm::ArrayRef(kLinuxX64SyscallArgumentRegisters)
            .drop_front(x64SyscallRegistersRead(*Count));
    for (size_t I = First; I < End; ++I)
      Unread[I] = Rest;
  }
  return Unread;
}

/// The scalar writes in \p Block that keep a vector register's upper lanes:
/// `t = SUBBYTES(X, k); X = CONCAT(t, low)` (`cvtsi2sd xmm0, edi` keeps
/// XMM0[127:64]), the CONCAT perhaps first into a temporary that is copied to
/// X.  The kept lanes are no read of X, and the write defines only its low k
/// bytes.  \p Writes maps the op writing X to k; \p Reads gets the
/// SUBBYTES.  Where the lanes are another register's (`vaddsd xmm2, xmm1,
/// xmm0` takes them from XMM1), \p Copies maps the op to that copy instead.
void findLaneMerges(Arch A, const LowBlock &Block,
                    std::map<size_t, uint8_t> &Writes, std::set<size_t> &Reads,
                    std::map<size_t, RegisterStep::RegisterCopy> &Copies) {
  auto Same = [](const NdVar &L, const NdVar &R) {
    return L.Space == R.Space && L.Offset == R.Offset && L.Size == R.Size;
  };
  for (size_t C = 0; C < Block.Ops.size(); ++C) {
    const LowOp &Concat = Block.Ops[C];
    if (Concat.Opcode != NdOp::CONCAT || Concat.NumInputs != 2 ||
        Concat.Output.Size != 16 || !Concat.Inputs[0].isTemp())
      continue;
    const unsigned Low = Concat.Inputs[1].Size;
    // The register the merge writes: CONCAT's own output, or the register a
    // following copy moves it to.
    size_t Write = C;
    std::optional<unsigned> Family = wholeVectorFamily(A, Concat.Output);
    if (!Family && Concat.Output.isTemp())
      for (size_t K = C + 1; K < Block.Ops.size() && !Family; ++K) {
        const LowOp &Copy = Block.Ops[K];
        if (Copy.Opcode == NdOp::COPY && Copy.NumInputs == 1 &&
            Same(Copy.Inputs[0], Concat.Output)) {
          Family = wholeVectorFamily(A, Copy.Output);
          Write = K;
        }
      }
    if (!Family || Low == 0 || Low >= 16)
      continue;
    const NdVar &Target = Block.Ops[Write].Output;
    // The kept lanes: a slice of a register at the low part's width, with no
    // write to that register between it and the merge.
    size_t Slice = C;
    while (Slice-- > 0 && !Same(Block.Ops[Slice].Output, Concat.Inputs[0]))
      ;
    if (Slice >= C)
      continue;
    const LowOp &Kept = Block.Ops[Slice];
    if (Kept.Opcode != NdOp::SUBBYTES || Kept.NumInputs != 2 ||
        !Kept.Inputs[1].isConst() || Kept.Inputs[1].Offset != Low)
      continue;
    const std::optional<unsigned> Source = wholeVectorFamily(A, Kept.Inputs[0]);
    if (!Source ||
        llvm::any_of(llvm::ArrayRef(Block.Ops).slice(Slice, Write - Slice),
                     [&](const LowOp &Op) {
                       return Op.Output.isReg() &&
                              sharesBytes(Op.Output, Kept.Inputs[0]);
                     }))
      continue;
    Reads.insert(Slice);
    if (Same(Kept.Inputs[0], Target))
      Writes[Write] = static_cast<uint8_t>(Low);
    else
      Copies[Write] = {static_cast<uint8_t>(*Family),
                       static_cast<uint8_t>(*Source),
                       static_cast<uint8_t>(Low)};
  }
}

/// A pop of an alignment slot may be unused up to a return, or up to a
/// direct tail call. Record the restored register in the latter case so
/// the target must prove it reads none of the value. Follow just one whole
/// copy out of the pop's temporary.
bool loadUsedOnlyAtExit(const LowBlock &Block, size_t Load,
                        const RegisterBlock &Summary,
                        const IntegerArgumentLayout &Layout,
                        std::optional<StackSlotArgumentRead::Observer> &Tail) {
  const std::vector<LowOp> &Ops = Block.Ops;
  if (Load + 1 >= Ops.size() || Summary.Steps.size() != Ops.size())
    return false;
  size_t Exit = Ops.size() - 1;
  // A rewritten tail jump has a synthetic return in the same instruction.
  if (Ops[Exit].Opcode == NdOp::RETURN && Ops[Exit - 1].Opcode == NdOp::CALL &&
      Ops[Exit - 1].Addr == Ops[Exit].Addr && Ops[Exit].NumInputs == 1 &&
      Ops[Exit].Inputs[0] == Ops[Exit - 1].Output)
    --Exit;
  const auto &End = Ops[Exit];
  const bool Returns = End.Opcode == NdOp::RETURN;
  if (!Returns &&
      ((End.Opcode != NdOp::BRANCH && End.Opcode != NdOp::CALL) ||
       End.NumInputs != 1 || !End.Inputs[0].isConst() || !Block.Succs.empty() ||
       !Block.ExceptionalSuccs.empty() || !Summary.Steps[Exit].TailCallee ||
       Summary.Steps[Exit].Callee != End.Inputs[0].Offset))
    return false;
  NdVar Holder = Ops[Load].Output;
  if ((!Holder.isTemp() && !Holder.isReg()) || !Holder.Size ||
      Holder.Size > std::numeric_limits<uint64_t>::digits)
    return false;
  // One bit per byte of the load that can still reach a reader. A write
  // to DH, for instance, leaves both DL and the upper six bytes of RDX.
  uint64_t Remaining = llvm::maskTrailingOnes<uint64_t>(Holder.Size);
  auto Bytes = [&](const NdVar &V) -> uint64_t {
    if (!sharesBytes(V, Holder))
      return 0;
    const uint64_t Begin = std::max(Holder.Offset, V.Offset);
    const uint64_t End =
        std::min(Holder.Offset + Holder.Size, V.Offset + V.Size);
    return llvm::maskTrailingOnes<uint64_t>(End - Begin)
           << (Begin - Holder.Offset);
  };
  bool Copied = Holder.isReg();
  for (size_t K = Load + 1; K < Exit; ++K) {
    const LowOp &Op = Ops[K];
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
        Op.Opcode == NdOp::INTRINSIC || Op.Opcode == NdOp::BRANCH ||
        Op.Opcode == NdOp::COND_BR || Op.Opcode == NdOp::INDIR_BR ||
        Op.Opcode == NdOp::RETURN)
      return false;
    if (llvm::any_of(llvm::ArrayRef(Op.Inputs, Op.NumInputs),
                     [&](const NdVar &In) { return Bytes(In) & Remaining; })) {
      // The pop's one whole copy into its register.
      if (!Copied && Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
          Op.Inputs[0] == Holder && Op.Output.isReg() &&
          Op.Output.Size == Holder.Size) {
        Holder = Op.Output;
        Copied = true;
        continue;
      }
      return false;
    }
    Remaining &= ~Bytes(Op.Output);
    if (!Remaining)
      return true;
  }
  if (Returns)
    return true;
  if (!Holder.isReg() || Holder.Size != sizeof(uint64_t) ||
      !llvm::is_contained(Layout.Registers, Holder.Offset))
    return false;
  Tail = StackSlotArgumentRead::Observer{
      End.Inputs[0].Offset, 0, static_cast<uint8_t>(Holder.Offset / 8)};
  return true;
}

/// Calls arrive in operation order during each block walk. Discard decoded
/// instruction slices only after the operation has passed their end.
const LowInstructionBoundary *
callBoundary(llvm::ArrayRef<LowInstructionBoundary> &Remaining, size_t Index,
             NdOp Opcode) {
  if (Opcode != NdOp::CALL && Opcode != NdOp::INDIR_CALL)
    return nullptr;
  while (!Remaining.empty()) {
    const auto &Boundary = Remaining.front();
    if (Index < Boundary.FirstOp)
      break;
    if (Index - Boundary.FirstOp < Boundary.OpCount)
      return &Boundary;
    Remaining = Remaining.drop_front();
  }
  return nullptr;
}

/// Bound the incoming stack-argument slots \p F reads: the body reads slot K
/// when it loads from the entry stack pointer plus EntryStackBase +
/// K * SlotBytes, directly or through a tail call made at the entry stack
/// pointer.  Anything that could read those slots out of sight makes the
/// bound unknown.
/// The routine whose stack-argument count bounds what the call at op \p I of
/// \p Block reads of the stack, keyed as solveCallRegisterEffects keys counts
/// and as the call's step names it: the callee (an import stub's own routine
/// for a stub the loader starts there), an import's stub or bound slot, or
/// the routine a function-pointer variable starts at.  InvalidVA for a call
/// no count bounds.
va_t stackArgumentReader(const BinaryImage &Img,
                         const std::map<va_t, va_t> *ArgumentSources,
                         CallRegisterBodyView F, const LowBlock &Block,
                         size_t I) {
  const LowOp &Op = Block.Ops[I];
  const bool DirectTarget = Op.NumInputs > 0 && Op.Inputs[0].isConst();
  if (Op.Opcode == NdOp::CALL) {
    if (!DirectTarget)
      return InvalidVA;
    const va_t Target = Op.Inputs[0].Offset;
    return importOwnRoutine(Img, ArgumentSources, Target).value_or(Target);
  }
  if (DirectTarget && !importCalleeName(Img, Op.Inputs[0].Offset).empty() &&
      !importOwnRoutine(Img, ArgumentSources, Op.Inputs[0].Offset))
    return Op.Inputs[0].Offset;
  return pointerVariableArgumentsFrom(ArgumentSources, F.Blocks, Block, I, Op,
                                      &Img.BoundObjectCells)
      .value_or(InvalidVA);
}

/// Untouched argument registers beyond the last register setup. Only a
/// store in the first outgoing slot can show they are forwarded too.
struct StackForwarding {
  GPRFamilyMask Registers;
  std::optional<int64_t> Offset;
};
using StackForwardings = llvm::DenseMap<RegisterStep *, StackForwarding>;

void summarizeIncomingStackReads(const BinaryImage &Img, CallRegisterBodyView F,
                                 const BodyBlockIndex &Blocks,
                                 const std::map<va_t, va_t> *ArgumentSources,
                                 const libc::StackProbeIndex *StackProbes,
                                 StackForwardings &Pending,
                                 LocalRegisterEffect &Effect) {
  if (Img.Arch != Arch::X64) {
    Effect.UnknownStackReads = true;
    return;
  }
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  const va_t Entry = F.Blocks.empty() ? InvalidVA : F.Blocks.front().StartAddr;
  const IntegerArgumentLayout Layout =
      TRI.integerArgumentLayout(Img.abiFormat());
  // Win64 reserves a home slot for each register argument just above the
  // return address; System V passes the first stack argument there.
  const bool HomeSlots = Layout.CallStackBase > 0;
  // An indirect Win64 call can forward untouched register arguments below
  // the first word above the home area. Use the stack walk's exact frame
  // coordinates. A load or an address kept by the caller makes it a local,
  // even if the use is in a block visited after the call.
  const bool CheckOutgoing = !Pending.empty();
  llvm::SmallVector<std::pair<int64_t, int64_t>, 0> OwnPlaces;
  const auto NoteOwnPlace = [&](StackValue A) {
    if (A.K == StackValue::Range && A.Lo < 0)
      OwnPlaces.emplace_back(A.Lo, A.Hi);
  };
  const StackKey SP{false, TRI.StackPointer};
  const size_t NumArgRegs = Layout.Registers.size();
  // The home slot of argument register K lies just above the return address.
  auto HomeSlot = [&](size_t K) {
    return static_cast<int64_t>(TRI.PointerSize + K * Layout.SlotBytes);
  };
  // Ordinary spills of an incoming argument register's low bytes to its own
  // home slot in the entry block, by register position: the spilling step.
  std::vector<std::optional<size_t>> HomeSpill(NumArgRegs);
  // Every store of a whole argument register to its own home slot, among which
  // those of a variadic prologue are (x64VariadicHomes).
  std::vector<X64HomeStore> HomeStores;
  // Home slots a load reads back, and those another value may be stored to.
  std::vector<bool> HomeLoaded(NumArgRegs), HomeStored(NumArgRegs);
  // The lowest incoming-area offset a pointer that escapes addresses, or that
  // a loop steps up from.
  std::optional<int64_t> LowestEscape;
  auto EscapesFrom = [&](int64_t Lowest) {
    if (Lowest >= static_cast<int64_t>(TRI.PointerSize))
      LowestEscape = std::min(LowestEscape.value_or(Lowest), Lowest);
  };
  // While the entry block first runs, the bytes of each spill that no store
  // has overwritten yet, until something could observe its slot: a load of
  // it, a call, or a pointer to the incoming area escaping.  A spill that
  // loses every byte first, with the store at the address kept here, is dead
  // (MedPrologueSaves drops it from the definition), so it reads no argument.
  std::vector<uint64_t> SpillBytes(NumArgRegs);
  std::vector<std::optional<va_t>> SpillDead(NumArgRegs);
  bool EntryRun = false, EntryDone = false;
  auto ObserveSpills = [&] {
    if (EntryRun)
      std::fill(SpillBytes.begin(), SpillBytes.end(), 0);
  };
  // A pointer at or above the home area can reach the incoming arguments.
  auto Escapes = [&](const StackValue &V) {
    const bool Reaches = V.K == StackValue::Unknown ||
                         (V.K == StackValue::Range &&
                          V.Hi >= static_cast<int64_t>(TRI.PointerSize));
    if (Reaches && V.K == StackValue::Range)
      EscapesFrom(V.Lo);
    if (Reaches)
      ObserveSpills();
    return Reaches;
  };
  StackAddressFlow Flow(Img, F, SP, StackProbes);
  // Argument registers the entry block writes before each of its operations;
  // a call clobbers them all, but for one of the stack probe.
  std::vector<uint8_t> EntryWrittenBefore;
  {
    uint8_t Written = 0;
    for (const LowOp &Op : F.Blocks.front().Ops) {
      EntryWrittenBefore.push_back(Written);
      if (Flow.probesStack(Op))
        continue;
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
        Written = 0xFF;
      else if (Op.Output.isReg())
        for (size_t K = 0; K < NumArgRegs; ++K)
          if (Op.Output.Offset / 8 == Layout.Registers[K] / 8)
            Written |= uint8_t(1u << K);
    }
  }
  // Pushes of argument registers into the frame, which may be alignment
  // pushes (StackSlotArgumentRead): each one's block and op, slot offset and
  // register position, whether something may read its slot, and the calls
  // that may read it as a stack argument.  A shrink-wrapped prologue pushes
  // after its block's early exit (bash's termsig_handler); what the register
  // holds there is the liveness solve's to trace.  A Win64 call finds the
  // callee's home slots at its stack pointer, not stack arguments.
  struct PushedArgument {
    size_t Block;
    size_t Op;
    int64_t Slot;
    size_t Register;
    bool Read = false;
    bool Overwritten = false;
    std::set<StackSlotArgumentRead::Observer> Observers;
  };
  std::vector<PushedArgument> Pushed;
  const int64_t SlotLast = static_cast<int64_t>(TRI.PointerSize) - 1;
  // What may read the pushed slots is gathered by one more pass over every
  // block once the stack offsets are final: the first pass may run a block
  // that reads a slot before the block that pushes it.
  bool Collecting = false;
  // A frame address that leaves this function's own code may reach any of
  // its slots, as C code steps back from a member to the object holding it.
  bool FrameEscaped = false;
  auto FrameEscapes = [&](const StackValue &V) {
    if (Collecting && (V.K == StackValue::Unknown ||
                       (V.K == StackValue::Range &&
                        V.Lo < static_cast<int64_t>(TRI.PointerSize))))
      FrameEscaped = true;
  };
  bool Unknown = false;
  bool ReturnsIncomingAddress = false;
  int StackArgs = 0, ExactStackArgs = 0;
  StackWordMask StackWordsRead = 0;
  auto ReadRange = [&](const StackValue &A, unsigned Bytes,
                       const LowBlock &Block, size_t I) {
    if (A.K == StackValue::Unknown) {
      ObserveSpills();
      Unknown = true;
      return;
    }
    if (A.K != StackValue::Range)
      return;
    int64_t Last;
    if (A.Hi == StackValue::NoUpperBound ||
        llvm::AddOverflow(A.Hi, int64_t(std::max(Bytes, 1u)) - 1, Last)) {
      EscapesFrom(A.Lo);
      ObserveSpills();
      Unknown = true;
      return;
    }
    if (CheckOutgoing && A.Lo < 0)
      OwnPlaces.emplace_back(A.Lo, Last);
    if (Collecting) {
      // Follow a load to the exit only if it overlaps a live push. A
      // single slot may have been pushed on several incoming paths.
      bool Check =
          A.Lo == A.Hi && Last < 0 && Block.Ops[I].Opcode == NdOp::LOAD;
      std::optional<StackSlotArgumentRead::Observer> Tail;
      for (PushedArgument &P : Pushed) {
        if (P.Read || P.Overwritten || A.Lo > P.Slot + SlotLast ||
            P.Slot > Last)
          continue;
        if (Check) {
          const auto &Steps = Effect.Blocks[&Block - F.Blocks.data()];
          if (loadUsedOnlyAtExit(Block, I, Steps, Layout, Tail) && !Tail)
            return;
          Check = false;
        }
        if (Tail)
          P.Observers.insert(*Tail);
        else
          P.Read = true;
      }
    }
    if (Last < 0)
      return;
    for (size_t K = 0; K < NumArgRegs; ++K)
      if (A.Lo < HomeSlot(K) + static_cast<int64_t>(Layout.SlotBytes) &&
          HomeSlot(K) <= Last) {
        HomeLoaded[K] = true;
        if (EntryRun)
          SpillBytes[K] = 0;
      }
    if (Last >= Layout.EntryStackBase) {
      const int64_t Count = static_cast<int64_t>(Layout.Registers.size()) +
                            (Last - Layout.EntryStackBase) / Layout.SlotBytes +
                            1;
      if (Count > std::numeric_limits<int>::max()) {
        Unknown = true;
      } else {
        StackArgs = std::max(StackArgs, static_cast<int>(Count));
        if (A.Lo == A.Hi)
          ExactStackArgs = std::max(ExactStackArgs, static_cast<int>(Count));
        StackWordsRead |= stackArgumentWords(Layout, A.Lo, Last);
      }
    }
  };
  // Once the reads are unknown there is only a va_list left to look for, and
  // only where the last argument register is homed, as every variadic
  // prologue does.
  auto Done = [&] {
    return Unknown &&
           (LowestEscape || llvm::none_of(HomeStores, [&](const auto &Store) {
              return Store.Position + 1 == NumArgRegs;
            }));
  };
  auto Run = [&](const LowBlock &Block, StackState &S) {
    EntryRun = !EntryDone && &Block == &F.Blocks.front();
    EntryDone |= EntryRun;
    const bool SingleEntry = EntryRun && Block.Preds.empty() &&
                             Block.ExceptionalPreds.empty() &&
                             Block.ExceptionalSuccs.empty();
    bool PendingPush = false;
    const auto FirstWord = [&]() -> std::optional<int64_t> {
      const auto At =
          stackValueOf(S, NdVar::reg(TRI.StackPointer, TRI.PointerSize))
              .exact();
      if (At && *At <= -Layout.CallStackBase - Layout.SlotBytes)
        return *At + Layout.CallStackBase;
      return std::nullopt;
    };
    std::optional<int64_t> StoredWord;
    // A partial overwrite invalidates the earlier scalar even if the new
    // store starts below the slot. A fresh setup can establish it again.
    const auto Overwrite = [&](StackValue A, unsigned Bytes) {
      if (!StoredWord || A.K == StackValue::Unrelated)
        return;
      const auto Written = A.shifted(0, std::max(Bytes, 1u) - 1);
      if (Written.K == StackValue::Unknown ||
          (Written.Lo <= *StoredWord + SlotLast && Written.Hi >= *StoredWord))
        StoredWord.reset();
    };
    llvm::ArrayRef<LowInstructionBoundary> Boundaries(
        Block.InstructionBoundaries);
    auto Set = [&](const NdVar &V, StackValue Value) { Flow.set(S, V, Value); };
    auto ArgumentsEscape = [&]() {
      for (uint64_t Reg : Layout.Registers)
        if (Escapes(stackValueOf(S, NdVar::reg(Reg, 8))))
          return true;
      return false;
    };
    for (size_t I = 0; I < Block.Ops.size() && !Done(); ++I) {
      const LowOp &Op = Block.Ops[I];
      // A guard tests the address, not the bytes at it. The following
      // load, not the guard, determines the range of incoming arguments.
      if (isDefaultAddressAlignmentGuard(Op) || Flow.guard(Block, I, S))
        continue;
      auto In = [&](unsigned K) {
        return K < Op.NumInputs ? stackValueOf(S, Op.Inputs[K]) : StackValue{};
      };
      const bool DirectTarget = Op.NumInputs > 0 && Op.Inputs[0].isConst();
      const auto LetOut = [&](unsigned K) {
        Unknown |= Escapes(In(K));
        FrameEscapes(In(K));
      };
      if (Op.Opcode != NdOp::INTRINSIC && computesUntracked(Op))
        for (unsigned K = 0; K < Op.NumInputs; ++K)
          LetOut(K);
      if (Flow.compute(Op, S)) {
        if (CheckOutgoing && Op.Output.isReg() &&
            Op.Output.Offset != TRI.StackPointer)
          NoteOwnPlace(stackValueOf(S, Op.Output));
        continue;
      }
      switch (Op.Opcode) {
      case NdOp::LOAD:
      case NdOp::ATOMIC_XCHG:
      case NdOp::ATOMIC_ADD:
      case NdOp::ATOMIC_CMPXCHG: {
        const StackValue Address = In(0);
        if (Op.Opcode != NdOp::LOAD || Address.K != StackValue::Unrelated)
          PendingPush = false;
        if (Op.MemoryAddressSpace == NdMemoryAddressSpace::Default)
          ReadRange(Address, Op.Output.Size, Block, I);
        else if (CheckOutgoing)
          NoteOwnPlace(Address);
        // An atomic also stores its value operands.
        for (unsigned K = 1; K < Op.NumInputs; ++K)
          LetOut(K);
        Set(Op.Output, {});
        continue;
      }
      case NdOp::STORE: {
        // Writing the slots reads none; storing a pointer to them lets
        // other code read them.
        LetOut(1);
        const StackValue A = In(0);
        if (CheckOutgoing && Op.NumInputs == 2) {
          NoteOwnPlace(In(1));
          if (const auto Slot = A.exact();
              Slot && *Slot < 0 && Slot == FirstWord()) {
            // A narrow scalar also occupies this slot. A later store
            // replaces the evidence at the same position.
            const auto &V = Op.Inputs[1];
            const bool Scalar =
                Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
                Op.MemoryOrdering == NdMemoryOrdering::None &&
                V.Size <= Layout.SlotBytes && llvm::isPowerOf2_64(V.Size) &&
                !(V.isReg() && TRI.isFrameOrLinkReg(V.Offset));
            StoredWord = Scalar ? Slot : std::nullopt;
          } else
            Overwrite(A, Op.Inputs[1].Size);
        }
        // GCC can reserve a local with push reg and immediately fill it
        // with another argument. Only the new value reaches later loads,
        // calls or frame escapes. Limit this kill to the first plain store
        // at the exact slot in a straight-line prefix with no observer.
        if (PendingPush) {
          Pushed.back().Overwritten =
              A.K == StackValue::Range && A.Lo == A.Hi &&
              A.Lo == Pushed.back().Slot && Op.NumInputs == 2 &&
              Op.Inputs[1].Size == TRI.PointerSize &&
              Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
              Op.MemoryOrdering == NdMemoryOrdering::None;
          PendingPush = false;
        }
        // A push of an argument register: a whole-register store at the new
        // stack pointer, below the entry one, at the same slot whenever its
        // block runs.
        if (!HomeSlots && Op.NumInputs == 2 &&
            Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
            Op.MemoryOrdering == NdMemoryOrdering::None &&
            Op.Inputs[1].isReg() && Op.Inputs[1].Size == TRI.PointerSize)
          if (const auto Register =
                  llvm::find(Layout.Registers, Op.Inputs[1].Offset);
              Register != Layout.Registers.end()) {
            const size_t BlockIndex =
                static_cast<size_t>(&Block - F.Blocks.data());
            const bool Exact =
                A.K == StackValue::Range && A.Lo == A.Hi && A.Lo < 0 &&
                stackValueOf(S, NdVar::reg(TRI.StackPointer, 8)) == A;
            const auto Known =
                llvm::find_if(Pushed, [&](const PushedArgument &P) {
                  return P.Block == BlockIndex && P.Op == I;
                });
            if (Known == Pushed.end()) {
              if (Exact && !Collecting) {
                PendingPush = SingleEntry &&
                              Op.Inputs[0] ==
                                  NdVar::reg(TRI.StackPointer, TRI.PointerSize);
                Pushed.push_back(
                    {BlockIndex, I, A.Lo,
                     static_cast<size_t>(Register - Layout.Registers.begin())});
              }
            } else if (!Exact || Known->Slot != A.Lo)
              Known->Read = true;
          }
        // An exact plain store kills the bytes of a pending spill it covers.
        if (EntryRun && A.K == StackValue::Range && A.Lo == A.Hi &&
            Op.NumInputs == 2 &&
            Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
            Op.MemoryOrdering == NdMemoryOrdering::None)
          for (size_t K = 0; K < NumArgRegs; ++K)
            for (unsigned Byte = 0; SpillBytes[K] && Byte < 64; ++Byte)
              if ((SpillBytes[K] >> Byte) & 1) {
                const int64_t At = HomeSlot(K) + Byte;
                if (At >= A.Lo && At - A.Lo < Op.Inputs[1].Size &&
                    !(SpillBytes[K] &= ~(uint64_t{1} << Byte)))
                  SpillDead[K] = Op.Addr;
              }
        if (HomeSlots &&
            Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
            Op.MemoryOrdering == NdMemoryOrdering::None &&
            A.K == StackValue::Range && A.Lo == A.Hi && Op.NumInputs == 2 &&
            Op.Inputs[1].isReg() && Op.Inputs[1].Size &&
            Op.Inputs[1].Size <= Layout.SlotBytes)
          for (size_t K = 0; K < NumArgRegs; ++K)
            if (A.Lo == HomeSlot(K) &&
                Op.Inputs[1].Offset == Layout.Registers[K]) {
              const X64HomeStore Home{
                  K, static_cast<size_t>(&Block - F.Blocks.data()), I};
              if (Op.Inputs[1].Size == Layout.SlotBytes &&
                  llvm::none_of(HomeStores, [&](const X64HomeStore &Known) {
                    return Known.Position == K && Known.Block == Home.Block;
                  }))
                HomeStores.push_back(Home);
              if (Home.Block || ((EntryWrittenBefore[I] >> K) & 1))
                continue;
              HomeSpill[K] = I;
              if (EntryRun) {
                SpillBytes[K] = (uint64_t{2} << (Op.Inputs[1].Size - 1)) - 1;
                SpillDead[K].reset();
              }
            }
        if (HomeSlots && A.K == StackValue::Range)
          for (size_t K = 0; K < NumArgRegs; ++K)
            if (A.Lo < HomeSlot(K) + static_cast<int64_t>(Layout.SlotBytes) &&
                HomeSlot(K) - A.Hi < static_cast<int64_t>(Op.Inputs[1].Size) &&
                (&Block != &F.Blocks.front() || HomeSpill[K] != I))
              HomeStored[K] = true;
        continue;
      }
      case NdOp::RETURN:
        // The caller can dereference a returned incoming-area address.
        // This is an observer, not evidence for a variadic forwarding call.
        for (unsigned K = 0; K < Op.NumInputs; ++K) {
          ReturnsIncomingAddress |= Escapes(In(K));
          FrameEscapes(In(K));
        }
        Unknown |= ReturnsIncomingAddress;
        continue;
      case NdOp::CALL:
      case NdOp::INDIR_CALL:
      case NdOp::BRANCH:
      case NdOp::COND_BR:
      case NdOp::INDIR_BR:
        break;
      default: {
        if (Op.Opcode == NdOp::INTRINSIC) {
          PendingPush = false;
          const auto Access = x64_walk::floatingAccess(Op);
          if (Access) {
            if (Access->Writes)
              Overwrite(In(Access->Address), Access->Bytes);
            else
              ReadRange(In(Access->Address), Access->Bytes, Block, I);
          }
          // Only a bounded read accounts for the use of the address.
          for (unsigned K = 0; K < Op.NumInputs; ++K)
            if (!Access || Access->Writes || K != Access->Address)
              LetOut(K);
        }
        // Whole-word arithmetic can still yield an address (masking
        // alignment bits, for example). Preserve its dependence even when
        // the offset is no longer affine.
        Flow.obscure(Block, I, S);
        continue;
      }
      }
      // Control transfer.
      PendingPush = false;
      const bool LeavesFunction =
          (Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR)
              ? DirectTarget && !Blocks.startsAt(Op.Inputs[0].Offset)
              : Op.Opcode != NdOp::INDIR_BR || Block.Succs.empty();
      if (!LeavesFunction)
        continue;
      const auto *Boundary = callBoundary(Boundaries, I, Op.Opcode);
      const bool TailCall =
          Boundary && Boundary->Control == LowInstructionControl::TailCall;
      // A handler its exception enters can read this frame's home slots.
      ObserveSpills();
      Unknown |= ArgumentsEscape();
      // Code outside this function may read any register but the stack and
      // frame pointers, which the convention keeps for it.
      if (Collecting)
        for (uint64_t Family = 0; Family < kX64GPRBytes; Family += 8)
          if (Family != TRI.StackPointer && Family != TRI.FramePointer)
            FrameEscapes(stackValueOf(S, NdVar::reg(Family, 8)));
      if ((Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
          !TailCall) {
        if (CheckOutgoing && Op.Opcode == NdOp::INDIR_CALL) {
          auto &Step = Effect.Blocks[&Block - F.Blocks.data()].Steps[I];
          // The stack join can widen on a later visit. Only its final
          // answer counts, including the loss of an exact offset.
          if (auto It = Pending.find(&Step); It != Pending.end())
            It->second.Offset = StoredWord && StoredWord == FirstWord()
                                    ? StoredWord
                                    : std::nullopt;
        }
        StoredWord.reset();
        // A returning callee reads its own slots, below this function's, and
        // leaves nothing in the registers it may clobber: the convention's,
        // so a Win64 RSI or RDI keeps an incoming-area address across it, or
        // all but the stack and frame pointers in Go code.
        const va_t Callee = Op.Opcode == NdOp::CALL && DirectTarget
                                ? Op.Inputs[0].Offset
                                : InvalidVA;
        // A pushed slot at or above the call's stack pointer is a stack
        // argument the callee may read, at the position its distance makes.
        if (Collecting && !Pushed.empty()) {
          const StackValue At =
              stackValueOf(S, NdVar::reg(TRI.StackPointer, 8));
          const va_t Reader =
              stackArgumentReader(Img, ArgumentSources, F, Block, I);
          for (PushedArgument &P : Pushed) {
            if (P.Read)
              continue;
            if (At.K != StackValue::Range || At.Lo != At.Hi) {
              P.Read = true;
              continue;
            }
            if (P.Slot < At.Lo)
              continue;
            const int64_t Position =
                static_cast<int64_t>(NumArgRegs) +
                (P.Slot - At.Lo) / static_cast<int64_t>(Layout.SlotBytes);
            P.Observers.insert(
                {Reader, static_cast<int>(std::min<int64_t>(
                             Position, std::numeric_limits<int>::max()))});
          }
        }
        const CallRegisterContract Contract =
            callRegisterContractOf(Img, Entry, Callee);
        const std::optional<uint64_t> Result =
            goCallResultRegister(Img, Contract, Callee);
        for (uint64_t Family = 0; Family < kX64GPRBytes; Family += 8)
          if (!(Contract == CallRegisterContract::Platform
                    ? TRI.isCallPreserved(Family, 8, Img.abiFormat())
                    : goContractKeptBytes(TRI, Contract, Family, 8, Result) ==
                          8) &&
              StackKey{false, Family} != SP)
            S.erase(StackKey{false, Family});
        continue;
      }
      // A tail call hands this function's stack to its target: a function,
      // or an import by the stub or slot it names, whose stack arguments its
      // prototype may fix (solveCallRegisterEffects).
      const bool EntryStack =
          stackValueOf(S, NdVar::reg(TRI.StackPointer, 8)) == StackValue::at(0);
      const bool ImportTarget =
          DirectTarget && Op.Opcode != NdOp::INDIR_BR &&
          (Op.Opcode == NdOp::INDIR_CALL
               ? !importCalleeName(Img, Op.Inputs[0].Offset).empty()
               : Img.findImportAt(Op.Inputs[0].Offset) != nullptr) &&
          !importOwnRoutine(Img, ArgumentSources, Op.Inputs[0].Offset);
      const std::optional<va_t> ArgumentsFrom =
          ImportTarget
              ? std::nullopt
              : pointerVariableArgumentsFrom(ArgumentSources, F.Blocks, Block,
                                             I, Op, &Img.BoundObjectCells);
      if (DirectTarget && EntryStack &&
          (ImportTarget ||
           (Op.Opcode != NdOp::INDIR_CALL && Op.Opcode != NdOp::INDIR_BR)))
        Effect.StackTailCallees.insert(Op.Inputs[0].Offset);
      else if (EntryStack && ArgumentsFrom)
        Effect.StackTailCallees.insert(*ArgumentsFrom);
      else
        Unknown = true;
    }
  };

  std::vector<std::optional<StackState>> BlockEntry(F.Blocks.size());
  std::vector<unsigned> Visits(F.Blocks.size());
  BlockEntry[0] = StackState{{SP, StackValue::at(0)}};
  std::deque<size_t> Work{0};
  // An Itanium landing pad runs in this frame. The unwinder enters it with
  // the stack pointer and the preserved registers of the call that threw,
  // which ends each block unwinding into it (unwindsFromBlockEndCall). A pad
  // another edge enters starts as an unreached block does, below.
  std::vector<bool> PadOfCalls(F.Blocks.size());
  for (size_t BI = 0; BI < F.Blocks.size(); ++BI)
    PadOfCalls[BI] =
        !F.Blocks[BI].ExceptionalPreds.empty() &&
        llvm::all_of(F.Blocks[BI].ExceptionalPreds,
                     [&](const ExceptionalEdge &Edge) {
                       const auto From = Blocks.indexOf(Edge.BlockId);
                       return isItaniumLandingPad(Edge.Kind) && From &&
                              unwindsFromBlockEndCall(F.Blocks[*From], Edge);
                     });
  auto Enter = [&](int SuccId, const StackState &S) {
    const auto Next = Blocks.indexOf(SuccId);
    if (!Next)
      return;
    const size_t Succ = *Next;
    if (!BlockEntry[Succ]) {
      BlockEntry[Succ] = S;
      Work.push_back(Succ);
      return;
    }
    const bool Widen = ++Visits[Succ] > limits::kMaxStackOffsetJoinVisits;
    if (joinStackState(*BlockEntry[Succ], S, Widen))
      Work.push_back(Succ);
  };
  auto Drain = [&]() {
    while (!Work.empty() && !Done()) {
      const size_t BI = Work.front();
      Work.pop_front();
      StackState S = *BlockEntry[BI];
      Run(F.Blocks[BI], S);
      for (int SuccId : F.Blocks[BI].Succs)
        Enter(SuccId, S);
      for (const ExceptionalEdge &Edge : F.Blocks[BI].ExceptionalSuccs)
        if (const auto Pad = Blocks.indexOf(Edge.BlockId);
            Pad && PadOfCalls[*Pad])
          Enter(Edge.BlockId, S);
    }
  };
  Drain();
  // A block no edge reaches (a handler the unwinder enters) runs with a stack
  // and frame pointer this summary does not know.
  const StackKey FP{false, TRI.FramePointer};
  for (size_t BI = 0; BI < F.Blocks.size() && !Unknown; ++BI) {
    if (BlockEntry[BI])
      continue;
    BlockEntry[BI] =
        StackState{{SP, StackValue::unknown()}, {FP, StackValue::unknown()}};
    Work.push_back(BI);
    Drain();
  }
  // A caller passes only the variadic arguments it sets, so the stores that
  // home them read none.  Any other spill that no load reads back, with no
  // pointer to the incoming area escaping, reads nothing either: only this
  // function could observe its home slots.
  int VariadicFrom = -1;
  if (LowestEscape && !ReturnsIncomingAddress)
    for (const X64HomeStore &Home :
         x64VariadicHomes(Img, F, *LowestEscape, HomeStores, StackProbes)) {
      if (VariadicFrom < 0)
        VariadicFrom = static_cast<int>(Home.Position);
      if (auto Family = gprFamilyOf(Img.Arch, Layout.Registers[Home.Position]))
        Effect.Blocks[Home.Block].Steps[Home.Op].Reads[*Family] = 0;
    }
  // The runtime enters this function's SEH filters and termination handlers,
  // and its C++ catch blocks and unwind actions, with its EstablisherFrame,
  // and the home slots lie at fixed offsets from that frame.  So such a
  // callback can read a spill that this body never loads back: MSVC's code
  // reads a parameter it needs from there.  Every such spill counts, also one
  // that no callback reads, so the function may take a parameter that nothing
  // uses.
  const ExceptionFunction *Exception =
      HomeSlots
          ? Img.ExceptionMetadata.findFunctionEntry(F.Blocks.front().StartAddr)
          : nullptr;
  const bool CallbacksSeeHomes =
      Exception && coff_loader::callbacksReceiveFrame(*Exception);
  // One that is dead counts where a fault, or a call the C++ states cover, can
  // enter them before its slot is overwritten.
  const auto CallbackBefore = [&](va_t Overwrite) {
    if (!CallbacksSeeHomes)
      return false;
    const auto Faults = [&](const SEHScopeRecord &S) {
      return S.GuardedRange.Begin < Overwrite &&
             F.Blocks.front().StartAddr < S.GuardedRange.End;
    };
    const auto Raises = [&](const CxxIPState &S) {
      return S.State >= 0 && S.IP < Overwrite;
    };
    return (Exception->SEH && llvm::any_of(Exception->SEH->Scopes, Faults)) ||
           (Exception->Cxx && llvm::any_of(Exception->Cxx->IPMap, Raises));
  };
  // What lies above a function a processor exception enters is the machine
  // frame, no caller's arguments.
  if (Exception && x64EntryMachineFrameBytes(*Exception, Entry, F.Blocks)) {
    StackArgs = ExactStackArgs = 0;
    StackWordsRead = 0;
  }
  // Only this body, and code it hands an address, sees the slots of a
  // function with no handler of its own.
  const bool OwnSlots =
      HomeSlots && VariadicFrom < 0 &&
      !(Exception && (Exception->SEH || Exception->Cxx || Exception->Itanium));
  // A slot a local took over holds the register for a while at most: which
  // reads find it there takes a walk of its own.
  bool Shared = false;
  for (size_t K = 0; K < NumArgRegs; ++K) {
    if (!HomeSpill[K])
      continue;
    const bool Dead = SpillDead[K] && !CallbackBefore(*SpillDead[K]);
    const bool Reads =
        !Dead &&
        (VariadicFrom >= 0 ? static_cast<int>(K) < VariadicFrom
                           : Unknown || HomeLoaded[K] || CallbacksSeeHomes);
    if (Reads)
      Shared |= OwnSlots && (HomeStored[K] || (Unknown && !HomeLoaded[K]));
    else if (OwnSlots)
      Effect.UnreadHomeSpills.push_back(
          F.Blocks.front().Ops[*HomeSpill[K]].Addr);
    if (auto Family = gprFamilyOf(Img.Arch, Layout.Registers[K]);
        Family && !Reads)
      Effect.Blocks.front().Steps[*HomeSpill[K]].Reads[*Family] = 0;
  }
  if (Shared)
    for (X64HomeSpill &Spill : x64HomeSpills(Img, F, StackProbes)) {
      const auto Family =
          gprFamilyOf(Img.Arch, Layout.Registers[Spill.Position]);
      RegisterStep &Step = Effect.Blocks.front().Steps[Spill.Op];
      if (Spill.Read || !Family || !Step.Reads[*Family] || Step.SlotRead >= 0)
        continue;
      const va_t Store = F.Blocks.front().Ops[Spill.Op].Addr;
      if (Spill.Readers.empty()) {
        Effect.UnreadHomeSpills.push_back(Store);
      } else {
        StackSlotArgumentRead Read;
        Read.Family = static_cast<uint8_t>(*Family);
        Read.Width = Step.Reads[*Family];
        Read.Readers = std::move(Spill.Readers);
        Read.Spill = Store;
        Read.Local = Spill.Local;
        Step.SlotRead = static_cast<int32_t>(Effect.SlotReads.size());
        Effect.SlotReads.push_back(std::move(Read));
      }
      Step.Reads[*Family] = 0;
    }
  // A push no code of this function loads back and no frame address it lets
  // out reaches is read only where a call may read its slot as a stack
  // argument.
  if (!Pushed.empty() && !Unknown && !ReturnsIncomingAddress) {
    Collecting = true;
    for (size_t BI = 0; BI < F.Blocks.size() && !Unknown; ++BI)
      if (BlockEntry[BI]) {
        StackState S = *BlockEntry[BI];
        Run(F.Blocks[BI], S);
      }
  }
  const bool FrameObserved = Unknown || ReturnsIncomingAddress || FrameEscaped;
  if (CheckOutgoing && !Unknown) {
    // Order the ranges by first byte and keep the furthest last byte so
    // far. A wide read may start below a slot and cross a shorter read
    // before reaching it. Find the first range to reach the slot.
    llvm::sort(OwnPlaces);
    for (size_t I = 1; I < OwnPlaces.size(); ++I)
      OwnPlaces[I].second =
          std::max(OwnPlaces[I].second, OwnPlaces[I - 1].second);
    for (const auto &[Step, Forward] : Pending) {
      if (!Forward.Offset)
        continue;
      const auto At = llvm::lower_bound(OwnPlaces, *Forward.Offset,
                                        [](const auto &Range, int64_t First) {
                                          return Range.second < First;
                                        });
      if (At != OwnPlaces.end() && At->first <= *Forward.Offset + SlotLast)
        continue;
      for (uint64_t Reg : Layout.Registers)
        if (Forward.Registers & familyBit(Img.Arch, Reg))
          addRead(Img.Arch, Step->Reads, Reg, Layout.SlotBytes);
    }
  }
  for (PushedArgument &P : Pushed) {
    const auto Family = gprFamilyOf(Img.Arch, Layout.Registers[P.Register]);
    if (!Family || (!P.Overwritten && (P.Read || FrameObserved)))
      continue;
    RegisterStep &Step = Effect.Blocks[P.Block].Steps[P.Op];
    if (!Step.Reads[*Family] || Step.SlotRead >= 0)
      continue;
    StackSlotArgumentRead Read;
    Read.Family = static_cast<uint8_t>(*Family);
    Read.Width = Step.Reads[*Family];
    if (!P.Overwritten)
      Read.Observers.assign(P.Observers.begin(), P.Observers.end());
    Step.Reads[*Family] = 0;
    Step.SlotRead = static_cast<int32_t>(Effect.SlotReads.size());
    Effect.SlotReads.push_back(std::move(Read));
  }
  if (HomeSlots)
    Effect.VariadicFrom = VariadicFrom;
  Effect.UnknownStackReads |= Unknown;
  Effect.StackArgs = StackArgs;
  Effect.ExactStackArgs = ExactStackArgs;
  Effect.StackWordsRead = StackWordsRead;
}
// A constant SELECT consumes just one arm. Track scalar facts within a block
// using the shared LowIR evaluator, so call-graph summaries and MedIR agree
// about conditional implicit inputs. Memory and relocated addresses are never
// sampled, and calls/opaque effects invalidate register facts.
struct BlockScalarFacts {
  using Fact = std::pair<uint16_t, uint64_t>;
  using RegisterFacts = std::map<uint64_t, Fact>;
  std::map<size_t, unsigned> SelectedArms;
  llvm::SmallVector<size_t, 1> CpuidSubleafIgnored;
  RegisterFacts Registers;
  std::optional<bool> BranchTaken;
};

bool isX86CpuidQuery(const LowOp &Op) {
  return Op.Opcode == NdOp::INTRINSIC && Op.NumInputs == 3 &&
         Op.Inputs[0].isConst() && Op.Inputs[0].Size == sizeof(Intrinsic) &&
         Op.Inputs[0].Offset == static_cast<uint64_t>(Intrinsic::Cpuid) &&
         Op.Inputs[1] == NdVar::reg(x86reg::RAX, 4) &&
         Op.Inputs[2] == NdVar::reg(x86reg::RCX, 4);
}

BlockScalarFacts
blockScalarFacts(const BinaryImage &Img, const LowBlock &Block, bool KeepExit,
                 BlockScalarFacts::RegisterFacts Incoming = {}) {
  BlockScalarFacts Facts;
  const bool X86 = Img.Arch == Arch::X64 || Img.Arch == Arch::X86;
  if (!KeepExit &&
      std::none_of(Block.Ops.begin(), Block.Ops.end(), [&](const LowOp &O) {
        return O.Opcode == NdOp::SELECT || (X86 && isX86CpuidQuery(O));
      }))
    return Facts;
  auto &Registers = Facts.Registers;
  Registers = std::move(Incoming);
  std::map<uint64_t, BlockScalarFacts::Fact> Temps;
  auto Value = [&](const NdVar &V) -> std::optional<uint64_t> {
    if (!V.Size || V.Size > 8)
      return std::nullopt;
    const uint64_t Mask = UINT64_MAX >> ((8 - V.Size) * 8);
    if (V.isConst()) {
      if (isAddressProvenance(V.Provenance) ||
          (V.Provenance == ConstantAddressProvenance::Unknown &&
           Img.isPotentiallyRelocatableAddress(V.Offset)))
        return std::nullopt;
      return V.Offset & Mask;
    }
    if (V.isTemp()) {
      const auto It = Temps.find(V.Offset);
      return It != Temps.end() && It->second.first == V.Size
                 ? std::optional<uint64_t>{It->second.second}
                 : std::nullopt;
    }
    if (V.isReg()) {
      auto It = Registers.upper_bound(V.Offset);
      if (It != Registers.begin()) {
        --It;
        const auto [Width, Bits] = It->second;
        const uint64_t Delta = V.Offset - It->first;
        if (V.Size <= Width && Delta <= Width - V.Size)
          return (Bits >> (Delta * 8)) & Mask;
      }
    }
    return std::nullopt;
  };
  va_t Address = InvalidVA;
  for (size_t I = 0; I < Block.Ops.size(); ++I) {
    const auto &O = Block.Ops[I];
    if (O.Addr != Address) {
      Temps.clear();
      Address = O.Addr;
    }
    std::optional<uint64_t> Result;
    if (O.MemoryOrdering == NdMemoryOrdering::None &&
        O.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
      if (KeepExit && O.Opcode == NdOp::COND_BR && O.NumInputs == 2) {
        if (const auto Condition = Value(O.Inputs[1]))
          Facts.BranchTaken = *Condition != 0;
      } else if (O.Opcode == NdOp::SELECT && O.NumInputs == 3 &&
                 O.Output.Size && (O.Output.isReg() || O.Output.isTemp()) &&
                 O.Inputs[1].Size == O.Output.Size &&
                 O.Inputs[2].Size == O.Output.Size) {
        if (auto C = Value(O.Inputs[0])) {
          Facts.SelectedArms[I] = *C ? 1 : 2;
          Result = Value(O.Inputs[Facts.SelectedArms[I]]);
        }
      } else if (!KeepExit && X86 && isX86CpuidQuery(O)) {
        // A leaf that ignores ECX (x86CpuidLeafIgnoresSubleaf), as leaf 0's
        // maximum basic leaf and vendor ID does.  The block-local proof
        // cannot cross a call or an unknown EAX write.
        if (const auto Leaf = Value(O.Inputs[1]);
            Leaf && x86CpuidLeafIgnoresSubleaf(*Leaf))
          Facts.CpuidSubleafIgnored.push_back(I);
      } else
        Result = lowScalarConstantResult(O, Value);
    }
    if (O.Opcode == NdOp::CALL || O.Opcode == NdOp::INDIR_CALL ||
        O.Opcode == NdOp::INTRINSIC)
      Registers.clear();
    if (O.Output.isReg()) {
      const auto &V = O.Output;
      for (auto It = Registers.begin(); It != Registers.end();) {
        const auto Base = It->first;
        const bool Overlap = Base >= V.Offset
                                 ? Base - V.Offset < V.Size
                                 : V.Offset - Base < It->second.first;
        It = Overlap ? Registers.erase(It) : std::next(It);
      }
      if (Result)
        Registers[V.Offset] = {V.Size, *Result};
    } else if (O.Output.isTemp()) {
      Temps.erase(O.Output.Offset);
      if (Result)
        Temps[O.Output.Offset] = {O.Output.Size, *Result};
    }
  }
  return Facts;
}

/// Inspect only bounded, complete call-free bodies with ordinary internal
/// edges and no independent or exceptional entries. Other bodies keep unknown
/// state. The caller already owns the block index used by register summaries.
bool canSummarizeExitConstants(const BinaryImage &Img, CallRegisterBodyView F,
                               const BodyBlockIndex &Blocks) {
  if (Img.Arch != Arch::X64 || !F.Complete || F.UnsafeIndirectBranches ||
      F.HasIndependentRoots || F.Blocks.empty() || !Blocks.uniqueIDs())
    return false;
  size_t Operations = 0;
  for (const LowBlock &Block : F.Blocks) {
    if (Block.Ops.empty() || !Block.ExceptionalPreds.empty() ||
        !Block.ExceptionalSuccs.empty() ||
        Block.Ops.size() > limits::kMaxCallExitConstantOps - Operations)
      return false;
    Operations += Block.Ops.size();
  }
  bool Returns = false;
  bool WritesExtraRegister = false;
  const TargetRegInfo &Registers = getTargetRegInfo(Img.Arch);
  for (const LowBlock &Block : F.Blocks) {
    for (int Succ : Block.Succs)
      if (!Blocks.indexOf(Succ))
        return false;
    const auto Last = Block.Ops.back().Opcode;
    if (Last == NdOp::RETURN) {
      if (!Block.Succs.empty())
        return false;
      Returns = true;
    } else if (Last == NdOp::BRANCH || Last == NdOp::COND_BR) {
      if (Block.Succs.empty())
        return false;
    } else if (Block.Succs.size() != 1 || Block.EndAddr <= Block.StartAddr ||
               Block.EndAddr !=
                   F.Blocks[*Blocks.indexOf(Block.Succs.front())].StartAddr)
      return false;
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      const NdVar &Output = Block.Ops[I].Output;
      if (Output.isReg() && Output.Size == sizeof(uint64_t) &&
          gprFamilyOf(Img.Arch, Output.Offset) &&
          Output.Offset % sizeof(uint64_t) == 0 &&
          Output.Offset != Registers.StackPointer &&
          !Registers.isReturnReg(Output.Offset))
        WritesExtraRegister = true;
      const auto Opcode = Block.Ops[I].Opcode;
      if (Opcode == NdOp::CALL || Opcode == NdOp::INDIR_CALL ||
          Opcode == NdOp::INTRINSIC || Opcode == NdOp::INDIR_BR ||
          ((Opcode == NdOp::RETURN || Opcode == NdOp::BRANCH ||
            Opcode == NdOp::COND_BR) &&
           I + 1 != Block.Ops.size()))
        return false;
    }
  }
  return Returns && WritesExtraRegister;
}

// Keep only self-contained scalar bodies with an extra register result. CPUID
// is ordered and must run exactly once; source expansion clones its
// multi-result definition rather than independently recomputing any of its
// returned words.
std::shared_ptr<const std::vector<LowOp>>
registerLeaf(const BinaryImage &Image, CallRegisterBodyView Body,
             const GPRExitConstants &Constants) {
  if (Image.Arch != Arch::X64 || !Body.Complete ||
      Body.UnsafeIndirectBranches || Body.HasIndependentRoots ||
      Body.Blocks.size() != 1)
    return {};
  const auto &Block = Body.Blocks.front();
  if (const auto *Exception =
          Image.ExceptionMetadata.findFunction(Block.StartAddr);
      Exception && (Exception->Personality != ExceptionPersonality::None ||
                    Exception->ParseStatus != ExceptionParseStatus::Complete))
    return {};
  if (!Block.Preds.empty() || !Block.Succs.empty() ||
      !Block.ExceptionalPreds.empty() || !Block.ExceptionalSuccs.empty() ||
      Block.Ops.empty() ||
      Block.Ops.size() > limits::ir::kSourceRegisterLeafOps)
    return {};
  const auto &Return = Block.Ops.back();
  const auto *Encoding = Image.readVA(Return.Addr, 1);
  if (Return.Opcode != NdOp::RETURN || Return.NumInputs != 1 ||
      Return.Inputs[0] != NdVar::reg(x86reg::RAX, 8) || !Encoding ||
      *Encoding != 0xC3)
    return {};
  const auto &Registers = getTargetRegInfo(Image.Arch);
  auto Scalar = [&](const NdVar &Value) {
    if (!Value.Size)
      return true;
    if (Value.Size > sizeof(uint64_t))
      return false;
    if (Value.isConst())
      return Value.Provenance != ConstantAddressProvenance::Address &&
             Value.Provenance != ConstantAddressProvenance::CodeAddress &&
             Value.Provenance != ConstantAddressProvenance::DataAddress &&
             Value.Provenance != ConstantAddressProvenance::AddressFragment &&
             !Image.isPotentiallyRelocatableAddress(Value.Offset);
    return Value.isTemp() ||
           (Value.isReg() && ((gprFamilyOf(Image.Arch, Value.Offset) &&
                               Value.Offset / 8 != x86reg::RSP / 8) ||
                              Registers.isFlag(Value.Offset, Value.Size)));
  };
  bool HasQuery = false;
  bool HasScalarResult = false;
  for (size_t I = 0; I + 1 < Block.Ops.size(); ++I) {
    const auto &Op = Block.Ops[I];
    // CLD/STD change control state outside the projected GPR results, even
    // when this caller has no explicit read of the direction flag.
    if (Op.Output.isReg() && Op.Output.Offset == x86reg::DF)
      return {};
    if (Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        !Scalar(Op.Output))
      return {};
    for (unsigned K = 0; K < Op.NumInputs; ++K)
      if (!Scalar(Op.Inputs[K]))
        return {};
    if (!HasQuery && !HasScalarResult && Op.Output.isReg())
      if (const auto Family = gprFamilyOf(Image.Arch, Op.Output.Offset)) {
        const uint64_t Register = *Family * sizeof(uint64_t);
        // Ordinary return-only leaves need no retained body. Scalar constants
        // already have the smaller shared exit summary; keep a body only for
        // another volatile result which that summary cannot represent.
        HasScalarResult = Register != Registers.IntReturnReg &&
                          !Registers.isCallPreserved(Register, sizeof(uint64_t),
                                                     Image.abiFormat()) &&
                          llvm::none_of(Constants, [&](const auto &Constant) {
                            return Constant.first == Register;
                          });
      }
    switch (Op.Opcode) {
    case NdOp::COPY:
    case NdOp::INT_ADD:
    case NdOp::INT_SUB:
    case NdOp::INT_AND:
    case NdOp::INT_OR:
    case NdOp::INT_XOR:
    case NdOp::INT_LEFT:
    case NdOp::INT_RIGHT:
    case NdOp::INT_ASHR:
    case NdOp::INT_MULT:
    case NdOp::INT_EQUAL:
    case NdOp::INT_NOTEQUAL:
    case NdOp::INT_LESS:
    case NdOp::INT_SLESS:
    case NdOp::INT_LESSEQUAL:
    case NdOp::INT_SLESSEQUAL:
    case NdOp::INT_ZEXT:
    case NdOp::INT_SEXT:
    case NdOp::INT_NEGATE:
    case NdOp::INT_NOT:
    case NdOp::INT_CARRY:
    case NdOp::INT_SOVF:
    case NdOp::INT_SBOR:
    case NdOp::BOOL_AND:
    case NdOp::BOOL_OR:
    case NdOp::BOOL_XOR:
    case NdOp::BOOL_NOT:
    case NdOp::SUBBYTES:
    case NdOp::CONCAT:
    case NdOp::POPCOUNT:
    case NdOp::SELECT:
      break;
    case NdOp::INTRINSIC:
      if (Op.NumInputs != 3 || !Op.Inputs[0].isConst() ||
          Op.Inputs[0].Offset != static_cast<unsigned>(Intrinsic::Cpuid))
        return {};
      HasQuery = true;
      break;
    default:
      return {};
    }
  }
  return HasQuery || HasScalarResult
             ? std::make_shared<const std::vector<LowOp>>(Block.Ops)
             : nullptr;
}

GPRExitConstants scalarExitConstants(const BinaryImage &Img,
                                     const BlockScalarFacts &Facts) {
  GPRExitConstants Constants;
  const TargetRegInfo &Registers = getTargetRegInfo(Img.Arch);
  for (const auto &[Register, Fact] : Facts.Registers) {
    const auto Family = gprFamilyOf(Img.Arch, Register);
    if (Family && Register == *Family * sizeof(uint64_t) &&
        Register != Registers.StackPointer &&
        !Registers.isReturnReg(Register) && Fact.first == sizeof(uint64_t) &&
        !Img.isPotentiallyRelocatableAddress(Fact.second))
      Constants.emplace_back(Register, Fact.second);
  }
  return Constants;
}

/// Intersect exact register facts after every predecessor has completed. The
/// ordinary entry starts unknown. Cyclic regions retain the existing local
/// proof: their joins start unknown and only unique successors inherit facts.
/// Each block is evaluated once under the existing operation bound, without a
/// symbolic fixed point. Instruction temporaries never cross block boundaries.
GPRExitConstants scalarExitConstants(const BinaryImage &Img,
                                     CallRegisterBodyView F,
                                     const BodyBlockIndex &Blocks) {
  if (F.Blocks.size() == 1)
    return scalarExitConstants(Img,
                               blockScalarFacts(Img, F.Blocks.front(), true));
  const size_t Count = F.Blocks.size();
  std::vector<size_t> IncomingEdges(Count);
  std::vector<llvm::SmallVector<size_t, 2>> Children(Count);
  for (size_t I = 0; I < Count; ++I)
    for (int Succ : F.Blocks[I].Succs) {
      const size_t Next = *Blocks.indexOf(Succ);
      ++IncomingEdges[Next];
      Children[I].push_back(Next);
    }
  std::vector<size_t> Remaining = IncomingEdges;
  std::vector<BlockScalarFacts::RegisterFacts> Incoming(Count);
  std::vector<size_t> Work;
  for (size_t I = 0; I < Count; ++I)
    if (I == 0 || !IncomingEdges[I])
      Work.push_back(I);

  GPRExitConstants Constants;
  bool FirstReturn = true;
  const auto ObserveReturn = [&](const BlockScalarFacts &Facts) {
    const auto Values = scalarExitConstants(Img, Facts);
    if (FirstReturn) {
      Constants = Values;
      FirstReturn = false;
    } else
      llvm::erase_if(Constants, [&](const auto &Value) {
        return !llvm::is_contained(Values, Value);
      });
  };
  std::vector<bool> Visited(Count);
  size_t Completed = 0;
  for (bool JoinPredecessors : {true, false}) {
    if (!JoinPredecessors)
      for (size_t I = 0; I < Count; ++I)
        if (!Visited[I] && IncomingEdges[I] != 1) {
          // A pending backedge cannot prove the join's state. Discard even
          // agreeing values from predecessors that have already completed.
          Incoming[I].clear();
          Work.push_back(I);
        }
    while (!Work.empty()) {
      const size_t I = Work.back();
      Work.pop_back();
      Visited[I] = true;
      ++Completed;
      auto Facts =
          blockScalarFacts(Img, F.Blocks[I], true, std::move(Incoming[I]));
      if (F.Blocks[I].Ops.back().Opcode == NdOp::RETURN)
        ObserveReturn(Facts);
      for (size_t K = 0; K < Children[I].size(); ++K) {
        const size_t Next = Children[I][K];
        if (Next == 0 || Visited[Next] ||
            (!JoinPredecessors && IncomingEdges[Next] != 1))
          continue;
        auto &Into = Incoming[Next];
        if (Remaining[Next] == IncomingEdges[Next])
          Into = K + 1 == Children[I].size() ? std::move(Facts.Registers)
                                             : Facts.Registers;
        else
          std::erase_if(Into, [&](const auto &Value) {
            const auto At = Facts.Registers.find(Value.first);
            return At == Facts.Registers.end() || At->second != Value.second;
          });
        if (--Remaining[Next] == 0)
          Work.push_back(Next);
      }
    }
    if (Completed == Count)
      return Constants;
  }
  for (size_t I = 0; I < Count; ++I)
    if (!Visited[I] && F.Blocks[I].Ops.back().Opcode == NdOp::RETURN)
      ObserveReturn(blockScalarFacts(Img, F.Blocks[I], true));
  return Constants;
}

/// The families a call Go code makes may change where no summary bounds the
/// callee (LocalRegisterEffect::CallClobbers): every tracked one but the
/// stack and frame pointers, whose values Go keeps across any call.
GPRFamilyMask goCodeCallClobbers(Arch A) {
  GPRFamilyMask Mask = ((GPRFamilyMask(1) << 16) - 1) |
                       vectorArgumentFamilies(kX64VectorArgumentFamilies);
  if (A == Arch::X64)
    Mask &= ~((GPRFamilyMask(1) << (x86reg::RSP / 8)) |
              (GPRFamilyMask(1) << (x86reg::RBP / 8)));
  return Mask;
}

/// The effect Go documents for a runtime write barrier (GoWriteBarrierKind),
/// whatever its body appears to do: it writes the register it returns buffer
/// space in, if any, and the vector registers, and reads only the address and
/// pointer of the store it performs and, on amd64, the goroutine register.
/// Its body saves and restores the rest around a call this summary would
/// Whether the code of \p Block before op \p Index loads the stack pointer
/// from memory (`mov rsp, [rbx]`), as a routine that resumes saved state does
/// before it jumps there: `gogo<>` takes the stack, the frame pointer and the
/// closure context from a gobuf and jumps to its saved PC, and longjmp does
/// the same with a jmp_buf.  What runs next runs on that state's stack.
bool loadsStackPointerBefore(const BinaryImage &Img, const LowBlock &Block,
                             size_t Index) {
  const uint64_t StackPointer = getTargetRegInfo(Img.Arch).StackPointer;
  std::set<uint64_t> Loaded;
  for (size_t I = 0; I < Index && I < Block.Ops.size(); ++I) {
    const LowOp &Op = Block.Ops[I];
    const bool Loads = Op.Opcode == NdOp::LOAD;
    if (Op.Output.isReg() && Op.Output.Offset == StackPointer &&
        Op.Output.Size >= 4 &&
        (Loads || (Op.Opcode == NdOp::COPY && Op.NumInputs >= 1 &&
                   Op.Inputs[0].isTemp() && Loaded.count(Op.Inputs[0].Offset))))
      return true;
    if (!Op.Output.isTemp())
      continue;
    if (Loads)
      Loaded.insert(Op.Output.Offset);
    else
      Loaded.erase(Op.Output.Offset);
  }
  return false;
}

/// Record the registers the call at op \p Call forwards unchanged. A
/// register the setup writes and then reads, e.g. to load the target, does
/// not establish an earlier position. Win64 shares integer and vector
/// positions, so a scalar written only for this call can establish one too.
/// Return the remaining candidates for the stack walk to resolve, without
/// rescanning the setup after the stack offsets are known.
GPRFamilyMask readForwardedArguments(const BinaryImage &Img,
                                     const LowBlock &Block, size_t Call,
                                     GPRReadWidths &Reads) {
  const auto &TRI = getTargetRegInfo(Img.Arch);
  const auto Format = Img.abiFormat();
  const auto Arguments = TRI.integerArgumentLayout(Format).Registers;
  const auto Vectors = Img.Arch == Arch::X64 && Format == BinaryFormat::COFF
                           ? TRI.floatingParamRegs(Format)
                           : llvm::ArrayRef<uint64_t>();
  const auto &Target = Block.Ops[Call];
  const bool Shared = !Vectors.empty() && Block.ExceptionalPreds.empty() &&
                      Target.NumInputs == 1 && !Target.Inputs[0].isConst();

  // The first write encountered walking backwards is the reaching one.
  // Inputs of that same operation read the old value, so process them last.
  GPRFamilyMask Written = 0, Read = 0, Set = 0;
  uint8_t VectorWritten = 0, VectorRead = 0;
  int LastScalar = -1;
  bool Stored = false;
  for (size_t I = Call + 1; I-- > 0;) {
    const auto &Op = Block.Ops[I];
    if (I != Call) {
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)
        break;
      Stored |= Op.Opcode == NdOp::STORE;
      if (Op.Output.isReg()) {
        if (const auto Family = gprFamilyOf(Img.Arch, Op.Output.Offset)) {
          const auto Bit = GPRFamilyMask{1} << *Family;
          if (!((Written | Read) & Bit))
            Set |= Bit;
          Written |= Bit;
        } else if (!Vectors.empty()) {
          const auto It = llvm::find(Vectors, Op.Output.Offset);
          if (It != Vectors.end()) {
            const auto Slot = static_cast<int>(It - Vectors.begin());
            const auto Bit = 1u << Slot;
            if (Shared && Slot > LastScalar && Slot > 0 &&
                !((VectorWritten | VectorRead) & Bit)) {
              const auto Bytes =
                  call_argument_detail::scalarBytes(Block.Ops, I);
              if (Bytes == sizeof(float) || Bytes == sizeof(double))
                LastScalar = Slot;
            }
            VectorWritten |= Bit;
          }
        }
      }
    }
    for (unsigned In = 0; In < Op.NumInputs; ++In) {
      const NdVar &V = Op.Inputs[In];
      if (!V.isReg())
        continue;
      if (const auto Family = gprFamilyOf(Img.Arch, V.Offset))
        Read |= GPRFamilyMask{1} << *Family;
      else if (Shared && V.Offset >= Vectors.front())
        if (const auto Slot =
                call_argument_detail::registerOf(Vectors, TRI.VecRegStride, V))
          VectorRead |= 1u << *Slot;
    }
  }
  // An untouched lower slot carries an incoming word only when a later
  // position is established. A vector write occupies its entire slot.
  GPRFamilyMask Pending = 0;
  bool Later = false;
  for (size_t K = Arguments.size(); K-- > 0;) {
    const auto Family = gprFamilyOf(Img.Arch, Arguments[K]);
    if (!Family)
      continue;
    const auto Bit = GPRFamilyMask{1} << *Family;
    if (!(Written & Bit) &&
        (K >= Vectors.size() || !((VectorWritten >> K) & 1))) {
      if (Later)
        addRead(Img.Arch, Reads, Arguments[K], familyBytes(*Family));
      else
        Pending |= Bit;
    }
    Later |= (Set & Bit) || static_cast<int>(K) == LastScalar;
  }
  return Shared && Stored ? Pending : 0;
}

/// otherwise take to change them.
LocalRegisterEffect goWriteBarrierEffect(Arch A,
                                         const GoWriteBarrier &Barrier) {
  LocalRegisterEffect Effect;
  Effect.Writes = vectorArgumentFamilies(kX64VectorArgumentFamilies);
  if (const std::optional<uint64_t> Buffer =
          goWriteBarrierResult(A, Barrier.Kind))
    Effect.Writes |= familyBit(A, *Buffer);
  RegisterStep Read;
  if (Barrier.Kind == GoWriteBarrierKind::Store) {
    addRead(A, Read.Reads, Barrier.Destination, 8);
    addRead(A, Read.Reads, Barrier.Value, 8);
  }
  // The buffer barriers' shared body reads the bytes wanted where it
  // returns their space.
  if (Barrier.Kind == GoWriteBarrierKind::BufferBody)
    if (const std::optional<uint64_t> Size =
            goWriteBarrierResult(A, Barrier.Kind))
      addRead(A, Read.Reads, *Size, 8);
  // `MOVQ g_m(R14), R13`: the barrier finds its buffer through the
  // goroutine in R14 (arm64's R28 is no tracked family).
  if (A == Arch::X64)
    addRead(A, Read.Reads, x86reg::R14, 8);
  Effect.Blocks.resize(1);
  Effect.Blocks.front().Steps.push_back(Read);
  return Effect;
}

} // namespace

std::optional<unsigned> gprFamilyOf(Arch A, uint64_t RegOff) {
  // AArch64 X0-X15 occupy the same 8-byte slots as x86-64 RAX-R15, and i386
  // EAX-EDI the low halves of the first eight. X16-X30 and SP stay outside
  // the mask: an untracked register is never preserved.
  const uint64_t Tracked = A == Arch::X86 ? 8 * 8 : kX64GPRBytes;
  if ((A != Arch::X64 && A != Arch::AArch64 && A != Arch::X86) ||
      RegOff >= Tracked)
    return std::nullopt;
  return static_cast<unsigned>(RegOff / 8);
}

std::optional<std::pair<unsigned, unsigned>> registerFamilyOf(Arch A,
                                                              uint64_t RegOff) {
  if (const auto Family = gprFamilyOf(A, RegOff))
    return std::pair{*Family, static_cast<unsigned>(RegOff % 8)};
  if (A != Arch::X64 || RegOff < x86reg::VectorBase)
    return std::nullopt;
  const uint64_t Index =
      (RegOff - x86reg::VectorBase) / x86reg::VectorRegStride;
  const uint64_t Offset =
      (RegOff - x86reg::VectorBase) % x86reg::VectorRegStride;
  if (Index >= kX64VectorArgumentFamilies || Offset >= 16)
    return std::nullopt;
  return std::pair{kX64VectorFamilyBase + static_cast<unsigned>(Index),
                   static_cast<unsigned>(Offset)};
}

bool callPreservesRegisterBytes(Arch A, uint32_t Preserved, uint64_t RegOff,
                                uint16_t Size) {
  if (const auto Family = gprFamilyOf(A, RegOff))
    return Size && Size <= 8 - RegOff % 8 && ((Preserved >> *Family) & 1);
  const auto Family = registerFamilyOf(A, RegOff);
  return Family && Family->first >= kX64VectorFamilyBase &&
         ((Preserved >> Family->first) & 1) && Family->second + Size <= 16;
}

namespace {
/// Whether \p Step only reads and writes registers: it names no routine,
/// leaves for nowhere and copies no vector register.
bool isPlainStep(const RegisterStep &Step) {
  return Step.Callee == InvalidVA && !Step.TailCallee &&
         !Step.UnknownTailCall && !Step.VectorCopy && !Step.Bitwise &&
         !Step.LocalByte && !Step.UnknownCall &&
         Step.ImportCallee == InvalidVA && Step.ArgumentsFrom == InvalidVA &&
         !Step.Exits && !Step.FixedArguments && !Step.FixedTailCall &&
         !Step.CpuidIgnoresSubleaf && Step.SlotRead < 0;
}

/// Whether \p Step enters code of its own.  A call writes its result after
/// its callee has read what it was entered with.
bool entersCallee(const RegisterStep &Step) {
  return Step.FixedArguments || Step.UnknownTailCall || Step.UnknownCall ||
         Step.Callee != InvalidVA;
}

/// Whether \p Step writes XMM0, or part of it.
bool writesVectorResult(const RegisterStep &Step) {
  return ((Step.Kills >> kX64VectorFamilyBase) & 1) ||
         Step.LowWrites[kX64VectorFamilyBase];
}

// A plain operation usually reads only one or two families. The width
// array has one byte per family. Read groups in little-endian order so
// the lowest nonzero byte always identifies the first remaining family.
void joinUncoveredReads(RegisterStep &First, const RegisterStep &Second) {
  static_assert(std::tuple_size_v<GPRReadWidths> % sizeof(uint64_t) == 0);
  for (size_t Begin = 0; Begin < Second.Reads.size();
       Begin += sizeof(uint64_t)) {
    auto Run = llvm::support::endian::read64le(Second.Reads.data() + Begin);
    while (Run) {
      const unsigned Byte = std::countr_zero(Run) / 8;
      const auto Family = Begin + Byte;
      const bool Killed = (First.Kills >> Family) & 1;
      if (!Killed && Second.Reads[Family] > First.LowWrites[Family])
        First.Reads[Family] =
            std::max(First.Reads[Family], Second.Reads[Family]);
      Run &= ~(uint64_t{0xff} << (Byte * 8));
    }
  }
}
} // namespace

/// Join each run of plain steps into one step with the same effect on the
/// bytes live before it.  Backward, a plain step ends the life of the
/// families it kills and of a read no wider than its low write there, then
/// makes each family live as wide as it reads it.  For one family, with \c T
/// its low-write width (the whole family where killed), that is
/// \c max(R, w > T ? w : 0) of the width \c w live after it.  Two such steps,
/// \c First then \c Second, are the one step whose \c T is the larger of
/// theirs and whose \c R is \c First's read joined with \c Second's where
/// \c First does not satisfy it.  entryLiveWidths reads plain steps only so,
/// and every other reader of a summary looks only at steps that are not
/// plain, so the summary answers as before with a step per run instead of
/// one per instruction.
void joinPlainSteps(LocalRegisterEffect &Effect) {
  for (RegisterBlock &Block : Effect.Blocks) {
    std::vector<RegisterStep> &Steps = Block.Steps;
    // The write that leaves XMM0 as the block ends keeps its own width, which
    // is the result's (returnedScalarBytes).
    size_t Result = Steps.size();
    while (Result-- > 0 && !writesVectorResult(Steps[Result]))
      ;
    size_t Kept = 0;
    bool PreviousPlain = false;
    for (size_t I = 0; I < Steps.size(); ++I) {
      const bool Plain = isPlainStep(Steps[I]);
      if (PreviousPlain && I != Result && Plain) {
        RegisterStep &First = Steps[Kept - 1];
        const RegisterStep &Second = Steps[I];
        joinUncoveredReads(First, Second);
        joinReads(First.LowWrites, Second.LowWrites);
        First.Kills |= Second.Kills;
        continue;
      }
      PreviousPlain = Plain;
      if (Kept != I)
        Steps[Kept] = std::move(Steps[I]);
      ++Kept;
    }
    // A summary is kept across runs: release the steps it no longer has.
    Steps.resize(Kept);
    Steps.shrink_to_fit();
  }
}

LocalRegisterEffect
localRegisterEffect(const BinaryImage &Img, const LowFunc &F,
                    const libc::NoReturnTargetIndex *NoReturnTargets,
                    const std::map<va_t, GPRReadWidths> *FixedCallReads,
                    const std::map<va_t, va_t> *ArgumentSources,
                    const libc::StackProbeIndex *StackProbes) {
  return localRegisterEffect(Img, CallRegisterBodyView(F), NoReturnTargets,
                             FixedCallReads, ArgumentSources, StackProbes);
}

namespace {
/// A joined guard can select a scratch register only on the arm that wrote it.
/// Follow the guard until each incoming register is read or fully overwritten.
/// A known latch must select its real successor on every trip.
GPRFamilyMask guardedLeafArgumentWrites(const BinaryImage &Img,
                                        CallRegisterBodyView F,
                                        const LocalRegisterEffect &Effect) {
  if (llvm::none_of(F.Blocks,
                    [](const LowBlock &B) { return B.Preds.size() > 1; }) ||
      llvm::none_of(F.Blocks, [](const LowBlock &B) {
        return llvm::any_of(B.Ops, [](const LowOp &O) {
          return (O.Opcode == NdOp::INT_LEFT || O.Opcode == NdOp::INT_RIGHT ||
                  O.Opcode == NdOp::INT_ASHR) &&
                 O.NumInputs == 2 && !O.Inputs[1].isConst();
        });
      }))
    return 0;

  const auto Args =
      getTargetRegInfo(Img.Arch).integerParamRegs(Img.abiFormat());
  struct BlockDemand {
    GPRFamilyMask Reads = 0;
    GPRFamilyMask Writes = 0;
  };
  llvm::SmallVector<BlockDemand, 8> Demand;
  GPRFamilyMask Read = 0, Written = 0;
  for (const RegisterBlock &B : Effect.Blocks) {
    auto &D = Demand.emplace_back();
    for (const RegisterStep &S : B.Steps) {
      if (!isPlainStep(S) && !S.LocalByte && !S.Exits)
        return 0;
      for (uint64_t Reg : Args) {
        const unsigned Family = Reg / 8;
        const auto Bit = GPRFamilyMask{1} << Family;
        if (S.Reads[Family] && !(D.Writes & Bit))
          D.Reads |= Bit;
      }
      D.Writes |= S.Kills;
    }
    Read |= D.Reads;
    Written |= D.Writes;
  }
  GPRFamilyMask Candidates = Read & Written;
  if (!Candidates)
    return 0;

  using State =
      std::tuple<size_t, GPRFamilyMask, BlockScalarFacts::RegisterFacts>;
  std::set<State> Seen;
  llvm::SmallVector<const State *, 8> Pending;
  Pending.push_back(
      &*Seen.emplace(0, Candidates, BlockScalarFacts::RegisterFacts{}).first);
  size_t Work = limits::kMaxCallExitConstantOps;
  while (Candidates && !Pending.empty()) {
    const auto &[I, Incoming, Registers] = *Pending.pop_back_val();
    const LowBlock &Block = F.Blocks[I];
    const auto &Succs = Effect.Blocks[I].Succs;
    const size_t Cost = 1 + Block.Ops.size() + Registers.size() + Succs.size();
    if (Cost > Work)
      return 0;
    Work -= Cost;
    Candidates &= ~(Incoming & Demand[I].Reads);
    const auto Unwritten = Incoming & Candidates & ~Demand[I].Writes;
    if (!Unwritten || Succs.empty())
      continue;

    const LowOp &Last = Block.Ops.back();
    const bool Conditional = Last.Opcode == NdOp::COND_BR;
    if (Conditional &&
        (Succs.size() != 2 || Last.NumInputs != 2 ||
         !Last.Inputs[0].isConst() ||
         (F.Blocks[Succs[0]].StartAddr == Last.Inputs[0].Offset) ==
             (F.Blocks[Succs[1]].StartAddr == Last.Inputs[0].Offset)))
      return 0;
    if (!Conditional &&
        (Succs.size() != 1 ||
         (Last.Opcode == NdOp::BRANCH &&
          (Last.NumInputs != 1 || !Last.Inputs[0].isConst() ||
           Last.Inputs[0].Offset != F.Blocks[Succs.front()].StartAddr))))
      return 0;
    const auto Facts = blockScalarFacts(Img, Block, true, Registers);
    for (size_t Succ : Succs) {
      if (Conditional && Facts.BranchTaken &&
          *Facts.BranchTaken !=
              (F.Blocks[Succ].StartAddr == Last.Inputs[0].Offset))
        continue;
      const auto [At, Added] = Seen.emplace(Succ, Unwritten, Facts.Registers);
      if (Added)
        Pending.push_back(&*At);
    }
  }
  return Candidates;
}

LocalRegisterEffect
localRegisterEffectOfBody(const BinaryImage &Img, CallRegisterBodyView F,
                          const libc::NoReturnTargetIndex *NoReturnTargets,
                          const std::map<va_t, GPRReadWidths> *FixedCallReads,
                          const std::map<va_t, va_t> *ArgumentSources,
                          const libc::StackProbeIndex *StackProbes);
} // namespace

namespace {
/// Whether a call into \p Entry, which the name list says never returns,
/// names it to summarize (LocalRegisterEffect::NoReturnCallees), as a routine
/// with no prototype, whose summary alone gives its calls their parameters:
/// one of an image with no Go in it that no C library declares, whose body
/// stands as it is (Rust's std::panic::resume_unwind passes both words of its
/// payload on to std::panicking::resume_unwind), or Go code of an image with
/// Go's register ABI. A C library routine keeps its prototype.
bool summarizesListedNoReturn(const BinaryImage &Img, va_t Entry) {
  if (const auto &Module = Img.ExceptionMetadata.GoModule)
    return Module->RegisterArguments && isGoCode(Img, Entry);
  const Symbol *Routine = Img.findSymbolAt(Entry);
  return Routine &&
         !libc::libcArityForSymbol(Routine->Name, libc::libcVariantOf(Img),
                                   Img.getPointerSize());
}
} // namespace

LocalRegisterEffect
localRegisterEffect(const BinaryImage &Img, CallRegisterBodyView F,
                    const libc::NoReturnTargetIndex *NoReturnTargets,
                    const std::map<va_t, GPRReadWidths> *FixedCallReads,
                    const std::map<va_t, va_t> *ArgumentSources,
                    const libc::StackProbeIndex *StackProbes) {
  const va_t Entry = F.Blocks.empty() ? InvalidVA : F.Blocks.front().StartAddr;
  if (Entry != InvalidVA)
    if (const GoWriteBarrier *Barrier = goWriteBarrierAt(Img, Entry)) {
      LocalRegisterEffect Effect = goWriteBarrierEffect(Img.Arch, *Barrier);
      Effect.GoFixedArguments = goWriteBarrierArguments(Img, Entry);
      return Effect;
    }
  LocalRegisterEffect Effect = localRegisterEffectOfBody(
      Img, F, NoReturnTargets, FixedCallReads, ArgumentSources, StackProbes);
  if (const auto *Kernel = Img.AArch64LinuxKernel.get()) {
    const auto ABI = Kernel->RoutineABIs.find(Entry);
    if (ABI != Kernel->RoutineABIs.end() &&
        (ABI->second == AArch64LinuxRoutineABI::TaskContextSwitch ||
         ABI->second == AArch64LinuxRoutineABI::SuspendEnter ||
         aarch64LinuxResumesCaller(ABI->second))) {
      // These calls can resume through a saved continuation or ERET. The
      // ordinary return paths cannot prove the caller's register values.
      Effect.Unknown = true;
      Effect.BodyUnknown = true;
      Effect.UnknownObservers = true;
      Effect.ExitConstants.clear();
      Effect.RegisterLeaf.reset();
    }
  }
  if (Entry == InvalidVA || !isGoCode(Img, Entry))
    return Effect;
  Effect.CallClobbers = goCodeCallClobbers(Img.Arch);
  // The runtime's stack-growth routines take no register argument: a
  // prologue calls them with its own frame, and `morestack` finds what it
  // needs there and in its fixed registers (src/runtime/asm_amd64.s).
  const auto &Module = Img.ExceptionMetadata.GoModule;
  if (std::binary_search(Module->MorestackEntries.begin(),
                         Module->MorestackEntries.end(), Entry)) {
    Effect.GoArgumentReads = GPRReadWidths{};
    return Effect;
  }
  // runtime.panicBounds takes the index and the bound each call's
  // PCDATA_PanicBounds entry names in registers of its own (goBoundsFailureAt,
  // and the caller's FixedCallReads); its two parameters stand for them.
  if (Entry == Module->PanicBoundsEntry && Img.Arch == Arch::X64) {
    GPRReadWidths Reads{};
    addRead(Img.Arch, Reads, x86reg::RAX, 8);
    addRead(Img.Arch, Reads, x86reg::RBX, 8);
    Effect.GoArgumentReads = Reads;
    return Effect;
  }
  // A stub reads exactly the registers it passes on as a stack-ABI
  // routine's arguments, whatever that routine appears to read
  // (goRegisterStubArguments).
  if (std::optional<FixedIntegerCallArguments> Stub =
          goRegisterStubArguments(Img, Entry, F.Blocks)) {
    GPRReadWidths Reads{};
    for (const FixedIntegerCallArguments::Parameter &Parameter :
         Stub->Parameters)
      addRead(Img.Arch, Reads, Parameter.Register, Parameter.Bytes);
    Effect.GoArgumentReads = Reads;
    Effect.GoFixedArguments = std::move(Stub);
    return Effect;
  }
  // A routine that runs in its caller's place takes the registers its body
  // reads where a call does reach it (goInlinedRoutineOperands).
  if (std::optional<FixedIntegerCallArguments> Own =
          goInlinedRoutineOperands(Img, Entry)) {
    Effect.GoFixedArguments = std::move(Own);
    return Effect;
  }
  // A Go function takes exactly the register arguments its stack-growth
  // path spills, and the spill area above the return address holds none of
  // its stack arguments: they lie below it.
  if (usesGoRegisterArguments(Img, Entry))
    if (const auto Spills = goMorestackSpills(Img, F.Blocks)) {
      GPRReadWidths Reads{};
      for (const GoArgumentSpill &Spill : *Spills)
        addRead(Img.Arch, Reads, Spill.Register, Spill.Size);
      Effect.GoArgumentReads = Reads;
      if (!Spills->empty() && !Effect.UnknownStackReads)
        Effect.StackArgs = static_cast<int>(
            std::max<int64_t>(Spills->front().EntryOffset - 8, 0) / 8);
    }
  return Effect;
}

namespace {
/// Whether \p Value, as op \p At of block \p BlockIndex reads it, comes from
/// one of the registers \p Arguments names, or from a stack argument, through
/// loads, constant offsets and copies, in that block or the blocks that alone
/// lead to it.  The function writes none of those registers, so a read of
/// one is of the value the function was entered with.  A stack argument is a
/// word at or above \p Layout's first one from the stack pointer the function
/// was entered with, which the function moves by constants only and into
/// which it stores nothing on the way.
bool comesFromArgument(const BinaryImage &Img, CallRegisterBodyView F,
                       const BodyBlockIndex &Blocks, size_t BlockIndex,
                       size_t At, NdVar Value, GPRFamilyMask Arguments,
                       const IntegerArgumentLayout &Layout) {
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  size_t Index = BlockIndex, End = At;
  // The blocks walked, the last first.
  llvm::SmallVector<size_t, 4> Walked{Index};
  // What the walk has added to the stack pointer since the load it follows
  // the address of.
  std::optional<int64_t> FromStackPointer;
  const auto Overlaps = [](const NdVar &Out, const NdVar &V) {
    return Out.Space == V.Space && Out.Size != 0 &&
           Out.Offset < V.Offset + V.Size && V.Offset < Out.Offset + Out.Size;
  };
  const auto IsStackPointer = [&](const NdVar &V) {
    return V.isReg() && V.Offset == TRI.StackPointer &&
           V.Size == TRI.PointerSize;
  };
  const auto Constant = [](const LowOp &Op,
                           unsigned Input) -> std::optional<int64_t> {
    if (Op.NumInputs != 2 || !Op.Inputs[Input].isConst())
      return std::nullopt;
    return static_cast<int64_t>(Op.Inputs[Input].Offset);
  };
  // Whether the walked blocks, from the entry to the read, keep the word at
  // \p Slot from the entry's stack pointer as the caller left it.
  const auto KeptFromEntry = [&](int64_t Slot) {
    int64_t Moved = 0;
    // The temporaries and whole registers that hold an address at a constant
    // from the entry's stack pointer (`mov rax, rsp`), each by its offset.
    std::map<uint64_t, int64_t> Temporaries, Registers;
    const auto Held = [&](const NdVar &V) -> std::optional<int64_t> {
      if (IsStackPointer(V))
        return Moved;
      const std::map<uint64_t, int64_t> *Known =
          V.isTemp()                               ? &Temporaries
          : V.isReg() && V.Size == TRI.PointerSize ? &Registers
                                                   : nullptr;
      if (Known)
        if (const auto At = Known->find(V.Offset); At != Known->end())
          return At->second;
      return std::nullopt;
    };
    for (size_t W = Walked.size(); W-- > 0;) {
      const LowBlock &Block = F.Blocks[Walked[W]];
      const size_t Stop = W == 0 ? At : Block.Ops.size();
      for (size_t I = 0; I < Stop && I < Block.Ops.size(); ++I) {
        const LowOp &Op = Block.Ops[I];
        if (Op.Opcode == NdOp::STORE) {
          // A store through anything else may reach the word.
          const std::optional<int64_t> To =
              Op.NumInputs >= 1 ? Held(Op.Inputs[0]) : std::nullopt;
          const int64_t Bytes = Op.NumInputs >= 2 ? Op.Inputs[1].Size : 0;
          if (!To || Bytes <= 0 ||
              (*To < Slot + static_cast<int64_t>(TRI.PointerSize) &&
               Slot < *To + Bytes))
            return false;
          continue;
        }
        // The stack pointer or such a holder, copied or moved by a constant.
        std::optional<int64_t> Address;
        if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1)
          Address = Held(Op.Inputs[0]);
        else if (Op.Opcode == NdOp::INT_ADD && Constant(Op, 1)) {
          if ((Address = Held(Op.Inputs[0])))
            *Address += *Constant(Op, 1);
        } else if (Op.Opcode == NdOp::INT_ADD && Constant(Op, 0)) {
          if ((Address = Held(Op.Inputs[1])))
            *Address += *Constant(Op, 0);
        }
        if (Op.Output.isTemp()) {
          Temporaries.erase(Op.Output.Offset);
          if (Address)
            Temporaries[Op.Output.Offset] = *Address;
          continue;
        }
        if (Overlaps(Op.Output,
                     NdVar::reg(TRI.StackPointer, TRI.PointerSize))) {
          if (!IsStackPointer(Op.Output) || Op.NumInputs != 2 ||
              !IsStackPointer(Op.Inputs[0]) || !Constant(Op, 1))
            return false;
          if (Op.Opcode == NdOp::INT_ADD)
            Moved += *Constant(Op, 1);
          else if (Op.Opcode == NdOp::INT_SUB)
            Moved -= *Constant(Op, 1);
          else
            return false;
          continue;
        }
        // Another write ends what the registers under it held, and an
        // operation that names more outputs than one what any held.
        if (Op.Opcode == NdOp::INTRINSIC)
          Registers.clear();
        if (!Op.Output.isReg() || Op.Output.Size == 0)
          continue;
        std::erase_if(Registers, [&](const auto &Holder) {
          return Overlaps(Op.Output, NdVar::reg(Holder.first, TRI.PointerSize));
        });
        if (Address && Op.Output.Size == TRI.PointerSize)
          Registers[Op.Output.Offset] = *Address;
      }
    }
    return true;
  };
  while (true) {
    if (Value.isConst() || Value.Size == 0)
      return false;
    if (Value.isReg() && !IsStackPointer(Value))
      if (const std::optional<unsigned> Family =
              gprFamilyOf(Img.Arch, Value.Offset);
          Family && ((Arguments >> *Family) & 1))
        return true;
    const LowBlock &Block = F.Blocks[Index];
    std::optional<size_t> Def;
    for (size_t I = End; I-- > 0;)
      if (Overlaps(Block.Ops[I].Output, Value)) {
        Def = I;
        break;
      }
    if (!Def) {
      // The stack pointer the function is entered with: the return address
      // lies at it, and the stack arguments from the layout's base on.
      if (Index == 0 && Block.Preds.empty() && IsStackPointer(Value))
        return FromStackPointer && *FromStackPointer >= Layout.EntryStackBase &&
               KeptFromEntry(*FromStackPointer);
      if (Block.Preds.size() != 1 || !Block.ExceptionalPreds.empty())
        return false;
      const auto Pred = Blocks.indexOf(Block.Preds.front());
      if (!Pred || llvm::is_contained(Walked, *Pred))
        return false;
      Index = *Pred;
      Walked.push_back(Index);
      End = F.Blocks[Index].Ops.size();
      continue;
    }
    const LowOp &Op = Block.Ops[*Def];
    // The definition must give the whole value.
    if (Op.Output.Offset != Value.Offset || Op.Output.Size < Value.Size)
      return false;
    End = *Def;
    const auto Step = [&](const NdVar &Next, int64_t Added) {
      if (FromStackPointer)
        *FromStackPointer += Added;
      Value = Next;
    };
    if (Op.Opcode == NdOp::LOAD && Op.NumInputs >= 1) {
      // The address of a load starts a sum of its own.
      FromStackPointer = 0;
      Value = Op.Inputs[0];
    } else if (Op.Opcode == NdOp::COPY && Op.NumInputs >= 1) {
      Value = Op.Inputs[0];
    } else if (Op.Opcode == NdOp::INT_ADD && Constant(Op, 1)) {
      Step(Op.Inputs[0], *Constant(Op, 1));
    } else if (Op.Opcode == NdOp::INT_ADD && Constant(Op, 0)) {
      Step(Op.Inputs[1], *Constant(Op, 0));
    } else if (Op.Opcode == NdOp::INT_SUB && Constant(Op, 1) &&
               IsStackPointer(Op.Inputs[0]) && IsStackPointer(Op.Output)) {
      // The frame the function makes.
      Step(Op.Inputs[0], -*Constant(Op, 1));
    } else {
      return false;
    }
  }
}

bool isX64IntegerResult(const NdVar &Value, const TargetRegInfo &TRI) {
  return Value.isReg() && Value.Offset == TRI.IntReturnReg &&
         (Value.Size == TRI.PointerSize || Value.Size == sizeof(uint32_t));
}

/// The x86 lifter accumulates the displacement in the instruction's
/// address temporary. Neither an index register nor an address relocation
/// is a scalar displacement.
bool addsDisplacement(const LowOp &Op, NdVar Address, va_t At) {
  return Op.Addr == At && Op.Opcode == NdOp::INT_ADD && Address.isTemp() &&
         Op.Output == Address && Op.NumInputs == 2 && Op.Inputs[0] == Address &&
         Op.Inputs[1].isConst() && Op.Inputs[1].Size == Address.Size &&
         Op.Inputs[1].Provenance == ConstantAddressProvenance::Scalar;
}

/// A direct memory operand in image data needs no argument register.
/// Keep the access itself, including a read of data the callback changed.
bool fixedResultAccess(const BinaryImage &Img, const TargetRegInfo &TRI,
                       llvm::ArrayRef<LowOp> AfterCall) {
  const LowOp &Access = AfterCall.back();
  if (Img.Arch != Arch::X64 || Img.abiFormat() != BinaryFormat::COFF ||
      Access.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Access.MemoryOrdering != NdMemoryOrdering::None)
    return false;
  const auto M = lowMemoryOperands(Access);
  if (!M.Complete || !M.Address || M.Address->Size != TRI.PointerSize)
    return false;
  const bool Read = Access.Opcode == NdOp::LOAD;
  if (Read) {
    if (Access.NumInputs != 1 || !Access.Output.isTemp())
      return false;
  } else if (Access.Opcode != NdOp::STORE || Access.NumInputs != 2 ||
             Access.Output.Size || !M.StoredValue ||
             !isX64IntegerResult(*M.StoredValue, TRI))
    return false;

  // A RIP-relative operand starts with the next instruction's address.
  // Follow just the definition of this operand in the same instruction.
  NdVar Base = *M.Address;
  va_t Displacement = 0;
  if (Base.isTemp()) {
    auto Before = AfterCall.drop_back();
    if (!Before.empty() && Before.back().Opcode == NdOp::INT_ADD) {
      const LowOp &Add = Before.back();
      if (!addsDisplacement(Add, Base, Access.Addr))
        return false;
      Displacement = Add.Inputs[1].Offset;
      Before = Before.drop_back();
    }
    if (Before.empty())
      return false;
    const LowOp &Copy = Before.back();
    if (Copy.Addr != Access.Addr || Copy.Opcode != NdOp::COPY ||
        Copy.Output != Base || Copy.NumInputs != 1)
      return false;
    Base = Copy.Inputs[0];
  }
  if (!Base.isConst() || Base.Size != TRI.PointerSize ||
      !isExactAddressProvenance(Base.Provenance) ||
      isCodeAddressProvenance(Base.Provenance))
    return false;
  const va_t Address = Base.Offset + Displacement;
  const auto *Data = Img.getSegmentFor(Address);
  if (!Data || Data->isExecutable() ||
      M.AccessSize > Data->Size - (Address - Data->VA))
    return false;
  return Read ? Data->isReadable()
              : Data->isWritable() && !Data->ReadOnlyAfterRelocations;
}

/// A write to EAX defines all of RAX. A partial write leaves another input.
bool adjustsX64Result(const LowOp &Op, const TargetRegInfo &TRI) {
  return (Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
         Op.NumInputs == 2 && isX64IntegerResult(Op.Output, TRI) &&
         Op.Inputs[0] == Op.Output && Op.Inputs[1].Size == Op.Output.Size;
}

/// Match ADD/SUB with a memory operand or a register just loaded by MOV.
/// Each instruction owns its own temporaries, including flag snapshots.
bool adjustsFromLoad(llvm::ArrayRef<LowOp> Ops, size_t &I,
                     const TargetRegInfo &TRI) {
  const auto &Load = Ops[I];
  auto Operand = Load.Output;
  va_t At = Load.Addr;
  size_t Next = I + 1;
  if (Next < Ops.size() && Ops[Next].Opcode == NdOp::COPY &&
      Ops[Next].Output.isReg()) {
    const auto &Move = Ops[Next++];
    const auto Args = TRI.integerArgumentLayout(BinaryFormat::COFF);
    if (Move.Addr != At || Move.NumInputs != 1 || Move.Inputs[0] != Operand ||
        Move.Output.Size != Operand.Size ||
        Args.registerIndex(Move.Output.Offset) < 0)
      return false;
    Operand = Move.Output;
    if (Operand.Size == sizeof(uint32_t)) {
      if (Next == Ops.size())
        return false;
      const auto &Extend = Ops[Next++];
      if (Extend.Addr != At || Extend.Opcode != NdOp::INT_ZEXT ||
          Extend.NumInputs != 1 || Extend.Inputs[0] != Operand ||
          Extend.Output != NdVar::reg(Operand.Offset, TRI.PointerSize))
        return false;
    }
    if (Next == Ops.size() || Ops[Next].Addr <= At)
      return false;
    At = Ops[Next].Addr;
  }
  for (; Next < Ops.size(); ++Next) {
    const auto &Op = Ops[Next];
    if (Op.Addr != At)
      return false;
    if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 && Op.Output.isTemp() &&
        (!Operand.isTemp() || Op.Output.Offset != Operand.Offset) &&
        Op.Output.Size == Operand.Size && Op.Inputs[0].Size == Operand.Size &&
        (Op.Inputs[0] == Operand || isX64IntegerResult(Op.Inputs[0], TRI)))
      continue;
    if (!adjustsX64Result(Op, TRI) || Op.Inputs[1] != Operand)
      return false;
    I = Next;
    return true;
  }
  return false;
}

bool zeroExtendsEAX(const LowOp &Op, const TargetRegInfo &TRI) {
  return Op.Opcode == NdOp::INT_ZEXT && Op.NumInputs == 1 &&
         Op.Inputs[0] == NdVar::reg(TRI.IntReturnReg, sizeof(uint32_t)) &&
         Op.Output == NdVar::reg(TRI.IntReturnReg, TRI.PointerSize);
}

/// A straight-line part of a return sequence can save or adjust the
/// callback's integer result. Check each part up to its terminator.
bool onlyResultEffects(const BinaryImage &Img, llvm::ArrayRef<LowOp> Ops) {
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  for (size_t I = 0; I < Ops.size(); ++I) {
    const LowOp &Op = Ops[I];
    switch (Op.Opcode) {
    case NdOp::LOAD:
    case NdOp::STORE:
      if (!fixedResultAccess(Img, TRI, Ops.take_front(I + 1)))
        return false;
      if (Op.Opcode == NdOp::LOAD && !adjustsFromLoad(Ops, I, TRI))
        return false;
      continue;
    case NdOp::RETURN:
    case NdOp::ATOMIC_ADD:
    case NdOp::ATOMIC_CMPXCHG:
    case NdOp::ATOMIC_XCHG:
    case NdOp::CALL:
    case NdOp::INDIR_CALL:
    case NdOp::BRANCH:
    case NdOp::COND_BR:
    case NdOp::INDIR_BR:
    case NdOp::INTRINSIC:
      return false;
    default:
      break;
    }
    if (Img.Arch == Arch::X64 && adjustsX64Result(Op, TRI) &&
        Op.Inputs[1].isConst() && !isAddressProvenance(Op.Inputs[1].Provenance))
      continue;
    // The lifter records the clearing of RAX's upper half after a
    // 32-bit adjustment as a separate operation.
    if (Img.Arch == Arch::X64 && Img.abiFormat() == BinaryFormat::COFF &&
        zeroExtendsEAX(Op, TRI))
      continue;
    // Any other register it writes is the stack pointer or a flag.
    if (Op.Output.isReg() &&
        !(Op.Output.Offset == TRI.StackPointer &&
          Op.Output.Size == TRI.PointerSize) &&
        !TRI.isFlag(Op.Output.Offset, Op.Output.Size))
      return false;
  }
  return true;
}

/// An access through a pointer passed to the wrapper can follow the
/// callback, including on just the fall-through of a result test. The
/// wrapper can either preserve the pointer or load it on that path.
class CallbackFrame {
  const BinaryImage &Img;
  const TargetRegInfo &TRI;
  const NdVar SP;
  const NdVar Result;
  StackAddressFlow Flow;
  uint64_t Reserved = 0;
  NdVar Saved;

  static bool plain(const LowOp &Op) {
    return Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
           Op.MemoryOrdering == NdMemoryOrdering::None;
  }

  static bool plainLoad(const LowOp &Op) {
    return Op.Opcode == NdOp::LOAD && plain(Op) && Op.NumInputs == 1 &&
           wholeWord(Op.Inputs[0]) && Op.Output.isTemp();
  }

  static bool wordLoad(const LowOp &Op) {
    return plainLoad(Op) && wholeWord(Op.Output);
  }

  static bool move(const LowOp &Op, const NdVar &Out, const NdVar &In) {
    return Op.Opcode == NdOp::COPY && Op.NumInputs == 1 && Op.Output == Out &&
           Op.Inputs[0] == In;
  }

  bool step(const LowOp &Op, NdOp Code, const NdVar &Out) const {
    return Op.Opcode == Code && Op.Output == Out && Op.NumInputs == 2 &&
           Op.Inputs[0] == SP && Op.Inputs[1].isConst() &&
           Op.Inputs[1].Size == TRI.PointerSize &&
           !isAddressProvenance(Op.Inputs[1].Provenance);
  }

  bool localEffect(const LowOp &Op) const {
    return Op.Opcode != NdOp::LOAD && Op.Opcode != NdOp::STORE &&
           Op.Output != SP && onlyResultEffects(Img, Op);
  }

  // PUSH and POP bracket the allocation. A POP reads a word and
  // advances RSP via a temporary before restoring the register.
  bool saveAndRestore(llvm::ArrayRef<LowOp> &Prefix,
                      llvm::ArrayRef<LowOp> &Exit) {
    if (Prefix.size() < 2 || Exit.size() <= 4)
      return false;
    const auto Pop = Exit.take_back(4);
    Saved = Pop.back().Output;
    if (!Saved.isReg() || !wholeWord(Saved) || Saved == SP ||
        Saved.Offset >= kX64GPRBytes ||
        !TRI.isCallPreserved(Saved.Offset, Saved.Size, Img.abiFormat()) ||
        !step(Prefix[0], NdOp::INT_SUB, SP) ||
        Prefix[0].Inputs[1].Offset != TRI.PointerSize ||
        Prefix[1].Opcode != NdOp::STORE || !plain(Prefix[1]) ||
        Prefix[1].NumInputs != 2 || Prefix[1].Output.Size ||
        Prefix[1].Inputs[0] != SP || Prefix[1].Inputs[1] != Saved ||
        Prefix[0].Addr != Prefix[1].Addr || !wordLoad(Pop[0]) ||
        Pop[0].Inputs[0] != SP || !Pop[1].Output.isTemp() ||
        !wholeWord(Pop[1].Output) ||
        sharesBytes(Pop[0].Output, Pop[1].Output) ||
        !step(Pop[1], NdOp::INT_ADD, Pop[1].Output) ||
        Pop[1].Inputs[1].Offset != TRI.PointerSize ||
        !move(Pop[2], SP, Pop[1].Output) ||
        !move(Pop[3], Saved, Pop[0].Output) ||
        !llvm::all_of(Pop,
                      [&](const auto &Op) { return Op.Addr == Pop[0].Addr; }))
      return false;
    Prefix = Prefix.drop_front(2);
    Exit = Exit.drop_back(Pop.size());
    return true;
  }

  // Only RSP carries an address across these instructions.
  void startInstruction(StackState &Frame) {
    Frame.clear();
    Flow.set(Frame, SP, StackValue::at(-int64_t(Reserved) - Saved.Size));
  }

  bool argumentLoad(const LowOp &Op, const StackState &Frame) const {
    if (!wordLoad(Op))
      return false;
    const auto Layout = TRI.integerArgumentLayout(Img.abiFormat());
    const auto At = stackValueOf(Frame, Op.Inputs[0]).exact();
    return At && *At >= Layout.EntryStackBase &&
           (*At - Layout.EntryStackBase) % Layout.SlotBytes == 0;
  }

  // Neither the callback's home area nor another store can consume
  // a saved register. Only the allocation and its inverse move RSP.
  bool prepare(llvm::ArrayRef<LowOp> Prefix) {
    const auto Layout = TRI.integerArgumentLayout(Img.abiFormat());
    bool HoldsPointer = false;
    StackState Frame;
    for (size_t J = 0; J < Prefix.size(); ++J) {
      const auto &Op = Prefix[J];
      if (!J || Op.Addr != Prefix[J - 1].Addr)
        startInstruction(Frame);
      if (Op.Output == SP) {
        if (Reserved || !step(Op, NdOp::INT_SUB, SP))
          return false;
        Reserved = Op.Inputs[1].Offset;
        if (Reserved < uint64_t(Layout.CallStackBase) ||
            Reserved > limits::kMaxFrameSize || Reserved % Layout.SlotBytes)
          return false;
      } else if (Op.Opcode == NdOp::LOAD) {
        if (!argumentLoad(Op, Frame))
          return false;
        if (Saved.Size && J + 1 < Prefix.size() &&
            move(Prefix[J + 1], Saved, Op.Output)) {
          if (HoldsPointer || Prefix[J + 1].Addr != Op.Addr)
            return false;
          HoldsPointer = true;
          ++J;
        }
      } else if (!localEffect(Op))
        return false;
      if (Op.Opcode == NdOp::COPY ||
          ((Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
           Op.NumInputs == 2 && Op.Inputs[1].isConst() &&
           !isAddressProvenance(Op.Inputs[1].Provenance)))
        Flow.compute(Op, Frame);
      else
        Flow.set(Frame, Op.Output, {});
    }
    return Reserved && (!Saved.Size || HoldsPointer);
  }

  // MOV reg, [rsp + disp]. Discard the callback's register state.
  // The destination may now reuse an argument register.
  bool loadPointer(llvm::ArrayRef<LowOp> &Ops, NdVar &Pointer) {
    StackState Frame;
    startInstruction(Frame);
    const auto At = Ops.front().Addr;
    size_t I = 0;
    while (I < Ops.size() && Ops[I].Opcode != NdOp::LOAD) {
      const auto &Op = Ops[I++];
      if (Op.Addr != At || !Op.Output.isTemp() || !wholeWord(Op.Output) ||
          !(move(Op, Op.Output, SP) ||
            (Op.Opcode == NdOp::INT_ADD && Op.NumInputs == 2 &&
             wholeWord(Op.Inputs[0]) && Op.Inputs[1].isConst() &&
             wholeWord(Op.Inputs[1]) &&
             !isAddressProvenance(Op.Inputs[1].Provenance))))
        return false;
      Flow.compute(Op, Frame);
    }
    if (I + 2 >= Ops.size() || Ops[I].Addr != At ||
        !argumentLoad(Ops[I], Frame))
      return false;
    const auto &Copy = Ops[I + 1];
    Pointer = Copy.Output;
    const auto Layout = TRI.integerArgumentLayout(Img.abiFormat());
    if (Copy.Addr != At || !move(Copy, Pointer, Ops[I].Output) ||
        !Pointer.isReg() || !wholeWord(Pointer) ||
        Layout.registerIndex(Pointer.Offset) < 0 || Ops[I + 2].Addr <= At)
      return false;
    Ops = Ops.drop_front(I + 2);
    return true;
  }

  // A four-byte access can accompany a 32-bit result. Check the actual
  // adjustment and its implicit clearing of the upper half together,
  // including when the lifter records flag updates in between.
  bool adjustsEAX(llvm::ArrayRef<LowOp> Ops) const {
    const LowOp *Write = nullptr;
    for (const auto &Op : Ops) {
      if (!sharesBytes(Op.Output, Result)) {
        if (!localEffect(Op))
          return false;
        continue;
      }
      if (Write)
        return Write->Addr == Op.Addr && zeroExtendsEAX(Op, TRI);
      if (!adjustsX64Result(Op, TRI) || Op.Output.Size != sizeof(uint32_t))
        return false;
      Write = &Op;
    }
    return false;
  }

  // MOV, ADD and SUB use the same address computation. Read it once
  // for each memory operation, including both halves of an update.
  static bool pointerOperand(llvm::ArrayRef<LowOp> Ops, size_t &I,
                             NdVar Pointer, uint64_t &Displacement) {
    const auto At = Ops[I].Addr;
    NdVar Address = Pointer;
    Displacement = 0;
    if (Ops[I].Opcode == NdOp::COPY) {
      Address = Ops[I].Output;
      if (!Address.isTemp() || !wholeWord(Address) ||
          !move(Ops[I], Address, Pointer))
        return false;
      ++I;
      if (I < Ops.size() && addsDisplacement(Ops[I], Address, At)) {
        Displacement = Ops[I].Inputs[1].Offset;
        ++I;
      }
    }
    return I < Ops.size() && Ops[I].Addr == At && Ops[I].NumInputs &&
           Ops[I].Inputs[0] == Address;
  }

  // ADD [reg + disp], RAX and SUB [reg + disp], RAX update the word
  // without changing RAX. The lifter computes the address again for the
  // store. Both accesses must belong to this instruction.
  bool updatesPointee(llvm::ArrayRef<LowOp> Ops, size_t &I, NdVar Pointer,
                      uint64_t Displacement) const {
    const auto &Load = Ops[I];
    NdVar Updated;
    for (size_t J = I + 1; J < Ops.size() && Ops[J].Addr == Load.Addr; ++J) {
      const auto &Op = Ops[J];
      if (!Updated.Size) {
        if (!Op.Output.isTemp() || !wholeWord(Op.Output) ||
            sharesBytes(Op.Output, Load.Output))
          return false;
        if (move(Op, Op.Output, Load.Output) || move(Op, Op.Output, Result))
          continue;
        if ((Op.Opcode != NdOp::INT_ADD && Op.Opcode != NdOp::INT_SUB) ||
            Op.NumInputs != 2 || Op.Inputs[0] != Load.Output ||
            Op.Inputs[1] != Result)
          return false;
        Updated = Op.Output;
        continue;
      }
      if (sharesBytes(Op.Output, Updated))
        return false;
      if (Op.Opcode == NdOp::STORE || move(Op, Op.Output, Pointer)) {
        uint64_t Offset;
        if (!pointerOperand(Ops, J, Pointer, Offset) || Offset != Displacement)
          return false;
        const auto &Store = Ops[J];
        if (Store.Opcode != NdOp::STORE || !plain(Store) || Store.Output.Size ||
            Store.NumInputs != 2 || Store.Inputs[1] != Updated)
          return false;
        I = J;
        return true;
      }
      // Only the temporary snapshots and flag updates can intervene.
      if (Op.NumInputs > std::size(Op.Inputs) ||
          !(Op.Output.isTemp() ||
            (Op.Output.isReg() &&
             TRI.isFlag(Op.Output.Offset, Op.Output.Size))) ||
          !localEffect(Op))
        return false;
      for (unsigned K = 0; K < Op.NumInputs; ++K)
        if (Op.Inputs[K].isReg())
          return false;
    }
    return false;
  }

  bool access(llvm::ArrayRef<LowOp> &Ops) {
    if (Ops.empty())
      return false;
    NdVar Pointer = Saved;
    if (!Pointer.Size && !loadPointer(Ops, Pointer))
      return false;
    size_t I = 0;
    uint64_t Displacement;
    if (!pointerOperand(Ops, I, Pointer, Displacement))
      return false;
    const auto &Access = Ops[I];
    if (Access.Opcode == NdOp::STORE) {
      if (!plain(Access) || Access.Output.Size || Access.NumInputs != 2 ||
          !isX64IntegerResult(Access.Inputs[1], TRI) ||
          (Access.Inputs[1] != Result && !adjustsEAX(Ops.drop_front(I + 1))))
        return false;
    } else if (!plainLoad(Access)) {
      return false;
    } else if (adjustsFromLoad(Ops, I, TRI)) {
      if (!wholeWord(Access.Output) && !adjustsEAX(Ops.drop_front(I)))
        return false;
    } else if (!wholeWord(Access.Output) ||
               !updatesPointee(Ops, I, Pointer, Displacement))
      return false;
    Ops = Ops.drop_front(I + 1);
    return true;
  }

  bool release(llvm::ArrayRef<LowOp> Exit) const {
    bool Released = false;
    for (const auto &Op : Exit) {
      if (Op.Output == SP) {
        if (Released || !step(Op, NdOp::INT_ADD, SP) ||
            Op.Inputs[1].Offset != Reserved)
          return false;
        Released = true;
      } else if (!localEffect(Op))
        return false;
    }
    return Released;
  }

  // There is one entry and no way back to the call. Uses of argument
  // registers in the rest of the block belong to the result path.
  bool returnsAfterForwarding(llvm::ArrayRef<LowOp> Exit) const {
    bool Released = false;
    for (const LowOp &Op : Exit) {
      if (sharesBytes(Op.Output, SP)) {
        if (Released || !step(Op, NdOp::INT_ADD, SP) ||
            Op.Inputs[1].Offset != Reserved)
          return false;
        Released = true;
        continue;
      }
      if (isSourceFrameScalarTransfer(Op.Opcode))
        continue;
      if (Released)
        return false;
      if (plainLoad(Op) && Op.Output.Size)
        continue;
      if (Op.Opcode != NdOp::STORE || Op.NumInputs != 2 || Op.Output.Size ||
          !wholeWord(Op.Inputs[0]) || !Op.Inputs[1].Size)
        return false;
    }
    return Released;
  }

public:
  CallbackFrame(const BinaryImage &Img, CallRegisterBodyView F)
      : Img(Img), TRI(getTargetRegInfo(Img.Arch)),
        SP(NdVar::reg(TRI.StackPointer, TRI.PointerSize)),
        Result(NdVar::reg(TRI.IntReturnReg, TRI.PointerSize)),
        Flow(Img, F, stackKeyOf(SP)) {}

  // A callback received immediately before a suffix of stack arguments
  // can take those same words one slot lower. That positional transfer is
  // evidence for forwarding even if the wrapper subsequently uses the
  // result and modifies other objects. The outer check still requires
  // every argument register to reach the call unmodified.
  bool passesStackSuffix(llvm::ArrayRef<LowOp> Ops, size_t Call) {
    if (Ops.size() > limits::kMaxCallSetupStackProofWork ||
        !llvm::all_of(Ops, plain) || Ops[Call].NumInputs != 1 ||
        Ops[Call].Output != Result || Ops.back().NumInputs != 1 ||
        Ops.back().Inputs[0] != Result)
      return false;
    auto Prefix = Ops.take_front(Call);
    auto Exit = Ops.drop_front(Call + 1).drop_back();
    std::set<uint64_t> Saves;
    while (Prefix.size() >= 2 && Prefix[1].Opcode == NdOp::STORE)
      if (!saveAndRestore(Prefix, Exit) || !Saves.insert(Saved.Offset).second)
        return false;
    if (Saves.empty() || Prefix.empty() || !wordLoad(Prefix.back()) ||
        Prefix.back().Addr != Ops[Call].Addr ||
        Prefix.back().Output != Ops[Call].Inputs[0])
      return false;
    const auto Layout = TRI.integerArgumentLayout(Img.abiFormat());
    const uint64_t Word = Layout.SlotBytes;
    const uint64_t Base = Layout.CallStackBase;
    const uint64_t Incoming = Saves.size() * Word + Layout.EntryStackBase;
    std::map<uint64_t, uint64_t> Sources;
    std::set<uint64_t> Passed;
    for (size_t I = 0; I < Prefix.size(); ++I) {
      const LowOp &Op = Prefix[I];
      if (sharesBytes(Op.Output, SP)) {
        if (Reserved || !step(Op, NdOp::INT_SUB, SP))
          return false;
        Reserved = Op.Inputs[1].Offset;
        if (Reserved < Base + Word || Reserved > limits::kMaxFrameSize ||
            Reserved % Word)
          return false;
        continue;
      }
      if (Op.Output.isReg())
        std::erase_if(Sources, [&](const auto &Item) {
          return sharesBytes(Op.Output, NdVar::reg(Item.first, Word));
        });
      if (isSourceFrameScalarTransfer(Op.Opcode))
        continue;
      if (!Reserved)
        return false;
      // At this point RSP is fixed. Follow just the displacement of
      // this instruction, never a temporary from an earlier one.
      size_t J = I >= 2 ? I - 2 : I;
      uint64_t Offset;
      if (!pointerOperand(Prefix, J, SP, Offset) || J != I) {
        // A full read through an argument can snapshot *slot before
        // the callback. It does not establish another incoming word.
        if (!wordLoad(Op) || !I || &Op == &Prefix.back() ||
            !llvm::any_of(Sources, [&](const auto &Item) {
              return Prefix[I - 1].Addr == Op.Addr &&
                     move(Prefix[I - 1], Op.Inputs[0],
                          NdVar::reg(Item.first, Word));
            }))
          return false;
        continue;
      }
      if (Offset > limits::kMaxFrameSize || Offset % Word)
        return false;
      const uint64_t Target = Reserved + Incoming;
      if (&Op == &Prefix.back()) {
        if (Offset != Target)
          return false;
        break;
      }
      if (wordLoad(Op)) {
        const LowOp &Copy = Prefix[I + 1];
        if (Offset <= Target || !Copy.Output.isReg() ||
            !Saves.count(Copy.Output.Offset) || !wholeWord(Copy.Output) ||
            Copy.Addr != Op.Addr || !move(Copy, Copy.Output, Op.Output))
          return false;
        Sources[Copy.Output.Offset] = Offset - Target - Word;
        ++I;
        continue;
      }
      if (Op.Opcode != NdOp::STORE || Op.NumInputs != 2 || Op.Output.Size ||
          Offset < Base || Offset >= Reserved || !Op.Inputs[1].isReg() ||
          !wholeWord(Op.Inputs[1]))
        return false;
      const auto Source = Sources.find(Op.Inputs[1].Offset);
      if (Source == Sources.end() || Source->second != Offset - Base ||
          !Passed.insert(Offset - Base).second)
        return false;
    }
    return !Passed.empty() && *Passed.rbegin() == (Passed.size() - 1) * Word &&
           returnsAfterForwarding(Exit);
  }

  bool check(llvm::ArrayRef<LowOp> Ops, size_t Call,
             const detail::CallbackReturnPath<LowBlock> *Path) {
    auto Prefix = Ops.take_front(Call);
    const auto After = Ops.drop_front(Call + 1);
    auto Exit = Path ? llvm::ArrayRef(Path->Exit.Ops) : After;
    if (Ops[Call].NumInputs != 1 || Ops[Call].Output != Result ||
        Exit.back().NumInputs != 1 || Exit.back().Inputs[0] != Result)
      return false;
    Exit = Exit.drop_back();
    if (Prefix[1].Opcode == NdOp::STORE && !saveAndRestore(Prefix, Exit))
      return false;
    if (!prepare(Prefix))
      return false;
    if (!Path)
      return access(Exit) && release(Exit);

    // Both paths must keep RSP until the common release. Only the
    // fall-through may access memory through the pointer.
    auto Update = llvm::ArrayRef(Path->Update.Ops);
    const auto Local = [&](const LowOp &Op) { return localEffect(Op); };
    const auto Test = [&](const LowOp &Op) {
      return !sharesBytes(Op.Output, Result) && localEffect(Op);
    };
    return llvm::all_of(After.drop_back(), Test) && access(Update) &&
           llvm::all_of(Update, Local) && release(Exit);
  }
};

bool usesPointerArgument(
    const BinaryImage &Img, CallRegisterBodyView F, const LowBlock &Block,
    size_t Call, const detail::CallbackReturnPath<LowBlock> *Path = nullptr) {
  return detail::wholeWin64CallbackReturn(Img, F.Blocks, Block) &&
         lowBlocksShowEveryEntry(F) && Call >= 2 &&
         Block.Ops[Call].Opcode == NdOp::INDIR_CALL &&
         (CallbackFrame(Img, F).check(Block.Ops, Call, Path) ||
          (!Path && CallbackFrame(Img, F).passesStackSuffix(Block.Ops, Call)));
}

/// A Win64 forwarder can test its result and skip the write or adjustment
/// before the common return. Require the exact two paths and check both,
/// even if a particular caller never takes one of them.
bool returnsAfterArgumentCall(const BinaryImage &Img, CallRegisterBodyView F,
                              const BodyBlockIndex &Blocks,
                              const LowBlock &Block, size_t Call) {
  const auto Tail = llvm::ArrayRef(Block.Ops).drop_front(Call + 1);
  if (Tail.empty())
    return false;
  const LowOp &Last = Tail.back();
  if (Last.Opcode == NdOp::RETURN)
    return onlyResultEffects(Img, Tail.drop_back()) ||
           usesPointerArgument(Img, F, Block, Call);
  if (Img.Arch != Arch::X64 || Img.abiFormat() != BinaryFormat::COFF ||
      Last.Opcode != NdOp::COND_BR || !Blocks.uniqueIDs() ||
      !onlyResultEffects(Img, Tail.drop_back()))
    return false;

  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  const auto TestsResult = [&](bool Taken) {
    const auto Reg = guardedNonzeroRegister(Tail, Taken);
    return Reg && isX64IntegerResult(*Reg, TRI);
  };
  if (!TestsResult(true) && !TestsResult(false))
    return false;

  const auto Path = detail::callbackReturnPath(
      Block, Last.Inputs[0].Offset, [&](int Id) -> const LowBlock * {
        const auto Pos = Blocks.indexOf(Id);
        return Pos ? &F.Blocks[*Pos] : nullptr;
      });
  if (!Path)
    return false;
  const auto Exit = llvm::ArrayRef(Path->Exit.Ops);
  const LowOp &Ret = Exit.back();
  return (Ret.NumInputs == 1 && isX64IntegerResult(Ret.Inputs[0], TRI) &&
          onlyResultEffects(Img, Path->Update.Ops) &&
          onlyResultEffects(Img, Exit.drop_back())) ||
         usesPointerArgument(Img, F, Block, Call, &*Path);
}

LocalRegisterEffect
localRegisterEffectOfBody(const BinaryImage &Img, CallRegisterBodyView F,
                          const libc::NoReturnTargetIndex *NoReturnTargets,
                          const std::map<va_t, GPRReadWidths> *FixedCallReads,
                          const std::map<va_t, va_t> *ArgumentSources,
                          const libc::StackProbeIndex *StackProbes) {
  LocalRegisterEffect Effect;
  Effect.BodyUnknown = F.HasIndependentRoots ||
                       (Img.Arch != Arch::X64 && Img.Arch != Arch::AArch64);
  Effect.BodyWrites = ~GPRFamilyMask{0xFFFF};
  if (Img.Arch == Arch::X64)
    Effect.BodyWrites |= GPRFamilyMask{1} << kX64StackPointerFamily;
  Effect.UnknownObservers = F.HasIndependentRoots;
  if (!F.Complete || F.UnsafeIndirectBranches || F.Blocks.empty()) {
    Effect.Unknown = true;
    Effect.Incomplete = true;
    Effect.UnknownStackReads = true;
    // The body's own effect is unknown, but the functions it calls directly
    // still have summaries of their own, which its call sites pass on.
    for (const LowBlock &Block : F.Blocks)
      for (const LowOp &Op : Block.Ops)
        if (Op.Opcode == NdOp::CALL && Op.NumInputs > 0 &&
            Op.Inputs[0].isConst() && !Img.findImportAt(Op.Inputs[0].Offset))
          Effect.Callees.insert(Op.Inputs[0].Offset);
    return Effect;
  }
  const BodyBlockIndex Blocks(F.Blocks);
  if (!Blocks.uniqueIDs()) {
    Effect.BodyUnknown = true;
    Effect.UnknownObservers = true;
  }
  Effect.Blocks.resize(F.Blocks.size());
  const bool ScalarLeaf = canSummarizeExitConstants(Img, F, Blocks);
  if (ScalarLeaf)
    Effect.ExitConstants = scalarExitConstants(Img, F, Blocks);
  Effect.RegisterLeaf = registerLeaf(Img, F, Effect.ExitConstants);
  const uint64_t FPReturn = getTargetRegInfo(Img.Arch).FPReturnReg;
  auto WritesFPReturn = [&](const NdVar &Out) {
    return FPReturn != 0 && Out.isReg() && Out.Size != 0 &&
           Out.Offset < FPReturn + 16 && FPReturn < Out.Offset + Out.Size;
  };
  const std::set<std::pair<size_t, size_t>> SaveAreaSpills =
      findRegisterSaveAreaSpills(Img, F, Blocks, Effect);
  // System V's AL: how many vector registers a call passes a variadic callee
  // that saves them, where the call's own setup loads a constant there.
  const size_t VectorArguments =
      Img.Arch == Arch::X64 && Img.abiFormat() != BinaryFormat::COFF
          ? getTargetRegInfo(Img.Arch).floatingParamRegs(Img.abiFormat()).size()
          : 0;
  LowByteConstantsAtCalls VectorCounts(F.Blocks, x86reg::RAX,
                                       lowBlocksShowEveryEntry(F));
  auto VectorCountAt = [&](const LowBlock &Block, size_t Call) -> int8_t {
    if (const std::optional<uint8_t> Count =
            VectorArguments ? VectorCounts.at(Block, Call) : std::nullopt;
        Count && *Count <= VectorArguments)
      return static_cast<int8_t>(*Count);
    return -1;
  };
  // Whether the body leaves for code no summary describes by resuming saved
  // state, and whether it leaves so any other way.
  bool Resumes = false, LeavesOtherwise = false;
  // The indirect tail jumps that leave for code whose reads are unknown, by
  // block and op, and the calls followed only by the return sequence.
  std::vector<std::pair<size_t, size_t>> UnknownTailJumps, LastCalls;
  StackForwardings PendingStack;
  GPRFamilyMask PartialRegisters = 0;
  for (size_t BI = 0; BI < F.Blocks.size(); ++BI) {
    const LowBlock &Block = F.Blocks[BI];
    Effect.BodyUnknown |=
        !Block.ExceptionalPreds.empty() || !Block.ExceptionalSuccs.empty();
    Effect.UnknownObservers |= !Block.ExceptionalSuccs.empty();
    RegisterBlock &Out = Effect.Blocks[BI];
    Out.Succs.reserve(Block.Succs.size());
    // Keep a one-to-one map to the operations through the forwarding
    // checks below. joinPlainSteps releases the temporary capacity.
    Out.Steps.reserve(Block.Ops.size());
    for (int Succ : Block.Succs)
      if (auto Next = Blocks.indexOf(Succ))
        Out.Succs.push_back(*Next);
      else {
        Effect.UnknownObservers = true;
        Effect.BodyUnknown = true;
      }
    std::map<size_t, uint8_t> MergeWrites;
    std::set<size_t> MergeReads;
    std::map<size_t, RegisterStep::RegisterCopy> LaneCopies;
    findMaskedMerges(Block, MergeWrites, MergeReads);
    findLaneMerges(Img.Arch, Block, MergeWrites, MergeReads, LaneCopies);
    std::map<size_t, uint8_t> LocalBytes;
    auto MaskedInputs =
        maskedAndInputBytes(Img, Block, MergeWrites, LocalBytes);
    const std::set<size_t> OverwrittenCopies = overwrittenRegisterCopies(
        Img.Arch, Block, MergeWrites, LocalBytes, MaskedInputs);
    const std::map<size_t, llvm::ArrayRef<uint64_t>> UnreadArguments =
        unreadSyscallArguments(Img, Block);
    const auto ScalarFacts = blockScalarFacts(Img, Block, false);
    const auto &SelectedArms = ScalarFacts.SelectedArms;
    auto CpuidSubleafIgnored = ScalarFacts.CpuidSubleafIgnored.begin();
    llvm::ArrayRef<LowInstructionBoundary> Boundaries(
        Block.InstructionBoundaries);
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      const LowOp &Op = Block.Ops[I];
      // Keep physical writes separate from argument/ABI simplifications.
      // A restoration still writes the register, and an opaque effect is
      // not a proof that registers absent from its outputs stay unchanged.
      Effect.BodyUnknown |=
          Op.Opcode == NdOp::INTRINSIC || Op.Opcode == NdOp::ATOMIC_XCHG ||
          Op.Opcode == NdOp::ATOMIC_ADD || Op.Opcode == NdOp::ATOMIC_CMPXCHG;
      if (Op.Output.isReg() && Op.Output.Size &&
          Op.Output.Offset < kX64GPRBytes) {
        const uint64_t End =
            Op.Output.Offset +
            std::min<uint64_t>(Op.Output.Size, kX64GPRBytes - Op.Output.Offset);
        for (uint64_t Family = Op.Output.Offset / 8; Family <= (End - 1) / 8;
             ++Family)
          Effect.BodyWrites |= GPRFamilyMask{1} << Family;
      }
      // Home-spill refinement below addresses steps by their LowIR index.
      // Keep an empty step for ignored operations until joinPlainSteps.
      RegisterStep &Step = Out.Steps.emplace_back();
      if (CpuidSubleafIgnored != ScalarFacts.CpuidSubleafIgnored.end() &&
          *CpuidSubleafIgnored == I) {
        Step.CpuidIgnoresSubleaf = true;
        ++CpuidSubleafIgnored;
      }
      if (const auto Arm = SelectedArms.find(I);
          Arm != SelectedArms.end() && Op.Output.isReg() &&
          Op.Output == Op.Inputs[Arm->second])
        continue; // A proven identity neither reads nor overwrites the GPR.
      const auto *Boundary = callBoundary(Boundaries, I, Op.Opcode);
      const bool TailCall =
          Boundary && Boundary->Control == LowInstructionControl::TailCall;
      const bool DirectTarget = Op.NumInputs > 0 && Op.Inputs[0].isConst();
      const bool Transfers = Op.Opcode == NdOp::CALL ||
                             Op.Opcode == NdOp::BRANCH ||
                             Op.Opcode == NdOp::COND_BR;
      const bool EntersNoReturnFunction =
          Transfers && DirectTarget &&
          libc::isNoReturnTarget(Img, Op.Inputs[0].Offset, NoReturnTargets);
      // The CFG flags a call that never returns; the LowIR contract keeps a
      // tail call unflagged, so a tail call into a no-return function is
      // recognized here.
      const bool NoReturnCall =
          Op.Opcode == NdOp::CALL &&
          ((Boundary &&
            hasLowInstructionControlFlag(
                Boundary->ControlFlags, LowInstructionControlFlag::NoReturn)) ||
           (TailCall && EntersNoReturnFunction));
      // A name or analyst no-return contract is not original-body evidence.
      Effect.BodyUnknown |= NoReturnCall || EntersNoReturnFunction;
      // A stack probe changes no register its caller can observe.
      if (Op.Opcode == NdOp::CALL && DirectTarget && !TailCall &&
          libc::stackProbeEffect(Img, Op.Inputs[0].Offset, StackProbes) ==
              libc::StackProbeEffect::Probe) {
        Effect.BodyUnknown = true;
        continue;
      }
      // A vector register widened from its own low bytes (`vzeroupper`, or
      // a VEX write clearing the upper lanes) keeps those bytes in place:
      // it reads them no more than a RETURN that hands them back, and
      // defines none of them.
      if (Op.Opcode == NdOp::INT_ZEXT && Op.NumInputs == 1 &&
          Op.Output.isReg() && Op.Inputs[0].isReg() &&
          Op.Output.Offset == Op.Inputs[0].Offset &&
          Op.Output.Size > Op.Inputs[0].Size)
        if (const auto Family = registerFamilyOf(Img.Arch, Op.Output.Offset);
            Family && Family->first >= kX64VectorFamilyBase)
          continue;
      // A slice of a vector register reads that slice's bytes only, and a
      // whole copy reads the source as wide as the copy is read.
      const std::optional<unsigned> SlicedVector =
          Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
                  Op.Inputs[1].isConst()
              ? wholeVectorFamily(Img.Arch, Op.Inputs[0])
              : std::nullopt;
      const std::optional<unsigned> CopiedVector =
          Op.Opcode == NdOp::COPY && Op.NumInputs == 1
              ? wholeVectorFamily(Img.Arch, Op.Inputs[0])
              : std::nullopt;
      const std::optional<unsigned> CopyTarget =
          CopiedVector ? wholeVectorFamily(Img.Arch, Op.Output) : std::nullopt;
      if (CopiedVector && CopyTarget && !MergeWrites.count(I))
        Step.VectorCopy = {static_cast<uint8_t>(*CopyTarget),
                           static_cast<uint8_t>(*CopiedVector)};
      else if (const auto Lanes = LaneCopies.find(I); Lanes != LaneCopies.end())
        Step.VectorCopy = Lanes->second;
        // unpcklps into an FP return register right before RETURN packs two
        // 32-bit floats into the low 8 bytes; when nothing in the block reads
        // the register after it, only the low 4 bytes of each operand feed the
        // 8-byte return value (the upper lanes are padding from cvtsi2ss).
        const bool ReturnUnpcklps = [&]() {
          if (Op.Opcode != NdOp::INTRINSIC || Op.NumInputs != 3 ||
              !Op.Inputs[0].isConst() ||
              static_cast<Intrinsic>(Op.Inputs[0].Offset) !=
                  Intrinsic::Unpcklps ||
              Op.Output.Size != 16 || Op.Inputs[1].Size != 16 ||
              Op.Inputs[2].Size != 16 || !WritesFPReturn(Op.Output) ||
              !Block.Succs.empty() || !Block.ExceptionalSuccs.empty())
            return false;
          const auto OutFam = wholeVectorFamily(Img.Arch, Op.Output);
          if (!OutFam)
            return false;
          bool SawReturn = false;
          for (size_t K = I + 1; K < Block.Ops.size(); ++K) {
            const LowOp &Later = Block.Ops[K];
            if (Later.Opcode == NdOp::RETURN) {
              SawReturn = true;
              break;
            }
            if (Later.Opcode == NdOp::CALL || Later.Opcode == NdOp::INDIR_CALL)
              return false;
            for (uint8_t J = 0; J < Later.NumInputs; ++J)
              if (Later.Inputs[J].isReg() &&
                  sharesBytes(Later.Inputs[J], Op.Output))
                return false;
            if (Later.Output.isReg() && sharesBytes(Later.Output, Op.Output))
              return false;
          }
          return SawReturn;
        }();
      // A RETURN hands its caller the return register, which is no
      // argument: a function that leaves RAX alone does not read it.
      for (uint8_t In = 0; In < Op.NumInputs && Op.Opcode != NdOp::RETURN;
           ++In) {
        if (!Op.Inputs[In].isReg() || (In == 0 && MergeReads.count(I)) ||
            (In == 1 && SaveAreaSpills.count({BI, I})) ||
            (In == 0 && (Step.VectorCopy || OverwrittenCopies.count(I))))
          continue;
        if (const auto Unread = UnreadArguments.find(I);
            Unread != UnreadArguments.end() &&
            llvm::any_of(Unread->second, [&](uint64_t Register) {
              return Register / 8 == Op.Inputs[In].Offset / 8;
            }))
          continue;
        if (const auto Arm = SelectedArms.find(I);
            Arm != SelectedArms.end() && In != 0 && In != Arm->second)
          continue;
        // A zero idiom (`pxor xmm0, xmm0`) or an absorbing constant reads
        // nothing of the register, as LowToMed folds it.
        if (isLowSelfXor(Op) || lowAbsorbingConstant(Op))
          continue;
        if (const auto Bitwise = vectorBitwise(Img.Arch, Op);
            Bitwise && !MaskedInputs.count({I, In}) &&
            wholeVectorFamily(Img.Arch, Op.Inputs[In])) {
          Step.Bitwise = Bitwise;
          continue;
        }
        if (In == 0 && SlicedVector) {
          addRead(Img.Arch, Step.Reads,
                  Op.Inputs[0].Offset + Op.Inputs[1].Offset, Op.Output.Size);
          continue;
        }

        // An AND reads no byte the other operand masks with zero.
        uint16_t Bytes = Op.Inputs[In].Size;
        if (ReturnUnpcklps && (In == 1 || In == 2))
          Bytes = 4;
        if (const auto Masked = MaskedInputs.find({I, In});
            Masked != MaskedInputs.end())
          Bytes = Masked->second;
        if (Bytes)
          addRead(Img.Arch, Step.Reads, Op.Inputs[In].Offset, Bytes);
      }
      // The result of a call that never returns reaches no one.
      if (Op.Output.isReg() && !NoReturnCall) {
        const GPRFamilyMask Bit = familyBit(Img.Arch, Op.Output.Offset);
        Effect.Writes |= Bit;
        if (WritesFPReturn(Op.Output))
          Effect.Writes |= kFPReturnWriteBit;
        // A 32- or 64-bit write defines the whole register; a byte or word
        // write keeps the rest of the old value, which stays live exactly as
        // wide as a later read needs it.
        const auto Family = registerFamilyOf(Img.Arch, Op.Output.Offset);
        const bool Vector = Family && Family->first >= kX64VectorFamilyBase;
        if (auto Merge = MergeWrites.find(I); Merge != MergeWrites.end()) {
          if (Family) {
            Step.LowWrites[Family->first] =
                std::max(Step.LowWrites[Family->first], Merge->second);
            // SETcc can write its byte by merging it into the whole GPR.
            // Track that byte just as for an explicit subregister write.
            if (!Vector)
              PartialRegisters |= Bit;
          }
        } else if (Vector) {
          // A vector register is defined whole only by a write of all its
          // bytes; a narrower one at its start keeps the rest.
          if (ReturnUnpcklps && Family->second == 0) {
            Step.LowWrites[Family->first] =
                std::max<uint8_t>(Step.LowWrites[Family->first], 8);
          } else if (Family->second == 0 && Op.Output.Size >= 16) {
            Step.Kills |= Bit;
            // Beside lanes of another register, the low bytes are a scalar's.
            if (Step.VectorCopy)
              Step.LowWrites[Family->first] = Step.VectorCopy->Computed;
          } else if (Family->second == 0)
            Step.LowWrites[Family->first] =
                std::max(Step.LowWrites[Family->first],
                         static_cast<uint8_t>(Op.Output.Size));
        } else if (Op.Output.Size >= 4)
          Step.Kills |= Bit;
        else if (Family && Family->second == 0) {
          Step.LowWrites[Family->first] =
              std::max<uint8_t>(Step.LowWrites[Family->first],
                                static_cast<uint8_t>(Op.Output.Size));
          PartialRegisters |= Bit;
        }
      }
      // A call whose arguments a contract at this site fixes reads exactly
      // those; it calls no function a summary describes.
      if ((Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
          FixedCallReads)
        if (const auto Site = FixedCallReads->find(Op.Addr);
            Site != FixedCallReads->end()) {
          Step.FixedArguments = Site->second;
          Step.FixedTailCall = TailCall;
          Step.Exits = NoReturnCall;
          Effect.CallsFixedContract = true;
          Effect.BodyUnknown = true;
          continue;
        }
      switch (Op.Opcode) {
      case NdOp::INDIR_CALL:
        // A rewritten indirect tail jump (`jmp [iat]` in an import thunk)
        // passes this function's registers on to its unknown target, unless
        // the slot is an import's and its prototype says what that reads, or
        // the jump resumes saved state on another stack.
        Effect.Unknown = true;
        (TailCall ? Step.UnknownTailCall : Step.UnknownCall) = true;
        Step.ResumesContext =
            TailCall && loadsStackPointerBefore(Img, Block, I);
        if (DirectTarget &&
            !importCalleeName(Img, Op.Inputs[0].Offset).empty() &&
            !importOwnRoutine(Img, ArgumentSources, Op.Inputs[0].Offset))
          Step.ImportCallee = Op.Inputs[0].Offset;
        else if (const std::optional<va_t> Source =
                     pointerVariableArgumentsFrom(ArgumentSources, F.Blocks,
                                                  Block, I, Op,
                                                  &Img.BoundObjectCells))
          Step.ArgumentsFrom = *Source;
        // LowIR steps keep their indices until joinPlainSteps. Only an
        // unresolved target can extend its setup with a stack argument.
        if (!TailCall && !Img.ExceptionMetadata.GoModule) {
          const auto Registers =
              readForwardedArguments(Img, Block, I, Step.Reads);
          if (Registers && Step.ArgumentsFrom == InvalidVA &&
              Step.ImportCallee == InvalidVA)
            PendingStack[&Step] = {Registers, std::nullopt};
        }
        break;
      case NdOp::INDIR_BR:
        // A resolved jump table has successors; an indirect tail jump leaves
        // for code this summary cannot see.
        if (Block.Succs.empty()) {
          Effect.Unknown = true;
          Step.UnknownTailCall = true;
          Step.ResumesContext = loadsStackPointerBefore(Img, Block, I);
        }
        break;
      case NdOp::BRANCH:
      case NdOp::COND_BR:
        // A direct branch to another function's entry leaves this body the
        // way a tail call does; the CFG keeps no block for it.
        if (DirectTarget && !Blocks.startsAt(Op.Inputs[0].Offset)) {
          // A jump into a function that never returns adds no write a caller
          // can observe, and an unconditional one ends this path.
          if (!EntersNoReturnFunction)
            Effect.Callees.insert(Op.Inputs[0].Offset);
          else if (Img.userNoReturnAt(Op.Inputs[0].Offset) ||
                   summarizesListedNoReturn(Img, Op.Inputs[0].Offset))
            Effect.NoReturnCallees.insert(Op.Inputs[0].Offset);
          Step.Callee = Op.Inputs[0].Offset;
          Step.TailCallee = true;
          Step.VectorCount = VectorCountAt(Block, I);
          Step.RunTimeVectorCount =
              VectorArguments && VectorCounts.holdsRunTimeValue(Block, I);
          Step.Exits = EntersNoReturnFunction && Op.Opcode == NdOp::BRANCH;
        }
        break;
      case NdOp::CALL: {
        // A call that never returns cannot change a register its caller
        // reads, but it still receives this function's registers.  A stub
        // of an import the loader starts at this image's own routine calls
        // that routine.
        Step.Exits = NoReturnCall;
        const std::optional<va_t> OwnRoutine =
            DirectTarget
                ? importOwnRoutine(Img, ArgumentSources, Op.Inputs[0].Offset)
                : std::nullopt;
        if (!DirectTarget ||
            (!OwnRoutine && Img.findImportAt(Op.Inputs[0].Offset))) {
          if (!NoReturnCall)
            Effect.Unknown = true;
          (TailCall ? Step.UnknownTailCall : Step.UnknownCall) = true;
          if (DirectTarget)
            Step.ImportCallee = Op.Inputs[0].Offset;
        } else {
          const va_t Callee = OwnRoutine ? *OwnRoutine : Op.Inputs[0].Offset;
          Step.Callee = Callee;
          Step.TailCallee = TailCall;
          Step.VectorCount = VectorCountAt(Block, I);
          Step.RunTimeVectorCount =
              VectorArguments && VectorCounts.holdsRunTimeValue(Block, I);
          if (!NoReturnCall)
            Effect.Callees.insert(Callee);
          else if (!EntersNoReturnFunction || Img.userNoReturnAt(Callee) ||
                   summarizesListedNoReturn(Img, Callee))
            Effect.NoReturnCallees.insert(Callee);
        }
        break;
      }
      default:
        break;
      }
      const bool UnknownEntryReads =
          Step.UnknownTailCall && !Step.ResumesContext &&
          Step.ImportCallee == InvalidVA && Step.ArgumentsFrom == InvalidVA;
      Effect.UnknownEntryReads |= UnknownEntryReads;
      if (UnknownEntryReads)
        UnknownTailJumps.emplace_back(BI, I);
      // A call followed only by the return sequence hands its registers on as
      // such a jump does: one of an unknown routine, or of a routine of this
      // image that may itself only dispatch (LocalRegisterEffect::
      // ForwardsThrough).
      if (!TailCall && !NoReturnCall && Step.ImportCallee == InvalidVA &&
          Step.ArgumentsFrom == InvalidVA &&
          ((Op.Opcode == NdOp::INDIR_CALL && Step.UnknownCall) ||
           (Op.Opcode == NdOp::CALL && Step.Callee != InvalidVA &&
            !Step.TailCallee)) &&
          returnsAfterArgumentCall(Img, F, Blocks, Block, I))
        LastCalls.emplace_back(BI, I);
      Resumes |= Step.ResumesContext;
      LeavesOtherwise |=
          Step.UnknownCall || (Step.UnknownTailCall && !Step.ResumesContext);
    }
  }
  Effect.OnlyResumesContext = Resumes && !LeavesOtherwise;
  // A call through a pointer from an argument passes the entry integer
  // registers on when the body leaves them alone until the call.
  if (UnknownTailJumps.size() + LastCalls.size() == 1 &&
      Effect.NoReturnCallees.empty() && !Effect.CallsFixedContract &&
      !Effect.UnknownObservers) {
    const auto [SiteBlock, SiteOp] =
        UnknownTailJumps.empty() ? LastCalls.front() : UnknownTailJumps.front();
    const LowBlock &Block = F.Blocks[SiteBlock];
    const LowOp &Site = Block.Ops[SiteOp];
    const auto &Steps = Effect.Blocks[SiteBlock].Steps;
    // A direct call may be of a dispatcher, which jumps to the routine the
    // result register names.
    const bool Direct = Site.Opcode == NdOp::CALL;
    const va_t Through = Direct ? Site.Inputs[0].Offset : InvalidVA;
    // A direct call can consume the result of the forwarding call.
    // Its setup happens after the callback took the entry registers.
    const bool Consumes =
        Direct && F.Blocks.size() == 1 &&
        detail::callsWithCallbackResult(
            Img, Block, SiteOp,
            [](const NdVar &V, uint64_t Reg, unsigned Size) {
              return V.isReg() && V.Offset == Reg && V.Size == Size;
            },
            [](const NdVar &V) { return V.Offset; }) &&
        Steps[SiteOp - 2].UnknownCall &&
        Steps[SiteOp - 2].ImportCallee == InvalidVA &&
        Steps[SiteOp - 2].ArgumentsFrom == InvalidVA;
    const size_t Forward = Consumes ? SiteOp - 2 : SiteOp;
    const bool Dispatcher = Direct && !Consumes;
    const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
    GPRFamilyMask Arguments = 0;
    for (const uint64_t Register :
         TRI.integerArgumentLayout(Img.abiFormat()).Registers)
      if (const std::optional<unsigned> Family =
              gprFamilyOf(Img.Arch, Register))
        Arguments |= GPRFamilyMask(1) << *Family;
    const RegisterStep *Hands = &Steps[Forward];
    const bool CheckedReturn =
        !Direct && UnknownTailJumps.empty() &&
        detail::wholeWin64CallbackReturn(Img, F.Blocks, Block);
    const bool Passes =
        Arguments &&
        (Direct ? Effect.Callees == std::set<va_t>{Through}
                : Effect.Callees.empty()) &&
        llvm::all_of(Effect.Blocks, [&](const RegisterBlock &B) {
          // returnsAfterArgumentCall checked every path from the call
          // to RET. Only the prefix can set an argument of that call.
          auto BeforeReturn = llvm::ArrayRef(B.Steps);
          if (CheckedReturn) {
            if (&B != &Effect.Blocks[SiteBlock])
              return true;
            BeforeReturn = BeforeReturn.take_front(Forward + 1);
          }
          return llvm::all_of(BeforeReturn, [&](const RegisterStep &Step) {
            if (Consumes && &Step == &Steps[SiteOp - 1])
              return true; // The checked copy of the result.
            if (Step.Kills & Arguments)
              return false;
            for (unsigned Family = 0; Family < kX64VectorFamilyBase; ++Family)
              if (((Arguments >> Family) & 1) && Step.LowWrites[Family])
                return false;
            // No other call, import or resumed state may intervene.
            return &Step == Hands || (Consumes && &Step == &Steps[SiteOp]) ||
                   (Step.Callee == InvalidVA && !Step.UnknownCall &&
                    Step.ImportCallee == InvalidVA &&
                    Step.ArgumentsFrom == InvalidVA && !Step.ResumesContext);
          });
        });
    const bool FromArgument =
        Passes && comesFromArgument(
                      Img, F, Blocks, SiteBlock, Forward,
                      Dispatcher ? NdVar::reg(TRI.IntReturnReg, TRI.PointerSize)
                                 : Block.Ops[Forward].Inputs[0],
                      Arguments, TRI.integerArgumentLayout(Img.abiFormat()));
    if (Dispatcher)
      Effect.ForwardsThrough = FromArgument ? Through : InvalidVA;
    else
      Effect.ForwardsArguments = FromArgument;
  }
  summarizeIncomingStackReads(Img, F, Blocks, ArgumentSources, StackProbes,
                              PendingStack, Effect);
  if (PartialRegisters && Img.Arch == Arch::X64 && lowBlocksShowEveryEntry(F) &&
      !Effect.UnknownObservers && !Effect.BodyUnknown &&
      !isGoCode(Img, F.Blocks.front().StartAddr))
    markX64ArgumentBytes(Img, F, PartialRegisters, Effect);
  joinPlainSteps(Effect);
  if (!Effect.Unknown && !Effect.Incomplete &&
      ((Effect.Writes & kFPReturnWriteBit) || !Effect.Callees.empty())) {
    if (auto Number =
            numberResult(F.Blocks, getTargetRegInfo(Img.Arch), Blocks))
      Effect.Number = std::move(*Number);
    else
      Effect.Unknown = true;
  }
  if (ScalarLeaf && !Effect.BodyUnknown && !Effect.UnknownObservers)
    Effect.WrittenBeforeArgumentReads =
        guardedLeafArgumentWrites(Img, F, Effect);
  return Effect;
}
} // namespace

namespace {
/// The width of the scalar \p F returns in XMM0: that of the scalar writes
/// that reach a return, where all agree, or 0. `cvtsd2ss xmm0, xmm2; ret` on
/// one way makes `movaps xmm0, xmm1; ret` on another return a float too.
static uint8_t returnedScalarBytes(const LocalRegisterEffect &F) {
  // Whether what a block enters with in XMM0 reaches a return.
  std::vector<bool> Returned(F.Blocks.size());
  uint8_t Width = 0;
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (size_t B = F.Blocks.size(); B-- > 0;) {
      const RegisterBlock &Block = F.Blocks[B];
      bool Reaches =
          Block.Succs.empty() || llvm::any_of(Block.Succs, [&](size_t S) {
            return S < Returned.size() && Returned[S];
          });
      for (auto It = Block.Steps.rbegin(); Reaches && It != Block.Steps.rend();
           ++It) {
        if (It->Exits || entersCallee(*It))
          Reaches = false;
        if (!Reaches || !writesVectorResult(*It))
          continue;
        Reaches = false;
        const uint8_t Written = It->LowWrites[kX64VectorFamilyBase];
        if (Written != sizeof(float) && Written != sizeof(double))
          continue;
        if (Width && Width != Written)
          return 0;
        Width = Written;
      }
      if (Reaches && !Returned[B])
        Returned[B] = Changed = true;
    }
  }
  return Width;
}

/// Bytes of each family live on entry to \p F, given the current callee
/// summaries.  A call to one of \p VectorArgumentCallees reads the vector
/// registers its AL counts.
/// A return hands its caller the return registers, which is no read: a function
/// that leaves XMM0 alone does not read it. A whole copy of another register
/// into XMM0 is the result's value, so a returning block keeps it live. So is
/// one into XMM1 beside such a copy, the second half of a pair: all that
/// `return (SD){b, a}` does with its arguments. A copy into XMM1 alone is
/// scratch.
static GPRReadWidths returnedVectorCopies(const RegisterBlock &Block) {
  GPRReadWidths Live{};
  GPRFamilyMask Settled = 0;
  for (auto It = Block.Steps.rbegin(); It != Block.Steps.rend(); ++It) {
    const RegisterStep &Step = *It;
    if (Step.Exits || Step.TailCallee || Step.UnknownTailCall ||
        Step.FixedTailCall)
      return {};
    if (Step.Callee != InvalidVA || Step.ImportCallee != InvalidVA ||
        Step.UnknownCall || Step.FixedArguments)
      break;
    for (unsigned Family = kX64VectorFamilyBase;
         Family < kX64VectorFamilyBase + kX64VectorReturnFamilies; ++Family) {
      const GPRFamilyMask Bit = GPRFamilyMask(1) << Family;
      if (Settled & Bit)
        continue;
      if (Step.VectorCopy && Step.VectorCopy->Output == Family &&
          !Step.VectorCopy->Computed)
        Live[Family] = kX64VectorFamilyBytes;
      if ((Step.Kills & Bit) || Step.LowWrites[Family])
        Settled |= Bit;
    }
  }
  if (!Live[kX64VectorFamilyBase])
    Live[kX64VectorFamilyBase + 1] = 0;
  return Live;
}

/// Whether a call may read \p Read's slot as a stack argument, one no count
/// bounds, a variadic import's, or one whose callee reads that position, or
/// through an address.
bool slotReadObserved(const StackSlotArgumentRead &Read,
                      const CallRegisterSummaries &Summary,
                      const std::set<va_t> &DispatchThunks,
                      const std::set<va_t> &VariadicImports) {
  if (!Read.Unset && !Read.Readers.empty())
    return true;
  for (const auto &Call : Read.Observers) {
    if (Call.Callee == InvalidVA || VariadicImports.count(Call.Callee))
      return true;
    if (Call.Restored) {
      // A stated argument or an implicit observer is enough to keep the
      // push. Missing proof and open-ended contracts keep it too.
      const auto Proof = Summary.Unread.find(Call.Callee);
      const auto Reads = Summary.EntryReads.find(Call.Callee);
      if (*Call.Restored >= kX64VectorFamilyBase ||
          DispatchThunks.count(Call.Callee) ||
          Summary.VariadicFrom.count(Call.Callee) ||
          Proof == Summary.Unread.end() ||
          !provesUnread(Proof->second, *Call.Restored, Read.Width) ||
          Reads == Summary.EntryReads.end() || Reads->second[*Call.Restored])
        return true;
      continue;
    }
    const auto Count = Summary.EntryStackArgs.find(Call.Callee);
    if (Count == Summary.EntryStackArgs.end() || Count->second > Call.Position)
      return true;
  }
  return false;
}

// One lookup per direct call, including calls to a partial summary.
// Widths points into stable storage and always sees this iteration's
// value. A fixed prototype has a width vector but no worklist entry.
struct ReadTarget {
  GPRReadWidths *Widths = nullptr;
  size_t Job = SIZE_MAX;
  std::optional<GPRFamilyMask> Writes;
  bool Partial = false;
  bool SavesVectorArguments = false;
};

/// The registers \p F reads as it was entered with, at the widths it reads.
/// A partial target has only the reads certain before control leaves it.
/// With \p Certain compute those reads for \p F itself, omitting what
/// the code it leaves for may read.
/// \p Summary and \p VariadicImports say which pushed arguments a call
/// reads (RegisterStep::SlotRead).
/// With \p DeferredCopy, flag a returned copy without a known width and
/// leave its width out until the callees' reads have settled.
GPRReadWidths entryLiveWidths(const LocalRegisterEffect &F,
                              const llvm::DenseMap<va_t, ReadTarget> &Targets,
                              GPRFamilyMask ConventionVolatile,
                              GPRFamilyMask ArgumentFamilies,
                              const std::set<va_t> &DispatchThunks,
                              bool Certain,
                              const CallRegisterSummaries &Summary,
                              const std::set<va_t> &VariadicImports,
                              bool *DeferredCopy) {
  const GPRFamilyMask VolatileFamilies =
      F.CallClobbers.value_or(ConventionVolatile);
  // The low bytes of each family that are live, the vector families a
  // bitwise operation reads whole unless the function wrote their low lane
  // (RegisterStep::Bitwise), and whether a return hands XMM0 back as it is
  // here.
  struct LiveFamilies {
    GPRReadWidths Widths{};
    GPRFamilyMask Whole = 0;
    // A return promises to preserve these registers. An unknown observer
    // could also read an argument at full width. Neither is an entry read.
    uint16_t Escapes = 0;
    bool ReturnsVector = false;
    bool CallsLater = false;
    bool operator==(const LiveFamilies &) const = default;
  };
  auto Clear = [](LiveFamilies &Live, GPRFamilyMask Mask) {
    // Most steps kill at most one family. The high bits of a write
    // summary can carry result flags, which have no entry width.
    for (auto Bits = Mask; Bits; Bits &= Bits - 1) {
      const unsigned I = std::countr_zero(Bits);
      if (I >= Live.Widths.size())
        break;
      Live.Widths[I] = 0;
    }
    Live.Whole &= ~Mask;
  };
  auto EndLives = [&](LiveFamilies &Live, const RegisterStep &Step) {
    if (writesVectorResult(Step))
      Live.ReturnsVector = false;
    Clear(Live, Step.Kills);
    Live.Escapes &= ~Step.Kills;
    for (size_t I = 0; I < Live.Widths.size(); ++I) {
      if (Step.LowWrites[I] && Live.Widths[I] <= Step.LowWrites[I])
        Live.Widths[I] = 0;
      if (Step.LowWrites[I] >= sizeof(float))
        Live.Whole &= ~(GPRFamilyMask(1) << I);
    }
  };
  // How much of a register a return reads whose value nothing else does.
  std::optional<uint8_t> KnownResultBytes;
  auto ResultBytes = [&] {
    if (!KnownResultBytes) {
      const uint8_t Scalar = returnedScalarBytes(F);
      KnownResultBytes = Scalar ? Scalar : kX64VectorFamilyBytes;
    }
    return *KnownResultBytes;
  };
  auto Transfer = [&](const RegisterBlock &Block, LiveFamilies State) {
    GPRReadWidths &Live = State.Widths;
    for (auto It = Block.Steps.rbegin(); It != Block.Steps.rend(); ++It) {
      const RegisterStep &Step = *It;
      // An import with a prototype reads exactly its parameters, and a call
      // through a function-pointer variable reads those of the routine the
      // variable starts at.
      const va_t ReadsFrom = Step.ImportCallee != InvalidVA
                                 ? Step.ImportCallee
                                 : Step.ArgumentsFrom;
      const auto Import =
          ReadsFrom != InvalidVA ? Targets.lookup(ReadsFrom) : ReadTarget{};
      const auto *ImportReads = Import.Partial ? nullptr : Import.Widths;
      if (Step.Exits)
        State = {};
      // A call writes its result after its callee has read what it was
      // entered with: the write ends no read of the callee's.  Go passes its
      // first argument in the register it returns its first result in, so a
      // function that passes RAX on as it came reads it.
      const bool CallsFirst = entersCallee(Step);
      if (CallsFirst) {
        EndLives(State, Step);
        // What a return hands back after a call is the callee's.
        State.ReturnsVector = false;
      }
      if (Step.FixedArguments) {
        // A call with fixed arguments reads exactly those; a tail call
        // passes nothing else on.
        if (Step.FixedTailCall)
          State = {};
        else
          Clear(State, VolatileFamilies);
        joinReads(Live, *Step.FixedArguments);
      } else if (Step.UnknownTailCall) {
        State = {};
        if (ImportReads)
          joinReads(Live, *ImportReads);
        else {
          State.Escapes = F.ByteTransferTargets;
          if (!Step.ResumesContext && !Certain)
            for (size_t I = 0; I < Live.size(); ++I)
              if ((ArgumentFamilies >> I) & 1)
                Live[I] = 8;
        }
      } else if (Step.UnknownCall || (Step.Callee != InvalidVA &&
                                      DispatchThunks.count(Step.Callee))) {
        Clear(State, VolatileFamilies);
        if (ImportReads)
          joinReads(Live, *ImportReads);
        else
          State.Escapes = F.ByteTransferTargets;
      } else if (Step.Callee != InvalidVA) {
        const auto Target = Targets.lookup(Step.Callee);
        Clear(State, Target.Writes.value_or(VolatileFamilies));
        // Partial targets still contribute their certain reads. The
        // unobserved part could consume any of the forwarded bytes.
        if (!Target.Widths || Target.Partial)
          State.Escapes = F.ByteTransferTargets;
        if (Target.Widths) {
          joinReads(Live, *Target.Widths);
          // The callee's summary leaves out the vector registers it saves
          // for va_arg; the call passes the low double of each its AL
          // counts, a register the caller only passes on included.
          if (Step.VectorCount > 0 && !Target.Partial &&
              Target.SavesVectorArguments)
            for (int K = 0; K < Step.VectorCount; ++K) {
              uint8_t &Width = Live[kX64VectorFamilyBase + K];
              Width = std::max<uint8_t>(Width, sizeof(double));
            }
        }
      }
      // The bytes of the copy, or of the bitwise result, that later reads
      // need, before the step's write ends their life.
      State.CallsLater |= CallsFirst;
      const auto &Copy = Step.VectorCopy;
      const bool CopiesLow = Copy && !Copy->Computed;
      uint8_t Copied = Copy           ? Live[Copy->Output]
                       : Step.Bitwise ? Live[Step.Bitwise->Output]
                                      : 0;
      if (Copy && Copied <= Copy->Computed)
        Copied = 0;
      // A copy into XMM0 that nothing else reads and a later block returns is
      // the result there: `movaps xmm0, xmm1; cmp ecx, 4; jge done; ...;
      // done: ret`.
      if (State.ReturnsVector && CopiesLow &&
          Copy->Output == kX64VectorFamilyBase &&
          Copied < kX64VectorFamilyBytes) {
        // A scalar write reaching a different return supplies evidence
        // immediately. Only the default for an untyped copy must wait.
        const uint8_t Width = ResultBytes();
        if (Width < kX64VectorFamilyBytes)
          Copied = std::max(Copied, Width);
        else if (!Copied) {
          // An earlier call cannot change what reads this result. A
          // copy with no later calls is already settled within its body.
          if (DeferredCopy && State.CallsLater)
            *DeferredCopy = true;
          else
            Copied = Width;
        }
      }
      const bool CopiedWhole = CopiesLow && ((State.Whole >> Copy->Output) & 1);
      const auto &Byte = Step.LocalByte;
      const bool OnlyLocalByte = Byte && Live[Byte->Output] <= 1 &&
                                 !((State.Escapes >> Byte->Output) & 1);
      if (!CallsFirst)
        EndLives(State, Step);
      const uint8_t Subleaf = Live[x86reg::RCX / 8];
      // The source's low byte is local. A separate later read of that
      // source must still reach the entry at its own width.
      const uint8_t Source = OnlyLocalByte ? Live[Byte->Source] : 0;
      joinReads(Live, Step.Reads);
      if (OnlyLocalByte)
        Live[Byte->Source] = Source;
      if (Step.SlotRead >= 0) {
        const StackSlotArgumentRead &Read = F.SlotReads[Step.SlotRead];
        if (slotReadObserved(Read, Summary, DispatchThunks, VariadicImports))
          Live[Read.Family] = std::max(Live[Read.Family], Read.Width);
      }
      if (Step.CpuidIgnoresSubleaf)
        Live[x86reg::RCX / 8] = Subleaf;
      if (Copy) {
        Live[Copy->Source] = std::max(Live[Copy->Source], Copied);
        if (CopiedWhole)
          State.Whole |= GPRFamilyMask(1) << Copy->Source;
      }
      if (Step.Bitwise)
        for (const uint8_t Operand :
             {Step.Bitwise->Left, Step.Bitwise->Right}) {
          Live[Operand] = std::max(Live[Operand], Copied);
          State.Whole |= GPRFamilyMask(1) << Operand;
        }
    }
    return State;
  };
  struct Input {
    LiveFamilies In;
    size_t Revisit = 0;
    bool Changed = false;
  };
  llvm::SmallVector<Input, 16> State(F.Blocks.size());
  // On a reverse sweep, lower-numbered readers have not run yet.
  // Only a reader at the same or a higher index can need another pass.
  for (size_t B = 0; B < F.Blocks.size(); ++B)
    for (size_t S : F.Blocks[B].Succs)
      if (S <= B)
        State[S].Revisit = B + 1;
  // For an edge to a higher index, Changed describes this sweep.
  // For a self-edge or a lower index it still describes the last one.
  bool First = true;
  for (size_t End = F.Blocks.size(); End;) {
    size_t B = End;
    End = 0;
    while (B-- > 0) {
      auto &Current = State[B];
      const auto &Block = F.Blocks[B];
      if (!First && llvm::none_of(Block.Succs, [&](size_t S) {
            return S < State.size() && State[S].Changed;
          })) {
        Current.Changed = false;
        continue;
      }
      LiveFamilies Out;
      for (size_t S : Block.Succs)
        if (S < State.size()) {
          joinReads(Out.Widths, State[S].In.Widths);
          Out.Whole |= State[S].In.Whole;
          Out.Escapes |= State[S].In.Escapes;
          Out.ReturnsVector |= State[S].In.ReturnsVector;
          Out.CallsLater |= State[S].In.CallsLater;
        }
      if (Block.Succs.empty()) {
        Out.Widths = returnedVectorCopies(Block);
        Out.Escapes = F.ByteTransferTargets & ~VolatileFamilies;
        Out.ReturnsVector = true;
        if (Out.Widths[kX64VectorFamilyBase] &&
            !Out.Widths[kX64VectorFamilyBase + 1])
          Out.Widths[kX64VectorFamilyBase] = ResultBytes();
      }
      const LiveFamilies In = Transfer(Block, Out);
      Current.Changed = !(In == Current.In);
      if (Current.Changed) {
        Current.In = In;
        End = std::max(End, Current.Revisit);
      }
    }
    First = false;
  }
  if (State.empty())
    return {};
  LiveFamilies &Entry = State.front().In;
  if (F.WrittenBeforeArgumentReads)
    Clear(Entry, F.WrittenBeforeArgumentReads);
  if (Entry.Whole)
    for (size_t I = 0; I < Entry.Widths.size(); ++I)
      if ((Entry.Whole >> I) & 1)
        Entry.Widths[I] = familyBytes(I);
  return Entry.Widths;
}

} // namespace

std::set<va_t> argumentForwarders(const LocalRegisterEffectRefs &Funcs,
                                  const std::set<va_t> &DispatchThunks) {
  std::set<va_t> Forwarders;
  for (const auto &[Entry, Effect] : Funcs)
    if ((Effect->ForwardsArguments ||
         DispatchThunks.count(Effect->ForwardsThrough)) &&
        !Effect->Incomplete)
      Forwarders.insert(Forwarders.end(), Entry);
  return Forwarders;
}

std::map<va_t, GPRReadWidths>
forwarderEntryReads(const LocalRegisterEffectRefs &Funcs, Arch TheArch,
                    llvm::ArrayRef<uint64_t> ArgumentRegisters,
                    GPRFamilyMask VolatileFamilies,
                    const std::set<va_t> &DispatchThunks, bool PositionalSlots,
                    const std::map<va_t, GPRReadWidths> &FixedEntryReads,
                    const std::map<va_t, StatedCallRegisters> &Stated) {
  std::map<va_t, GPRReadWidths> Reads;
  const std::set<va_t> Forwarders = argumentForwarders(Funcs, DispatchThunks);
  if (Forwarders.empty())
    return Reads;
  // The families of the argument registers, in order.
  llvm::SmallVector<unsigned, 8> Order;
  for (const uint64_t Register : ArgumentRegisters) {
    const std::optional<unsigned> Family = gprFamilyOf(TheArch, Register);
    if (!Family)
      return Reads;
    Order.push_back(*Family);
  }
  const size_t Slots = Order.size();
  // What the calls of each forwarder show: the most leading registers any
  // sets on every way into it, the first some way into any leaves holding
  // only what an earlier call left there, and whether any shows the routine
  // of fixed arity.
  struct Shown {
    int Widest;
    int FirstLeftover;
    bool Fixed;
  };
  std::map<va_t, Shown> Calls;
  for (const auto &[Entry, Effect] : Funcs) {
    const std::vector<RegisterBlock> &Blocks = Effect->Blocks;
    if (Effect->Incomplete || Blocks.empty() ||
        llvm::none_of(Blocks, [&](const RegisterBlock &Block) {
          return llvm::any_of(Block.Steps, [&](const RegisterStep &Step) {
            return Forwarders.count(Step.Callee) != 0;
          });
        }))
      continue;
    // The argument registers the function reads where they may hold the
    // value it was entered with: its parameters, which it holds to pass on.
    llvm::SmallVector<bool, 8> Parameter(Slots, false);
    std::vector<std::pair<const RegisterStep *, ArgumentOrigins>> Forwarding;
    visitArgumentOrigins(
        Blocks, Order, [&](const RegisterStep &) { return VolatileFamilies; },
        [&](const RegisterStep &Step, const ArgumentOrigins &S) {
          for (size_t Slot = 0; Slot < Slots; ++Slot)
            if (Step.Reads[Order[Slot]] && (S[Slot] & EntryValue))
              Parameter[Slot] = true;
          if (Forwarders.count(Step.Callee))
            Forwarding.emplace_back(&Step, S);
        });
    // Where each argument has a position, a stack argument the function
    // reads lies behind its registers: those are its parameters too.
    if (PositionalSlots && Effect->ExactStackArgs > 0)
      Parameter.assign(Slots, true);
    else if (PositionalSlots && TheArch == Arch::X64) {
      // A caller can leave a declared word in place without ever reading
      // its register. Count only the bytes the declaration guarantees.
      // Argument origins below still exclude leftovers on any path.
      const auto Include = [&](const GPRReadWidths &Widths, size_t Count) {
        for (size_t I = 0; I < std::min(Slots, Count); ++I)
          if (Widths[Order[I]] == familyBytes(Order[I]))
            Parameter[I] = true;
      };
      if (const auto It = FixedEntryReads.find(Entry);
          It != FixedEntryReads.end())
        Include(It->second, Slots);
      else if (const auto It = Stated.find(Entry); It != Stated.end()) {
        const auto &Signature = It->second;
        Include(Signature.Parameters,
                Signature.VariadicFrom < 0 ? Slots : Signature.VariadicFrom);
      }
    }
    for (const auto &[Step, S] : Forwarding) {
      int Set = 0, Leftover = static_cast<int>(Slots);
      for (size_t Slot = 0; Slot < Slots; ++Slot) {
        if (S[Slot] & CallLeftover) {
          Leftover = std::min(Leftover, static_cast<int>(Slot));
          continue;
        }
        const bool Held = S[Slot] == SetValue || (Parameter[Slot] && S[Slot]);
        if (Held && Set == static_cast<int>(Slot))
          Set = static_cast<int>(Slot) + 1;
      }
      Shown &Seen = Calls
                        .try_emplace(Step->Callee,
                                     Shown{0, static_cast<int>(Slots), false})
                        .first->second;
      Seen.Widest = std::max(Seen.Widest, Set);
      Seen.FirstLeftover = std::min(Seen.FirstLeftover, Leftover);
      Seen.Fixed |= Step->RunTimeVectorCount;
    }
  }
  for (const auto &[Callee, Seen] : Calls) {
    const LocalRegisterEffect &Effect = *Funcs.at(Callee);
    // What the forwarder reads itself, every argument register below the
    // last of those, and what its calls pass.
    GPRReadWidths Widths{};
    int Arity =
        Seen.Fixed ? std::min(Seen.Widest, Seen.FirstLeftover) : Seen.Widest;
    for (const RegisterBlock &Block : Effect.Blocks)
      for (const RegisterStep &Step : Block.Steps)
        for (size_t Slot = 0; Slot < Slots; ++Slot)
          if (const uint8_t Width = Step.Reads[Order[Slot]]) {
            Widths[Order[Slot]] = std::max(Widths[Order[Slot]], Width);
            Arity = std::max(Arity, static_cast<int>(Slot) + 1);
          }
    // A stack argument the forwarder reads lies behind every register where
    // each argument has a position, so it takes them all.
    if (PositionalSlots && Effect.ExactStackArgs > 0)
      Arity = static_cast<int>(Slots);
    for (int Slot = 0; Slot < Arity; ++Slot)
      Widths[Order[Slot]] = std::max<uint8_t>(Widths[Order[Slot]], 8);
    Reads.emplace(Callee, Widths);
  }
  return Reads;
}

CallRegisterSummaries
solveCallRegisterEffects(const std::map<va_t, LocalRegisterEffect> &Funcs,
                         GPRFamilyMask VolatileFamilies,
                         GPRFamilyMask ArgumentFamilies,
                         const std::set<va_t> &DispatchThunks,
                         const std::map<va_t, GPRReadWidths> &FixedEntryReads,
                         const std::map<va_t, int> &FixedEntryStackArgs,
                         const std::set<va_t> &VariadicImports) {
  LocalRegisterEffectRefs Refs;
  for (const auto &[Entry, Effect] : Funcs)
    Refs.emplace_hint(Refs.end(), Entry, &Effect);
  return solveCallRegisterEffects(Refs, VolatileFamilies, ArgumentFamilies,
                                  DispatchThunks, FixedEntryReads,
                                  FixedEntryStackArgs, VariadicImports);
}

// The dependency graph has one node per body. Only the endpoints need
// address lookups. The two masks grow by union, with an unknown summary
// absorbing every mask. A fixed contract makes the body mask unknown,
// even though its effect on a caller can still be bounded.
using OrderedEffect = std::pair<va_t, const LocalRegisterEffect *>;
static void solveWrites(llvm::ArrayRef<OrderedEffect> Funcs,
                        GPRFamilyMask VolatileFamilies,
                        llvm::DenseMap<va_t, ReadTarget> &Targets,
                        CallRegisterSummaries &Result) {
  using Mask = std::optional<GPRFamilyMask>;
  struct Node {
    llvm::SmallVector<size_t, 1> Callers;
    Mask Writes, Body;
    bool Queued = false;
  };
  std::vector<Node> Nodes(Funcs.size());
  size_t Index = 0;
  for (const auto &Item : Funcs)
    Targets[Item.first].Job = Index++;
  Index = 0;
  for (const auto &Item : Funcs) {
    auto &N = Nodes[Index++];
    const auto &Effect = *Item.second;
    if (Effect.Unknown)
      continue;
    N.Writes = Effect.Writes;
    if (Effect.CallsFixedContract)
      *N.Writes |= Effect.CallClobbers.value_or(VolatileFamilies);
    else if (!Effect.BodyUnknown)
      N.Body = Effect.BodyWrites;
    for (va_t Callee : Effect.Callees) {
      const auto Found = Targets.find(Callee);
      if (Found == Targets.end()) {
        N.Writes.reset();
        N.Body.reset();
        break;
      }
      Nodes[Found->second.Job].Callers.push_back(Index - 1);
    }
  }
  std::deque<size_t> Work;
  const auto Queue = [&](size_t I) {
    auto &N = Nodes[I];
    if (!N.Queued && !N.Callers.empty()) {
      N.Queued = true;
      Work.push_back(I);
    }
  };
  // Only two known empty masks leave every caller unchanged. A missing
  // mask must reach callers, even through a cycle with no local writes.
  for (size_t I = 0; I != Nodes.size(); ++I) {
    const auto &N = Nodes[I];
    if (!N.Writes || !N.Body || *N.Writes || *N.Body)
      Queue(I);
  }
  const auto Merge = [](Mask &Into, Mask From) {
    if (!Into)
      return false;
    if (!From) {
      Into.reset();
      return true;
    }
    if ((*Into & *From) == *From)
      return false;
    *Into |= *From;
    return true;
  };
  while (!Work.empty()) {
    auto &N = Nodes[Work.front()];
    Work.pop_front();
    N.Queued = false;
    for (size_t Caller : N.Callers) {
      auto &Out = Nodes[Caller];
      bool Changed = Merge(Out.Writes, N.Writes);
      Changed |= Merge(Out.Body, N.Body);
      if (Changed)
        Queue(Caller);
    }
  }
  // Publish in address order. The next phase assigns its own job numbers.
  for (const auto &Item : Funcs) {
    auto &T = Targets.find(Item.first)->second;
    const auto &N = Nodes[T.Job];
    T.Job = SIZE_MAX;
    T.Writes = N.Writes;
    if (N.Writes)
      Result.MayWrite.emplace_hint(Result.MayWrite.end(), Item.first,
                                   *N.Writes);
    if (N.Body)
      Result.BodyMayWrite.emplace_hint(Result.BodyMayWrite.end(), Item.first,
                                       *N.Body);
  }
}

/// Keep a floating result only if every return can leave a number.
/// A callee can disprove this only where the caller returns its result.
/// A rejected bit stays clear, including on recursive paths.
static void solveNumberResults(llvm::ArrayRef<OrderedEffect> Funcs,
                               GPRFamilyMask Arguments,
                               CallRegisterSummaries &Result) {
  auto &Writes = Result.MayWrite;
  llvm::DenseMap<va_t, llvm::SmallVector<va_t, 1>> Users;
  llvm::SmallVector<va_t, 16> Rejected;
  const auto MayReturnNumber = [&](va_t Entry, const NumberResult &Number) {
    if (!Number.Possible || !Number.Entered || !(Arguments & kFPReturnWriteBit))
      return Number.Possible;
    // The function's own parameter is a number only where it reads it.
    const auto Own = Result.EntryReads.find(Entry);
    return Own == Result.EntryReads.end() || Own->second[kX64VectorFamilyBase];
  };
  // solveWrites published a subset of these bodies in the same order.
  // Match each known mask to its body without another lookup by address.
  auto Next = Writes.begin();
  for (const auto &[Entry, F] : Funcs) {
    if (Next == Writes.end())
      break;
    if (Next->first != Entry)
      continue;
    auto &Mask = (Next++)->second;
    if (!(Mask & kFPReturnWriteBit) || !MayReturnNumber(Entry, F->Number)) {
      Mask &= ~kNumberResultBit;
      continue;
    }
    Mask |= kNumberResultBit;
    for (va_t Callee : F->Number.From)
      if (F->Callees.count(Callee))
        Users[Callee].push_back(Entry);
  }
  // Only a callee supplying some candidate can start a rejection chain.
  for (const auto &User : Users)
    if (const auto W = Writes.find(User.first);
        W != Writes.end() && !(W->second & kNumberResultBit))
      Rejected.push_back(W->first);
  while (!Rejected.empty()) {
    const auto Found = Users.find(Rejected.pop_back_val());
    if (Found == Users.end())
      continue;
    for (va_t Caller : Found->second) {
      auto &Mask = Writes.at(Caller);
      if (Mask & kNumberResultBit) {
        Mask &= ~kNumberResultBit;
        Rejected.push_back(Caller);
      }
    }
  }
}

static CallRegisterSummaries
solveEffects(const LocalRegisterEffectRefs &Funcs,
             GPRFamilyMask VolatileFamilies, GPRFamilyMask ArgumentFamilies,
             const std::set<va_t> &DispatchThunks,
             const std::map<va_t, GPRReadWidths> &PrototypeEntryReads,
             const std::map<va_t, int> &FixedEntryStackArgs,
             const std::set<va_t> &VariadicImports,
             const std::map<va_t, StatedCallRegisters> &Stated,
             const RetainedCallReads *Previous, RetainedCallReads *Current,
             CallRegisterOutput Output) {
  const bool All = Output == CallRegisterOutput::All;
  bool NeedStack = All;
  bool NeedUnread = All;
  // A Go function reads at entry exactly the register arguments its
  // stack-growth path spills, as a prototype fixes an import's reads.
  std::map<va_t, GPRReadWidths> WithGoArguments;
  const std::map<va_t, GPRReadWidths> *Fixed = &PrototypeEntryReads;
  // Revisit the same bodies in address order for writes, stack use,
  // tail dependencies and read equations. Borrow each effect once.
  std::vector<OrderedEffect> Ordered;
  Ordered.reserve(Funcs.size());
  for (const auto &[Entry, Effect] : Funcs) {
    Ordered.emplace_back(Entry, Effect);
    NeedStack |= !Effect->SlotReads.empty();
    if (!NeedUnread)
      NeedUnread = llvm::any_of(Effect->SlotReads, [](const auto &Read) {
        return llvm::any_of(Read.Observers, [](const auto &Call) {
          return Call.Restored.has_value();
        });
      });
    if (Effect->GoArgumentReads && !PrototypeEntryReads.count(Entry)) {
      if (Fixed != &WithGoArguments) {
        WithGoArguments = PrototypeEntryReads;
        Fixed = &WithGoArguments;
      }
      WithGoArguments.emplace(Entry, *Effect->GoArgumentReads);
    }
  }
  const std::map<va_t, GPRReadWidths> &FixedEntryReads = *Fixed;
  CallRegisterSummaries Result;
  // A restored slot requires the same proof in an intermediate solve.
  if (NeedUnread)
    Result.Unread = proveUnreadCallRegisters(Funcs, Stated);
  if (All) {
    for (const auto &[Entry, Effect] : Ordered)
      if (!Effect->Incomplete && !Effect->ExitConstants.empty() &&
          !DispatchThunks.count(Entry))
        Result.ExitConstants.emplace(Entry, Effect->ExitConstants);
  }
  llvm::DenseMap<va_t, ReadTarget> Targets;
  Targets.reserve(Funcs.size() + FixedEntryReads.size());
  solveWrites(Ordered, VolatileFamilies, Targets, Result);
  llvm::DenseMap<va_t, llvm::SmallVector<va_t, 1>> Callers;
  if (NeedStack) {
    // Incoming stack arguments, also a least fixed point: a tail call at the
    // entry stack pointer passes them on, so the callee's reads are this
    // function's too. A tail callee without a bounded summary leaves none.
    // They depend on no register read, and a pushed argument's read
    // (RegisterStep::SlotRead) depends on them: solve them first.
    // Stack forwarding uses a subset of the transfers above. Propagate
    // both a larger count and a lost bound along just these edges. A
    // fixed entry owns its count even if the body switches stacks.
    std::map<va_t, int> &StackArgs = Result.EntryStackArgs;
    for (const auto &[Entry, Effect] : Ordered) {
      const auto Known = Stated.find(Entry);
      const int From = Known == Stated.end() ? Effect->VariadicFrom
                                             : Known->second.VariadicFrom;
      if (NeedUnread && From >= 0)
        Result.VariadicFrom.emplace_hint(Result.VariadicFrom.end(), Entry,
                                         From);
      if (Effect->UnknownStackReads || (Known != Stated.end() && From >= 0) ||
          FixedEntryStackArgs.count(Entry))
        continue;
      StackArgs.emplace_hint(StackArgs.end(), Entry, Effect->StackArgs);
      for (va_t Callee : Effect->StackTailCallees)
        Callers[Callee].push_back(Entry);
    }
    StackArgs.insert(FixedEntryStackArgs.begin(), FixedEntryStackArgs.end());
    std::deque<va_t> StackWork;
    llvm::DenseSet<va_t> StackQueued;
    for (const auto &Item : Callers) {
      StackWork.push_back(Item.first);
      StackQueued.insert(Item.first);
    }
    while (!StackWork.empty()) {
      const va_t Callee = StackWork.front();
      StackWork.pop_front();
      StackQueued.erase(Callee);
      const auto From = StackArgs.find(Callee);
      for (va_t Caller : Callers.find(Callee)->second) {
        const auto To = StackArgs.find(Caller);
        if (To == StackArgs.end())
          continue;
        if (From == StackArgs.end())
          StackArgs.erase(To);
        else if (To->second < From->second)
          To->second = From->second;
        else
          continue;
        if (Callers.contains(Caller) && StackQueued.insert(Caller).second)
          StackWork.push_back(Caller);
      }
    }
  }

  // Entry reads, also a least fixed point: a body we do not fully
  // know has none, and neither does one that tail-calls code whose
  // reads are unknown. Collect these dependencies once rather than
  // rescanning every instruction for each link in a tail-call chain.
  Callers.clear();
  // Keep the direct read dependencies while examining tail calls.
  // Every non-fixed body except an incomplete one gets a job below,
  // including partial bodies whose certain reads still reach callers.
  using Record = RetainedCallReads::Record;
  if (Previous && (Previous->Volatile != VolatileFamilies ||
                   Previous->Arguments != ArgumentFamilies))
    Previous = nullptr;
  const auto FindPrior = [&](va_t Entry) -> const Record * {
    if (!Previous)
      return nullptr;
    const auto It = Previous->Entries.find(Entry);
    return It == Previous->Entries.end() ? nullptr : &It->second;
  };
  struct PriorBody {
    const Record *Prior;
    bool Same;
    bool RescanTails = false;
  };
  std::vector<PriorBody> Owners;
  if (Current)
    Owners.reserve(Funcs.size());
  std::vector<va_t> Dependencies;
  Dependencies.reserve(Funcs.size());
  std::vector<size_t> Starts;
  Starts.reserve(Funcs.size() + 1);
  llvm::DenseSet<va_t> UnknownReads;
  for (const auto &[Entry, Effect] : Ordered) {
    if (FixedEntryReads.count(Entry))
      continue;
    const bool Declared = Stated.count(Entry);
    if (!Declared && (Effect->Incomplete || Effect->UnknownEntryReads))
      UnknownReads.insert(Entry);
    if (!Declared && Effect->Incomplete)
      continue;
    Starts.push_back(Dependencies.size());
    if (Current) {
      const Record *Prior = FindPrior(Entry);
      const bool Same = Prior && Prior->Owner.lock().get() == Effect;
      Owners.push_back({Prior, Same});
      // Only the addresses travel with the immutable body. Resolve
      // them against this run's targets and rerun invalidation below.
      // A tail call also depends on the current graph's completeness.
      if (Same && Prior->DependencyRow != SIZE_MAX) {
        const size_t Row = Prior->DependencyRow;
        const size_t Begin = Previous->DependencyStarts[Row];
        const size_t End = Previous->DependencyStarts[Row + 1];
        llvm::append_range(
            Dependencies,
            llvm::ArrayRef(Previous->Dependencies).slice(Begin, End - Begin));
        continue;
      }
    }
    // A restored register can be read through its stack slot even
    // without a direct call step naming the same target.
    for (const auto &Read : Effect->SlotReads)
      for (const auto &Call : Read.Observers)
        if (Call.Restored && Call.Callee != InvalidVA)
          Dependencies.push_back(Call.Callee);
    const bool Partial = Declared || Effect->UnknownEntryReads;
    for (const RegisterBlock &Block : Effect->Blocks)
      for (const RegisterStep &Step : Block.Steps) {
        if (Step.Callee != InvalidVA)
          Dependencies.push_back(Step.Callee);
        if (Step.ImportCallee != InvalidVA)
          Dependencies.push_back(Step.ImportCallee);
        if (Step.ArgumentsFrom != InvalidVA)
          Dependencies.push_back(Step.ArgumentsFrom);
        if (Partial || (!Step.TailCallee && !Step.UnknownTailCall))
          continue;
        if (Current)
          Owners.back().RescanTails = true;
        if (Step.UnknownTailCall && Step.ImportCallee != InvalidVA &&
            !FixedEntryReads.count(Step.ImportCallee)) {
          UnknownReads.insert(Entry);
          continue;
        }
        // A tail call through a function-pointer variable forwards to
        // the routine the variable starts at.
        va_t Target = Step.Callee;
        if (Step.UnknownTailCall && Step.ArgumentsFrom != InvalidVA &&
            !FixedEntryReads.count(Step.ArgumentsFrom))
          Target = Step.ArgumentsFrom;
        else if (!Step.TailCallee || FixedEntryReads.count(Target))
          continue;
        // An unresolved tail can still have InvalidVA here. Check the
        // original entries, where a missing address is an ordinary miss.
        if (Funcs.count(Target))
          Callers[Target].push_back(Entry);
        else
          UnknownReads.insert(Entry);
      }
  }
  Starts.push_back(Dependencies.size());
  {
    std::deque<va_t> Work(UnknownReads.begin(), UnknownReads.end());
    while (!Work.empty()) {
      const va_t Callee = Work.front();
      Work.pop_front();
      if (const auto Found = Callers.find(Callee); Found != Callers.end())
        for (va_t Caller : Found->second)
          if (UnknownReads.insert(Caller).second)
            Work.push_back(Caller);
    }
  }
  Callers.clear();
  std::map<va_t, GPRReadWidths> &Reads = Result.EntryReads;
  for (const auto &[Entry, Widths] : FixedEntryReads) {
    auto &Fixed = Reads.emplace_hint(Reads.end(), Entry, Widths)->second;
    Targets[Entry].Widths = &Fixed;
  }
  // A function whose entry reads are unknown, as one that ends in a jump
  // through a pointer, has no summary to bind its callers' operands from.
  // What it reads before control leaves is read all the same: a function
  // that calls it and returns passes those registers on, and its own
  // callers bind them (sqlite3DbMallocSize reads its two arguments before
  // it jumps to the allocator's size routine, and a caller that only hands
  // it both reads both).
  // A variable argument is supplied at the call site. Exclude it from
  // both the initial widths and later updates. Otherwise a recursive
  // caller can join it into its own reads before the callee's first
  // visit, and a later visit cannot retract it.
  const auto OmitVariable = [](GPRReadWidths &Read, GPRFamilyMask Variable) {
    if (Variable)
      for (unsigned I = 0; I < Read.size(); ++I)
        if ((Variable >> I) & 1)
          Read[I] = 0;
  };
  const auto StatedAndRead = [&](va_t Entry) {
    const auto Known = Stated.find(Entry);
    if (Known == Stated.end())
      return GPRReadWidths{};
    GPRReadWidths Read = Known->second.Parameters;
    OmitVariable(Read, Known->second.Variable);
    if (const auto Unread = Result.Unread.find(Entry);
        Unread != Result.Unread.end())
      for (unsigned I = 0; I < Read.size(); ++I)
        if (provesUnread(Unread->second, I, Read[I]))
          Read[I] = 0;
    return Read;
  };
  std::vector<GPRReadWidths> CertainReads;
  CertainReads.reserve(UnknownReads.size());
  // A function's entry reads depend only on those of the routines its steps
  // name, so a change revisits just their readers.  Visiting callees before
  // their callers reaches the same least fixed point while visiting most
  // functions once.
  struct Reading {
    va_t Entry;
    const LocalRegisterEffect *Effect;
    GPRReadWidths *Widths;
    bool Partial;
    bool DeferredCopy = false;
    bool Settled = false;
    // Previous stays immutable until the solve finishes.
    const RetainedCallReads::Record *Prior = nullptr;
  };
  std::vector<Reading> Solved;
  Solved.reserve(Funcs.size());
  for (const auto &[Entry, Effect] : Ordered) {
    auto &T = Targets[Entry];
    T.SavesVectorArguments = Effect->SavesVectorArguments;
    if (T.Widths)
      continue;
    T.Partial = UnknownReads.contains(Entry);
    if (T.Partial && Effect->Incomplete)
      continue;
    if (T.Partial)
      T.Widths = &CertainReads.emplace_back(StatedAndRead(Entry));
    else
      T.Widths =
          &Reads.emplace_hint(Reads.end(), Entry, StatedAndRead(Entry))->second;
    T.Job = Solved.size();
    Solved.push_back({Entry, Effect, T.Widths, T.Partial});
  }

  // An entry read depends on the caller's own steps, on the write mask
  // and kind of each target and on its reads. Compare the first two
  // inputs here. The read dependencies below can contain cycles.
  std::vector<uint8_t> Queued(Solved.size(), 0);
  llvm::DenseSet<va_t> Changed;
  if (Current) {
    Current->Volatile = VolatileFamilies;
    Current->Arguments = ArgumentFamilies;
    // A missing or replaced owner, a different contract, or a dependency
    // on stack slots requires a fresh proof. The ordinary solver also
    // handles all fixed prototypes and dispatch thunks from scratch.
    size_t Matched = 0;
    for (const auto &[Entry, T] : Targets) {
      auto &R = Current->Entries[Entry];
      R.Writes = T.Writes;
      R.SavesVectorArguments = T.SavesVectorArguments;
      if (T.Widths)
        R.Kind = T.Partial ? Record::Partial : Record::Complete;
      const auto *Owner = T.Job == SIZE_MAX ? nullptr : &Owners[T.Job];
      if (Owner && !Owner->RescanTails)
        R.DependencyRow = T.Job;
      if (!Previous)
        continue;
      const Record *Prior = Owner ? Owner->Prior : FindPrior(Entry);
      Matched += Prior != nullptr;
      if (!Prior || Prior->Kind != R.Kind || Prior->Writes != R.Writes ||
          Prior->SavesVectorArguments != R.SavesVectorArguments)
        Changed.insert(Entry);
      else if (Owner) {
        auto &S = Solved[T.Job];
        S.Prior = Prior;
        Queued[T.Job] =
            Owner->Same && !Prior->ReturnDefault && S.Effect->SlotReads.empty();
      }
    }
    // Count the actual intersection. Equal sizes alone can hide a
    // removed target when a different one entered this run.
    if (Previous && Matched < Previous->Entries.size())
      for (const auto &Item : Previous->Entries)
        if (!Current->Entries.contains(Item.first))
          Changed.insert(Item.first);
  }
  std::vector<llvm::SmallVector<size_t, 1>> Named(Solved.size());
  std::vector<llvm::SmallVector<size_t, 1>> Readers(Solved.size());
  // The reader number is unique to this visit. Keep one edge even
  // when a body refers to the same callee through several steps.
  std::vector<size_t> LastReader(Solved.size(), SIZE_MAX);
  for (size_t I = 0; I < Solved.size(); ++I) {
    for (va_t Routine : llvm::ArrayRef(Dependencies)
                            .slice(Starts[I], Starts[I + 1] - Starts[I])) {
      if (Queued[I] && !Changed.empty() && Changed.contains(Routine))
        Queued[I] = 0;
      if (const auto Found = Targets.find(Routine);
          Found != Targets.end() && Found->second.Job != SIZE_MAX &&
          std::exchange(LastReader[Found->second.Job], I) != I)
        Named[I].push_back(Found->second.Job);
    }
    if (Named[I].size() > 1)
      llvm::sort(Named[I]);
    for (size_t Callee : Named[I])
      Readers[Callee].push_back(I);
  }
  if (Previous) {
    // Keep only a closed subset of the previous equations. A changed
    // member invalidates all its readers, including its entire cycle.
    // Never seed a changed cycle with stale bits that the monotone join
    // cannot remove. The remaining entries are already at the same least
    // fixed point and need no visit in the post-order walk.
    llvm::SmallVector<size_t, 32> Dirty;
    for (size_t I = 0; I != Solved.size(); ++I)
      if (!Queued[I])
        Dirty.push_back(I);
    while (!Dirty.empty())
      for (size_t Reader : Readers[Dirty.pop_back_val()])
        if (Queued[Reader]) {
          Queued[Reader] = 0;
          Dirty.push_back(Reader);
        }
    for (size_t I = 0; I != Solved.size(); ++I)
      if (Queued[I]) {
        *Solved[I].Widths = Solved[I].Prior->Widths;
        Solved[I].Settled = true;
      }
  }
  // Depth-first post-order puts every callee outside a cycle first.
  std::deque<size_t> Pending;
  llvm::SmallVector<std::pair<size_t, size_t>, 16> Stack;
  for (size_t Root = 0; Root < Solved.size(); ++Root) {
    if (Queued[Root])
      continue;
    Queued[Root] = 1;
    Stack.emplace_back(Root, 0);
    while (!Stack.empty()) {
      const size_t Node = Stack.back().first;
      size_t &Next = Stack.back().second;
      if (Next < Named[Node].size()) {
        const size_t Callee = Named[Node][Next++];
        if (!Queued[Callee]) {
          Queued[Callee] = 1;
          Stack.emplace_back(Callee, 0);
        }
        continue;
      }
      // A job whose dependencies all finish earlier has its final inputs
      // on the first visit. A dependency on the active stack, or on
      // another reader of such a cycle, still permits later observations.
      Solved[Node].Settled = llvm::all_of(
          Named[Node], [&](size_t Callee) { return Solved[Callee].Settled; });
      Pending.push_back(Node);
      Stack.pop_back();
    }
  }
  // A scalar use may arrive through a cycle after a caller was first
  // visited. Joining a default vector width then would prevent the scalar
  // width from ever reaching that copy. Solve observed reads first.
  const auto Evaluate = [&](size_t I, bool *DeferredCopy) {
    const auto &S = Solved[I];
    GPRReadWidths Next = *S.Widths;
    const auto Known = Stated.find(S.Entry);
    joinReads(Next, entryLiveWidths(*S.Effect, Targets, VolatileFamilies,
                                    ArgumentFamilies, DispatchThunks,
                                    S.Partial || Known != Stated.end(), Result,
                                    VariadicImports, DeferredCopy));
    if (Known != Stated.end())
      OmitVariable(Next, Known->second.Variable);
    return Next;
  };
  const auto Publish = [&](size_t I, const GPRReadWidths &Next) {
    GPRReadWidths &Widths = *Solved[I].Widths;
    if (Next == Widths)
      return;
    Widths = Next;
    for (size_t Reader : Readers[I])
      if (!Queued[Reader]) {
        Queued[Reader] = 1;
        Pending.push_back(Reader);
      }
  };
  llvm::SmallVector<size_t, 4> Deferred;
  const auto Drain = [&] {
    while (!Pending.empty()) {
      const size_t I = Pending.front();
      Pending.pop_front();
      Queued[I] = 0;
      bool Copy = false;
      Publish(I, Evaluate(I, Solved[I].Settled ? nullptr : &Copy));
      if (Copy && !std::exchange(Solved[I].DeferredCopy, true))
        Deferred.push_back(I);
    }
  };
  Drain();
  if (!Deferred.empty()) {
    // Read every unresolved return against the same fixed point before
    // publishing any default. Only the affected callers need another visit.
    llvm::SmallVector<std::pair<size_t, GPRReadWidths>, 4> Results;
    for (size_t I : Deferred)
      if (const auto Next = Evaluate(I, nullptr); Next != *Solved[I].Widths)
        Results.emplace_back(I, Next);
    for (const auto &[I, Next] : Results) {
      if (Current)
        Current->Entries.find(Solved[I].Entry)->second.ReturnDefault = true;
      Publish(I, Next);
    }
    Drain();
  }

  if (Current) {
    Current->DependencyStarts = std::move(Starts);
    Current->Dependencies = std::move(Dependencies);
    for (const auto &S : Solved)
      Current->Entries.find(S.Entry)->second.Widths = *S.Widths;
  }
  for (const auto &[Entry, Known] : Stated)
    if (const auto Own = Reads.find(Entry);
        Own != Reads.end() && !FixedEntryReads.count(Entry))
      joinReads(Own->second, Known.Parameters);

  solveNumberResults(Ordered, ArgumentFamilies, Result);
  return Result;
}

CallRegisterSummaries solveCallRegisterEffects(
    const LocalRegisterEffectRefs &Funcs, GPRFamilyMask VolatileFamilies,
    GPRFamilyMask ArgumentFamilies, const std::set<va_t> &DispatchThunks,
    const std::map<va_t, GPRReadWidths> &PrototypeEntryReads,
    const std::map<va_t, int> &FixedEntryStackArgs,
    const std::set<va_t> &VariadicImports,
    const std::map<va_t, StatedCallRegisters> &Stated) {
  // A Go function reads at entry exactly the register arguments its
  // stack-growth path spills, as a prototype fixes an import's reads.
  return solveEffects(Funcs, VolatileFamilies, ArgumentFamilies, DispatchThunks,
                      PrototypeEntryReads, FixedEntryStackArgs, VariadicImports,
                      Stated, nullptr, nullptr, CallRegisterOutput::All);
}

CallRegisterSummaries solveRetainingCallReads(
    const LocalRegisterEffectRefs &Funcs, GPRFamilyMask VolatileFamilies,
    GPRFamilyMask ArgumentFamilies, const RetainedCallReads *Previous,
    RetainedCallReads &Next, CallRegisterOutput Output) {
  if (llvm::any_of(Funcs, [](auto &F) {
        return F.second->GoArgumentReads.has_value();
      })) {
    Next = RetainedCallReads();
    return solveCallRegisterEffects(Funcs, VolatileFamilies, ArgumentFamilies);
  }
  return solveEffects(Funcs, VolatileFamilies, ArgumentFamilies, {}, {}, {}, {},
                      {}, Previous, &Next, Output);
}

} // namespace neverd
