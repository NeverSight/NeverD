//===- X86LinuxVariadic.cpp - Linux integer va_list frames ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Recover the GPR-only kernel va_start expansion before projecting C. The
/// absence of an SSE save area is not evidence of six named parameters.
//===----------------------------------------------------------------------===//

#include "../abi/MedABIPassDetail.h"
#include "../pass/MedScalarBounds.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/intrinsics/X86/X86RepState.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedNoReturn.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/ir/med/X86/X86LinuxCall.h"
#include "neverd/ir/med/X86/X86LinuxFormat.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <utility>

namespace neverd {
namespace {

struct KernelVaList {
  MedBlock *Init = nullptr;
  MedOp *GP = nullptr;
  MedOp *Overflow = nullptr;
  MedOp *Save = nullptr;
  int64_t Base = 0;
  int64_t Registers = 0;
  MedOp *Consumer = nullptr;
  bool Observed = false;
};

// A logger may trim the last byte of a bounded message. Linux vscnprintf
// returns an int in [0, size) for a positive size <= INT_MAX. Check the
// entire address interval, including buf - 1, without relying on a branch
// to exclude an empty message. vsnprintf would not give this bound.
bool formattedImageByte(const MedVar &Address, const KernelVaList &List,
                        MedDefSiteIndex &Defs, EntryStackOffsetProof &Offsets,
                        const BinaryImage &Image,
                        llvm::SmallVectorImpl<MedDefSite> &Bases) {
  const auto *Call = List.Consumer;
  if (!Call || Call->Opcode != NdOp::CALL || Call->NumInputs != 5 ||
      !Call->Inputs[0].isConst() || !Call->Inputs[1].isConst() ||
      !Call->Inputs[2].isConst() ||
      Offsets.offset(Call->Inputs[4]) != List.Base)
    return false;
  const auto Buffer = Call->Inputs[1].ConstVal;
  const auto Count = Call->Inputs[2].ConstVal;
  if (!Buffer || !Count || Count > INT32_MAX)
    return false;

  auto Definition = [&](const MedVar &Value, NdOp Opcode) -> const MedOp * {
    const auto D = Defs.find(Value);
    return D.Op && !D.Ambiguous && !D.Op->Dead && D.Op->Opcode == Opcode
               ? D.Op
               : nullptr;
  };
  const auto *Last = Definition(Address, NdOp::INT_ADD);
  if (!Last || !Last->Inputs[1].isConst() ||
      Last->Inputs[1].ConstVal != UINT64_MAX)
    return false;
  const auto Site = Defs.find(Last->Inputs[0]);
  const auto *End = Site.Op;
  if (!End || End->Dead || End->Opcode != NdOp::INT_ADD ||
      !End->Inputs[0].isConst() || End->Inputs[0].ConstVal != Buffer)
    return false;
  const auto *Length = Definition(End->Inputs[1], NdOp::INT_SEXT);
  if (!Length || Length->Inputs[0].Size != 4)
    return false;
  const auto *Low = Definition(Length->Inputs[0], NdOp::SUBBYTES);
  if (!Low || !Low->Inputs[1].isConst() || Low->Inputs[1].ConstVal ||
      Definition(Low->Inputs[0], NdOp::CALL) != Call)
    return false;
  const auto Target = Call->Inputs[0].ConstVal;
  const auto *Data = Image.getSectionFor(Buffer - 1);
  if (!Data || !Data->isReadable() || !Data->isWritable() ||
      Data->isExecutable() || Count > Data->Size - (Buffer - Data->VA) ||
      Image.statedFunctionNameAt(Target) != "vscnprintf" ||
      Image.functionHasBytePatch(Target))
    return false;
  // Arithmetic normally consumes a scalar immediate. Here the same
  // constant is the destination of the call that supplies the index.
  if (Image.LoadsAtLinkAddress && !Image.IsRelocatable)
    Bases.push_back(Site);
  return true;
}

bool clearsOffsetWord(const MedOp &Op) {
  return Op.Opcode == NdOp::STORE && Op.Inputs[1].isConst() &&
         Op.Inputs[1].Size == 8 && Op.Inputs[1].ConstVal == 0 &&
         Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
         Op.MemoryOrdering == NdMemoryOrdering::None;
}

// GCC can interleave a local buffer fill with the va_list stores. The
// instruction and its register results stay live. Check the entire write
// against the list and the spills once their locations are known.
bool isRepStore(const MedOp &Op) {
  return Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
         Op.Inputs[0].isConst() &&
         Op.Inputs[0].ConstVal == uint64_t(Intrinsic::X86RepStosState);
}

bool disjointRepStore(const MedOp &Op, EntryStackOffsetProof &Offsets,
                      int64_t Base, int64_t Begin, int64_t End, bool Before) {
  constexpr auto Id = Intrinsic::X86RepStosState;
  const auto Shape = x86RepMedShape(Op, Arch::X64);
  if (!x86RepShapeIsValid(Id, Shape) || !Op.Inputs[2].isConst() ||
      !Op.Inputs[4].isConst() ||
      ((Op.Inputs[4].ConstVal >> X86RepDirectionShift) & 1))
    return false;
  const auto Control = *x86RepControl(Id, Arch::X64, *Shape.Descriptor);
  const auto At = Offsets.offset(Op.Inputs[1]);
  if (Control.AddressBytes != 8 || !At || *At >= 0)
    return false;
  const auto Count = Op.Inputs[2].ConstVal;
  if (Count > (uint64_t{0} - uint64_t(*At)) / Control.ElementBytes)
    return false;
  const auto Limit = int64_t(uint64_t(*At) + Count * Control.ElementBytes);
  return (Before || Limit <= Base || *At >= Base + 24) &&
         (Limit <= Begin || *At >= End);
}

// The three stores can be scheduled in any order. Match one uninterrupted
// group within one block; in particular, never assemble fields from
// different arms of a logging guard.
llvm::SmallVector<KernelVaList, 1>
findKernelVaLists(MedFunc &F, unsigned Fixed, EntryStackOffsetProof &Offsets,
                  llvm::function_ref<bool(const MedOp &)> ContextAccess) {
  llvm::SmallVector<KernelVaList, 1> Result;
  for (auto &B : F.Blocks) {
    MedOp *First = nullptr, *Second = nullptr;
    for (auto &Op : B.Ops) {
      if (Op.Dead)
        continue;
      // The compiler can schedule a read of the caller's context
      // between stores to the private va_list. Never cross a call.
      if (Second && Op.Opcode == NdOp::LOAD && ContextAccess(Op))
        continue;
      if (Second && isRepStore(Op))
        continue;
      if (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::INDIR_CALL ||
          Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INTRINSIC) {
        First = Second = nullptr;
        continue;
      }
      if (Op.Opcode != NdOp::STORE)
        continue;
      if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          Op.MemoryOrdering != NdMemoryOrdering::None) {
        First = Second = nullptr;
        continue;
      }
      // Stack auto-initialization can clear the offset word after
      // overflow_arg_area but before gp_offset. Keep the store. The
      // overlap check below still rejects overwriting a live field.
      if (Second && clearsOffsetWord(Op) && Offsets.offset(Op.Inputs[0]))
        continue;
      // A wrapper can set va_format.va = &args just after writing
      // args.overflow_arg_area. Keep that store: it takes the address
      // without reading the list. Require a separate local word and
      // an entry-block lifetime; a guarded list must not escape.
      if (Second && &B == &F.Blocks.front() && Op.Inputs[1].Size == 8 &&
          Second->Inputs[1].Size == 8 &&
          Offsets.offset(Second->Inputs[1]) == 8) {
        const auto Base = Offsets.offset(Op.Inputs[1]);
        const auto At = Offsets.offset(Op.Inputs[0]);
        if (Base && *Base <= -24 && At && *At <= -8 &&
            (*At + 8 <= *Base || *At >= *Base + 24) &&
            Offsets.offset(Second->Inputs[0]) == *Base + 8)
          continue;
      }
      MedOp *Group[] = {First, Second, &Op};
      First = Second;
      Second = &Op;
      if (!Group[0])
        continue;
      KernelVaList V;
      V.Init = &B;
      for (MedOp *Store : Group) {
        const auto &Value = Store->Inputs[1];
        const auto Dest = Offsets.offset(Store->Inputs[0]);
        if (!Dest || *Dest % 8)
          break;
        if (Value.Size == 4 && Value.isConst() && Value.ConstVal == Fixed * 8 &&
            *Dest <= -24) {
          V.GP = Store;
          V.Base = *Dest;
        } else if (Value.Size == 8) {
          const auto Address = Offsets.offset(Value);
          if (Address == 8)
            V.Overflow = Store;
          else if (Address && *Address <= -48 && *Address % 8 == 0) {
            V.Save = Store;
            V.Registers = *Address;
          }
        }
      }
      if (!V.GP || !V.Overflow || !V.Save || V.Registers < V.Base + 24 ||
          Offsets.offset(V.Overflow->Inputs[0]) != V.Base + 8 ||
          Offsets.offset(V.Save->Inputs[0]) != V.Base + 16)
        continue;
      if (!Result.empty() && (Result.front().Base != V.Base ||
                              Result.front().Registers != V.Registers))
        return {};
      Result.push_back(V);
      First = Second = nullptr;
    }
  }
  return Result;
}

// The kernel omits fp_offset. An inlined va_arg reader need not have a
// logging contract. Use the entry store only to nominate a prefix: the
// list, all spills and both cursor updates still have to agree with it.
unsigned candidatePrefix(const MedBlock &Entry, unsigned Registers) {
  unsigned Fixed = 0;
  for (const auto &Op : Entry.Ops) {
    if (Op.Dead || Op.Opcode != NdOp::STORE)
      continue;
    const auto &Value = Op.Inputs[1];
    if (Value.Size != 4 || !Value.isConst() || !Value.ConstVal ||
        Value.ConstVal % 8 || Value.ConstVal / 8 >= Registers)
      continue;
    if (Fixed && Fixed != Value.ConstVal / 8)
      return 0;
    Fixed = Value.ConstVal / 8;
  }
  return Fixed;
}

// A reader can combine several word advances before writing back. Follow
// the low word of a GP update and every incoming pointer of a shared
// overflow update, but never accept a reset or a different list.
bool advancesCursor(const MedVar &Value, int64_t Field, MedDefSiteIndex &Defs,
                    EntryStackOffsetProof &Offsets) {
  llvm::SmallVector<MedVar, 4> Work{Value};
  llvm::SmallDenseSet<std::pair<int, int>, 8> Seen;
  bool Advanced = false, Read = false;
  while (!Work.empty()) {
    const auto V = Work.pop_back_val();
    if (V.isConst() || V.Id < 0 || V.Size < Value.Size)
      return false;
    if (!Seen.insert({V.Id, V.SSAVer}).second)
      continue;
    const auto D = Defs.find(V);
    if (D.Ambiguous)
      return false;
    if (D.Phi) {
      if (!Advanced || D.Phi->ExceptionalEntry || D.Phi->Args.empty() ||
          D.Phi->Args.size() != D.Block->Preds.size())
        return false;
      for (const auto &[Pred, Input] : D.Phi->Args)
        Work.push_back(Input);
      continue;
    }
    if (!D.Op || D.Op->Dead)
      return false;
    const auto &Op = *D.Op;
    switch (Op.Opcode) {
    case NdOp::LOAD:
      if (!Advanced || Op.Output.Size != Value.Size ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          Op.MemoryOrdering != NdMemoryOrdering::None ||
          Offsets.offset(Op.Inputs[0]) != Field)
        return false;
      Read = true;
      continue;
    case NdOp::INT_ADD:
      if (!Op.Inputs[1].isConst() || !Op.Inputs[1].ConstVal ||
          Op.Inputs[1].ConstVal % 8 || Op.Inputs[1].ConstVal > 48)
        return false;
      Advanced = true;
      break;
    case NdOp::SUBBYTES:
      if (!Op.Inputs[1].isConst() || Op.Inputs[1].ConstVal)
        return false;
      break;
    case NdOp::COPY:
    case NdOp::INT_ZEXT:
      break;
    default:
      return false;
    }
    Work.push_back(Op.Inputs[0]);
  }
  return Read;
}

} // namespace

static MedOp linuxVaLifetime(Intrinsic Id, const MedOp &At,
                             const MedVar &Address) {
  MedOp Op;
  Op.Addr = At.Addr;
  Op.OriginSeq = At.OriginSeq;
  Op.Opcode = NdOp::INTRINSIC;
  Op.addInput(MedVar::makeConst(static_cast<unsigned>(Id), 2));
  Op.addInput(Address);
  return Op;
}

// The i386 displacement in buf[length - 1] can point at the *previous*
// linked object. Keep the proven buffer as the base even when the two
// objects acquire independent storage in C.
static bool bindMessageBuffer(MedFunc &F, MedCallInfo &Use,
                              const MedVar &Length, const MedVar &Last,
                              const BinaryImage &Image,
                              const MedBlockIdIndex &Blocks) {
  auto &Buffer = Use.Args.front();
  const auto &Count = Use.Args[1];
  if (Image.IsRelocatable || !Image.LoadsAtLinkAddress)
    return false;
  auto BindObject = [&](MedVar &Pointer) -> const Symbol * {
    if (!Pointer.isConst() || Pointer.Size != 4 || !Pointer.ConstVal ||
        Pointer.Provenance != ConstantAddressProvenance::Unknown ||
        !Image.isDataAddress(Pointer.ConstVal))
      return nullptr;
    const auto *S = Image.findSymbolAt(Pointer.ConstVal);
    if (!S || !S->Size || S->IsFunc || S->IsSection || S->IsBoundaryGuess ||
        S->Origin != NameOrigin::Stated)
      return nullptr;
    Pointer.Provenance = ConstantAddressProvenance::DataAddress;
    return S;
  };
  const auto Original = Buffer;
  const auto *Object = BindObject(Buffer);
  if (!Object)
    return false;

  // Don't retag a scalar or unrelated push with the same bits. The format's
  // pointer mask or the notifier's data slot must identify the occurrence.
  for (auto &C : F.CallInfos) {
    if (C.IsIndirect || C.SourceCallHint ||
        !llvm::is_contained(C.Args, Original))
      continue;
    const auto *B = Blocks.first(C.BlockId);
    if (!B || C.OpIdx < 0 || size_t(C.OpIdx) >= B->Ops.size())
      continue;
    auto &Op = F.Blocks[B - F.Blocks.data()].Ops[C.OpIdx];
    if (Op.Opcode != NdOp::CALL)
      continue;
    if (Op.ExactArguments && Op.NumInputs == C.Args.size() + 1) {
      for (unsigned K = 0; K < C.Args.size(); ++K)
        if ((Op.ExactPointerInputs & (uint64_t{1} << K)) &&
            C.Args[K] == Original && Op.Inputs[K + 1] == Original)
          Op.Inputs[K + 1] = C.Args[K] = Buffer;
    } else if (Op.NumInputs == 4 && C.Args.size() == 3 &&
               C.Args.back() == Original && Op.Inputs[3] == Original &&
               Image.statedFunctionNameAt(C.TargetAddr) ==
                   "atomic_notifier_call_chain" &&
               !Image.functionHasBytePatch(C.TargetAddr)) {
      // Only the proven message gives the opaque payload an object.
      Op.Inputs[3] = C.Args.back() = Buffer;
    }
  }

  if (Length.Size != 4 || !Count.isConst() || !Count.ConstVal ||
      Count.ConstVal > Object->Size || Count.ConstVal > INT32_MAX)
    return false;
  const auto Bias = MedVar::makeConst(Buffer.ConstVal - 1, 4,
                                      ConstantAddressProvenance::DataAddress);
  bool Changed = false;
  for (auto &B : F.Blocks)
    for (size_t I = 2; I < B.Ops.size(); ++I) {
      auto &Add = B.Ops[I - 2];
      const auto &Extend = B.Ops[I - 1];
      const auto &Access = B.Ops[I];
      if (Add.Opcode != NdOp::INT_ADD || Add.Inputs[0] != Length ||
          Add.Inputs[1] != Bias || Extend.Opcode != NdOp::INT_ZEXT ||
          Extend.Inputs[0] != Add.Output ||
          !((Access.Opcode == NdOp::LOAD && Access.Output.Size == 1) ||
            (Access.Opcode == NdOp::STORE && Access.Inputs[1].Size == 1)) ||
          Access.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          Access.Inputs[0] != Extend.Output)
        continue;
      Add.Inputs[0] = Last;
      Add.Inputs[1] = Buffer;
      Changed = true;
    }
  return Changed;
}

// The allocating pair forwards every named word unchanged. The optional
// context moves the cursor out of ECX into the first outgoing stack word.
static bool forwardsAllocatingPrefix(const MedFunc &F, const MedCallInfo &C) {
  return C.IntegerRegisterArgCount == 3 && C.VarArgFixedCount < 0 &&
         llvm::equal(llvm::ArrayRef(C.Args).drop_back(), F.Params);
}

// The two clock lookup wrappers share a consumer. The connection and
// format are passed through. The first word is either already the hardware
// handle or is converted by the exact getter call feeding this argument.
static bool forwardsLookupPrefix(const MedFunc &F, const MedBlock &B,
                                 const MedCallInfo &C,
                                 const BinaryImage &Image) {
  if (C.IntegerRegisterArgCount != 3 || C.VarArgFixedCount >= 0 ||
      C.Args[1] != F.Params[1])
    return false;
  const auto &Handle = C.Args.front();
  if (Handle == F.Params.front())
    return true;
  for (const auto &Get : F.CallInfos) {
    if (Get.BlockId != B.Id || Get.OpIdx < 0 || Get.OpIdx >= C.OpIdx ||
        Get.IsIndirect || Get.SourceCallHint || Get.Args.size() != 1 ||
        Get.Args.front() != F.Params.front() ||
        Get.IntegerRegisterArgCount != 1 || Get.VarArgFixedCount >= 0)
      continue;
    const auto &Op = B.Ops[Get.OpIdx];
    if (Op.Opcode == NdOp::CALL && !Op.Dead && Op.Output == Handle &&
        Image.statedFunctionNameAt(Get.TargetAddr) == "__clk_get_hw" &&
        !Image.functionHasBytePatch(Get.TargetAddr))
      return true;
  }
  return false;
}

// A four-argument regparm(3) formatter takes the cursor as its first stack
// argument. A guard may skip this block. Keep both lifetime operations in
// the block, not at entry or at a (possibly nonexistent) common return.
static bool recoverPushedList(MedFunc &F, const BinaryImage &Image,
                              EntryStackOffsetProof &Offsets, int64_t First,
                              const MedVar &Format,
                              X86LinuxPatchSites::Logger::Prefix Form) {
  using Prefix = X86LinuxPatchSites::Logger::Prefix;
  const bool Allocating = Form == Prefix::Allocating;
  MedCallInfo *Use = nullptr;
  bool StoredLength = false;
  bool Lookup = false;
  for (auto &C : F.CallInfos)
    for (const auto &Arg : C.Args) {
      if (Arg.Size != 4 || Arg.isConst() || Offsets.offset(Arg) != First)
        continue;
      if (Use || C.IsIndirect || C.SourceCallHint || C.Args.size() != 4 ||
          &Arg != &C.Args.back() || C.Args[2] != Format ||
          Image.functionHasBytePatch(C.TargetAddr))
        return false;
      const auto Name = Image.statedFunctionNameAt(C.TargetAddr);
      if (Allocating) {
        if (Name != "devm_kvasprintf" || !forwardsAllocatingPrefix(F, C))
          return false;
      } else if (Form == Prefix::Clock && Name == "vclkdev_alloc") {
        Lookup = true;
      } else if (!F.IsVariadic) {
        return false;
      } else if (Name == "vscnprintf")
        StoredLength = true;
      else if (Name != "vsnprintf" || C.IntegerRegisterArgCount != 3 ||
               C.VarArgFixedCount >= 0)
        return false;
      Use = &C;
    }
  if (!Use)
    return false;
  MedBlockIdIndex Blocks(F);
  const auto *B = Blocks.first(Use->BlockId);
  if (!B || Use->OpIdx < 0 || size_t(Use->OpIdx) >= B->Ops.size())
    return false;
  if (Lookup && !forwardsLookupPrefix(F, *B, *Use, Image))
    return false;
  auto &Ops = F.Blocks[B - F.Blocks.data()].Ops;
  const size_t At = Use->OpIdx;
  auto &Call = Ops[At];
  if (Call.Opcode != NdOp::CALL || Call.IsTailCall || Call.DoesNotReturn ||
      !Call.NumInputs || !Call.Inputs[0].isConst() ||
      Call.Inputs[0].ConstVal != Use->TargetAddr)
    return false;
  if (Allocating) {
    if (!Use->ArgumentsFromPrototype || !Call.IntegerCallSignature ||
        Call.NumInputs != 5 ||
        !llvm::equal(llvm::ArrayRef(Call.Inputs).slice(1, 4), Use->Args))
      return false;
  } else if (Call.NumInputs != 1)
    return false;
  const auto SP = getTargetRegInfo(Arch::X86).StackPointer;
  size_t I = At;
  while (I && Ops[I - 1].Opcode == NdOp::COPY) {
    const auto &Dest = Ops[--I].Output;
    if (Dest.Kind == MedVar::Reg && Dest.RegOff == SP)
      return false;
  }
  if (I < 2)
    return false;
  auto &Push = Ops[--I];
  const auto &Adjust = Ops[I - 1];
  if (Push.Opcode != NdOp::STORE || Push.NumInputs != 2 ||
      Push.Inputs[1] != Use->Args.back() ||
      Push.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      Push.MemoryOrdering != NdMemoryOrdering::None ||
      Adjust.Opcode != NdOp::INT_SUB || Adjust.Output != Push.Inputs[0] ||
      !Adjust.Inputs[1].isConst() || Adjust.Inputs[1].ConstVal != 4)
    return false;
  const auto Home = Adjust.Output;
  const auto Slot = Offsets.offset(Home);
  if (Home.Kind != MedVar::Reg || Home.Size != 4 || Home.RegOff != SP ||
      !Slot || *Slot > -4 || *Slot % 4)
    return false;

  // The value in the projected frame is not the caller's anonymous
  // argument area. Read the real cursor initialized by va_start instead.
  MedOp Read;
  Read.Addr = Push.Addr;
  Read.OriginSeq = Push.OriginSeq;
  Read.Opcode = NdOp::LOAD;
  Read.Output.Id = med_calling_conv_detail::nextValueId(F);
  Read.Output.TheArch = Arch::X86;
  Read.Output.Size = 4;
  Read.addInput(Home);
  Use->Args.back() = Read.Output;
  if (Allocating)
    Call.Inputs[4] = Read.Output;
  Push = linuxVaLifetime(Intrinsic::X86LinuxVaStart, Push, Home);
  auto End = linuxVaLifetime(Intrinsic::X86LinuxVaEnd, Call, Home);
  auto Last = Read.Output;
  ++Last.Id;
  // vsnprintf returns the length it would have produced, not necessarily
  // the number of bytes in the buffer. Only vscnprintf proves that bound.
  const bool Trim = StoredLength && bindMessageBuffer(F, *Use, Call.Output,
                                                      Last, Image, Blocks);
  if (Trim) {
    MedOp Index;
    Index.Addr = Call.Addr;
    Index.OriginSeq = Call.OriginSeq;
    Index.Opcode = NdOp::INT_SUB;
    Index.Output = Last;
    Index.addInput(Call.Output);
    Index.addInput(MedVar::makeConst(1, 4));
    Ops.insert(Ops.begin() + At + 1, std::move(Index));
  }
  Ops.insert(Ops.begin() + At + 1, std::move(End));
  Ops.insert(Ops.begin() + I + 1, std::move(Read));
  for (auto &C : F.CallInfos)
    if (C.BlockId == B->Id && C.OpIdx >= 0 && size_t(C.OpIdx) >= At)
      C.OpIdx += &C == Use ? 1 : 2 + Trim;
  F.NativeIntegerVaList = true;
  return true;
}

// A logger may send the same list to a stacked consumer in one arm and a
// register consumer in the other. Keep the two lifetimes block-local.
static bool recoverStoredList(MedFunc &F, MedBlock &Block,
                              const BinaryImage &Image,
                              EntryStackOffsetProof &Offsets, int64_t First,
                              const MedVar &Format,
                              const MedCallInfo *Expected = nullptr) {
  auto &Ops = Block.Ops;
  MedDefSiteIndex Defs(F);
  auto Address = [&](MedVar V) {
    if (V.Size == 8) {
      const auto D = Defs.find(V);
      if (!D.Ambiguous && D.Op && D.Op->Opcode == NdOp::INT_ZEXT &&
          D.Op->NumInputs == 1 && D.Op->Inputs[0].Size == 4)
        V = D.Op->Inputs[0];
    }
    return V;
  };
  size_t Init = Ops.size(), Use = Ops.size();
  MedVar Home;
  std::optional<MedVar> Reload;
  int64_t Slot = 0;
  std::optional<int64_t> Pair;
  bool Linked = false;
  for (auto [I, Op] : llvm::enumerate(Ops)) {
    if (Op.Dead)
      continue;
    if (Op.Opcode == NdOp::STORE && Op.NumInputs == 2) {
      const auto Dest = Address(Op.Inputs[0]);
      const auto &V = Op.Inputs[1];
      const auto At = Offsets.offset(Dest);
      const auto From = Offsets.offset(V);
      if (Init == Ops.size() && From != First)
        continue;
      if (Op.MemoryOrdering != NdMemoryOrdering::None ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          Dest.Size != 4 || V.Size != 4 || !At || *At > -4 || *At % 4)
        return false;
      if (Init == Ops.size()) {
        Init = I;
        Home = Dest;
        Slot = *At;
        continue;
      }
      if (*At == Slot || From == First)
        return false;
      if (V == Format) {
        if (Pair)
          return false;
        Pair = *At;
      } else if (Pair && !Linked && *At == *Pair + 4 && From == Slot) {
        Linked = true;
      } else {
        return false;
      }
    } else if (Init != Ops.size() && Op.Opcode == NdOp::LOAD) {
      if (Op.NumInputs != 1 || Op.Output.Size != 4 ||
          Op.MemoryOrdering != NdMemoryOrdering::None ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        return false;
      // The fixed asmlinkage signature already materialized the load of
      // the pushed word. Retain it: after va_start it reads the real list.
      if (!Pair || Linked || Reload || Offsets.offset(Op.Inputs[0]) != Slot)
        return false;
      Reload = Op.Output;
    } else if (Init != Ops.size() && Op.Opcode == NdOp::CALL) {
      const auto *C = F.findCall(Block.Id, I);
      if (!C || (Expected && Expected != C) || C->IsIndirect ||
          C->SourceCallHint || Op.IsTailCall || Op.DoesNotReturn || !Pair ||
          !Op.IntegerCallSignature || !Op.NumInputs || !Op.Inputs[0].isConst())
        return false;
      const auto *S = Image.findSymbolAt(Op.Inputs[0].ConstVal);
      if (!S)
        return false;
      if (Linked) {
        if (S->Name != "__dev_printk" || Reload || C->Args.size() != 3 ||
            Offsets.offset(C->Args.back()) != Pair)
          return false;
      } else if (S->Name != "vprintk" || !Reload || *Pair + 4 != Slot ||
                 C->Args.size() != 2 || C->Args.front() != Format ||
                 C->Args.back() != *Reload)
        return false;
      Use = I;
      break;
    } else if (Init != Ops.size() &&
               (Op.Opcode == NdOp::INDIR_CALL || Op.Opcode == NdOp::INTRINSIC))
      return false;
  }
  if (Use == Ops.size())
    return false;
  Ops[Init] = linuxVaLifetime(Intrinsic::X86LinuxVaStart, Ops[Init], Home);
  Ops.insert(Ops.begin() + Use + 1,
             linuxVaLifetime(Intrinsic::X86LinuxVaEnd, Ops[Use], Home));
  for (auto &C : F.CallInfos)
    if (C.BlockId == Block.Id && C.OpIdx >= 0 && size_t(C.OpIdx) > Use)
      ++C.OpIdx;
  return true;
}

// A register-only va_start has no stack home in the input. Do not borrow
// a spill slot or point at the anonymous area of the reconstructed frame.
// The value form of va_start returns the address of a private native list.
static void insertRegisterList(MedBlock &Block, MedCallInfo &Use, int &Next) {
  auto &Ops = Block.Ops;
  const size_t At = Use.OpIdx;
  auto &Call = Ops[At];
  const size_t List = Use.Args.size();
  MedOp Start;
  Start.Addr = Call.Addr;
  Start.OriginSeq = Call.OriginSeq;
  Start.Opcode = NdOp::INTRINSIC;
  Start.addInput(
      MedVar::makeConst(static_cast<unsigned>(Intrinsic::X86LinuxVaStart), 2));
  Start.Output.TheArch = Arch::X86;
  Start.Output.Id = Next++;
  Start.Output.Size = 4;
  MedOp Read;
  Read.Addr = Call.Addr;
  Read.OriginSeq = Call.OriginSeq;
  Read.Opcode = NdOp::LOAD;
  Read.addInput(Start.Output);
  Read.Output = Start.Output;
  Read.Output.Id = Next++;
  Call.Inputs[List] = Use.Args.back() = Read.Output;
  auto End = linuxVaLifetime(Intrinsic::X86LinuxVaEnd, Call, Start.Output);
  std::array Forward{std::move(Start), std::move(Read), std::move(Call)};
  Call = std::move(End);
  Ops.insert(Ops.begin() + At, std::make_move_iterator(Forward.begin()),
             std::make_move_iterator(Forward.end()));
}

// The same va_start can be duplicated on mutually exclusive branches.
// A single successor walk from every site rejects a second use on any
// path, including a back edge to the first consumer.
static bool
separateListPaths(const MedFunc &F,
                  const llvm::SmallDenseMap<int, MedCallInfo *, 4> &Uses) {
  MedBlockIdIndex Blocks(F);
  llvm::SmallVector<int, 8> Work;
  auto Append = [&](int Id) {
    const auto *B = Blocks.first(Id);
    if (!B || !B->ExceptionalSuccs.empty())
      return false;
    Work.append(B->Succs.begin(), B->Succs.end());
    return true;
  };
  for (const auto &Site : Uses)
    if (!Append(Site.first))
      return false;
  llvm::SmallDenseSet<int, 8> Seen;
  while (!Work.empty()) {
    const int Id = Work.pop_back_val();
    if (Seen.insert(Id).second && (Uses.count(Id) || !Append(Id)))
      return false;
  }
  return true;
}

static bool recoverRegisterList(MedFunc &F, const BinaryImage &Image,
                                EntryStackOffsetProof &Offsets, int64_t First,
                                const MedVar &Format, bool Allocating) {
  MedDefSiteIndex Defs(F);
  llvm::SmallDenseMap<int, MedCallInfo *, 4> Uses;
  const MedCallInfo *Stacked = nullptr;
  for (auto &C : F.CallInfos) {
    if (C.IsIndirect || C.SourceCallHint || !C.ArgumentsFromPrototype)
      continue;
    if (!Allocating && C.Args.size() == 2 && C.Args[0] == Format &&
        Image.statedFunctionNameAt(C.TargetAddr) == "vprintk") {
      if (Stacked || Image.functionHasBytePatch(C.TargetAddr))
        return false;
      Stacked = &C;
      continue;
    }
    const size_t Count = C.Args.size();
    if ((Count != 2 && Count != 3) || C.IntegerRegisterArgCount != Count ||
        C.Args.back().Size != 4 || C.Args.back().isConst())
      continue;
    const auto Name = Image.statedFunctionNameAt(C.TargetAddr);
    if (Allocating) {
      if (Name != "kvasprintf")
        continue;
      if (!forwardsAllocatingPrefix(F, C))
        return false;
    } else if (Count == 2) {
      if (Name != "acpi_os_vprintf")
        continue;
    } else if (Name != "seq_buf_vprintf" && Name != "seq_vprintf" &&
               Name != "trace_seq_vprintf" && Name != "trace_check_vprintf" &&
               Name != "bpf_verifier_vlog")
      continue;
    if (C.Args[Count - 2] != Format) {
      // trace_event_format(iter, fmt) can replace the format string.
      // Only its actual result, not any later value in EAX, carries
      // the named format to a trace consumer. Keep that result in EDX.
      if ((Name != "trace_seq_vprintf" && Name != "trace_check_vprintf") ||
          C.Args[1].isConst() || F.Params.size() < 2)
        return false;
      const auto *Convert = Defs.find(C.Args[1]).Op;
      if (!Convert || Convert->Dead || Convert->Opcode != NdOp::CALL ||
          !Convert->IntegerCallSignature || Convert->SourceCallHint ||
          Convert->NumInputs != 3 || !Convert->Inputs[0].isConst() ||
          Convert->Inputs[1] != F.Params.front() ||
          Convert->Inputs[2] != Format ||
          Image.statedFunctionNameAt(Convert->Inputs[0].ConstVal) !=
              "trace_event_format" ||
          Image.functionHasBytePatch(Convert->Inputs[0].ConstVal))
        return false;
    }
    if (Image.functionHasBytePatch(C.TargetAddr) ||
        Offsets.offset(C.Args.back()) != First ||
        !Uses.try_emplace(C.BlockId, &C).second)
      return false;
  }
  if (Uses.empty() || (Uses.size() > 1 && !separateListPaths(F, Uses)))
    return false;
  // Validate every call before changing the first one. Keep block order
  // for the synthetic values, independent of the site index iteration.
  llvm::SmallVector<MedBlock *, 2> Sites;
  MedBlock *Other = nullptr;
  for (auto &B : F.Blocks) {
    if (Stacked && B.Id == Stacked->BlockId)
      Other = &B;
    const auto *Use = Uses.lookup(B.Id);
    if (!Use)
      continue;
    if (Use->OpIdx < 0 || size_t(Use->OpIdx) >= B.Ops.size())
      return false;
    const auto &Call = B.Ops[Use->OpIdx];
    const size_t List = Use->Args.size();
    if (Call.Opcode != NdOp::CALL || Call.IsTailCall || Call.DoesNotReturn ||
        !Call.IntegerCallSignature || Call.NumInputs != List + 1 ||
        !Call.Inputs[0].isConst() ||
        Call.Inputs[0].ConstVal != Use->TargetAddr ||
        (Allocating && Call.Inputs[1] != Use->Args.front()) ||
        Call.Inputs[List - 1] != Use->Args[List - 2] ||
        Call.Inputs[List] != Use->Args.back())
      return false;
    Sites.push_back(&B);
  }
  if (Sites.size() != Uses.size())
    return false;
  if (Stacked &&
      (!Other || Uses.count(Other->Id) ||
       !recoverStoredList(F, *Other, Image, Offsets, First, Format, Stacked)))
    return false;

  int Next = med_calling_conv_detail::nextValueId(F);
  for (auto *B : Sites)
    insertRegisterList(*B, *Uses.lookup(B->Id), Next);
  for (auto &C : F.CallInfos)
    if (auto *Use = Uses.lookup(C.BlockId); Use && C.OpIdx > Use->OpIdx)
      C.OpIdx += 3;
  for (auto &Site : Uses)
    Site.second->OpIdx += 2;
  return true;
}

// A va_format can be built before or after va_start, and shared by
// several logging paths. The pair must escape to a variadic sink and
// point to the actual cursor home, not just somewhere in the frame.
static bool recoverMessageList(MedFunc &F, const BinaryImage &Image,
                               EntryStackOffsetProof &Offsets, int64_t First,
                               const MedVar &Format) {
  llvm::SmallVector<int64_t, 2> Messages;
  for (const auto &C : F.CallInfos) {
    if (C.IsIndirect || C.SourceCallHint || C.Args.empty())
      continue;
    const auto *Sink = x86LinuxLogger(&Image, C.TargetAddr);
    if (!Sink || Sink->Scan || C.Args.size() <= Sink->FixedCount)
      continue;
    if (auto At = Offsets.offset(C.Args.back()); At && *At <= -8 && !(*At % 4))
      Messages.push_back(*At);
  }
  if (Messages.empty())
    return false;

  MedDefSiteIndex Defs(F);
  std::optional<int64_t> Pair, Home;
  MedOp *Start = nullptr;
  MedVar Cursor;
  int64_t Slot = 0;
  for (auto &Op : F.Blocks.front().Ops) {
    if (Op.Dead)
      continue;
    if (Op.Opcode != NdOp::STORE) {
      if ((Pair || Start) &&
          (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
           Op.Opcode == NdOp::INTRINSIC))
        return false;
      continue;
    }
    if (Op.NumInputs != 2)
      return false;
    const auto &Value = Op.Inputs[1];
    const auto From = Offsets.offset(Value);
    if (!Pair && !Start && Value != Format && From != First)
      continue;
    auto Dest = Op.Inputs[0];
    if (Dest.Size == 8) {
      const auto D = Defs.find(Dest);
      if (D.Ambiguous || !D.Op || D.Op->Opcode != NdOp::INT_ZEXT ||
          D.Op->NumInputs != 1)
        return false;
      Dest = D.Op->Inputs[0];
    }
    const auto At = Offsets.offset(Dest);
    if (Op.MemoryOrdering != NdMemoryOrdering::None ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Dest.Size != 4 || Value.Size != 4 || !At || *At > -4 || *At % 4)
      return false;
    if (!Pair && Value == Format) {
      if (!llvm::is_contained(Messages, *At))
        return false;
      Pair = At;
    } else if (!Start && From == First) {
      Start = &Op;
      Cursor = Dest;
      Slot = *At;
    } else if (Pair && !Home && *At == *Pair + 4 && From) {
      Home = From;
    } else if (!Start || Pair || *At == Slot || From == First) {
      return false;
    }
    // Before the two message words, a disjoint local may be initialized
    // between va_start and the pair. No ambiguous store may cross it.
    if (!Start || !Home)
      continue;
    if (Slot != *Home || Slot == *Pair || Slot == *Pair + 4)
      return false;
    *Start = linuxVaLifetime(Intrinsic::X86LinuxVaStart, *Start, Cursor);
    for (auto &B : F.Blocks)
      if (!B.Ops.empty() && B.Ops.back().Opcode == NdOp::RETURN)
        B.Ops.insert(B.Ops.end() - 1, linuxVaLifetime(Intrinsic::X86LinuxVaEnd,
                                                      B.Ops.back(), Cursor));
    return true;
  }
  return false;
}

// i386 passes every variadic argument on the stack, including in a regparm
// kernel. The address just past the named words is the *value* of a
// va_list. In a recompiled frame the corresponding local address is not a
// substitute for it. A list may be forwarded in a register, on the
// stack, or as a pointer in struct va_format { fmt, &args }.
void recoverI386LinuxVaList(MedFunc &F, const BinaryImage &Image) {
  const auto *Log = x86LinuxLogger(&Image, F.Entry);
  if (Image.Arch != Arch::X86 || !Log || !Log->FixedCount ||
      F.Params.size() != Log->FixedCount || F.NativeIntegerVaList ||
      F.SourceParametersBound || F.SourceTypeHint || F.SkippedSSA ||
      F.VariadicOverflowCount || !F.CompleteLiftCoverage || F.Blocks.empty() ||
      F.Blocks.front().StartAddr != F.Entry ||
      !F.Blocks.front().Preds.empty() || F.ExceptionMetadata ||
      llvm::any_of(F.Params, [](const MedVar &P) {
        return P.RegOff != kNoParamReg || P.Size != 4;
      }))
    return;
  EntryStackOffsetProof Offsets(F, Arch::X86, BinaryFormat::ELF);
  const int64_t First = 4 * (Log->FixedCount + 1);
  const auto Format = F.Params[Log->formatIndex()];
  using Prefix = X86LinuxPatchSites::Logger::Prefix;
  const bool Allocating = Log->Form == Prefix::Allocating;
  if ((F.IsVariadic || Allocating || Log->Form == Prefix::Clock) &&
      !Log->Scan &&
      recoverPushedList(F, Image, Offsets, First, Format, Log->Form)) {
    F.IsVariadic = true;
    return;
  }
  if ((!Log->Scan &&
       (recoverRegisterList(F, Image, Offsets, First, Format, Allocating) ||
        recoverMessageList(F, Image, Offsets, First, Format))) ||
      recoverStoredList(F, F.Blocks.front(), Image, Offsets, First, Format)) {
    F.IsVariadic = true;
    F.NativeIntegerVaList = true;
  }
}

void recoverX64LinuxVaList(MedFunc &F, const BinaryImage &Image) {
  if (!Image.X86LinuxSites || Image.Arch != Arch::X64 || F.SkippedSSA ||
      F.SourceTypeHint || F.SourceParametersBound || F.Blocks.empty() ||
      F.Blocks.front().StartAddr != F.Entry ||
      !F.Blocks.front().Preds.empty() || !F.CompleteLiftCoverage ||
      F.VariadicOverflowCount || F.IsVariadic || F.ExceptionMetadata)
    return;
  const auto Regs =
      getTargetRegInfo(Arch::X64).integerParamRegs(BinaryFormat::ELF);
  if (F.Params.size() != Regs.size())
    return;
  const auto *Log = x86LinuxLogger(&Image, F.Entry);
  const unsigned Fixed =
      Log ? Log->FixedCount : candidatePrefix(F.Blocks.front(), Regs.size());
  if (!Fixed || Fixed >= Regs.size() ||
      (!Log && (Image.X86LinuxSites->Loggers.contains(F.Entry) ||
                Image.functionHasBytePatch(F.Entry))))
    return;
  for (size_t I = 0; I < Regs.size(); ++I)
    if (F.Params[I].RegOff != Regs[I] || (I >= Fixed && F.Params[I].Size != 8))
      return;

  EntryStackOffsetProof Offsets(F, Arch::X64, BinaryFormat::ELF);
  MedDefSiteIndex Defs(F);
  auto NamedBase = [&](MedVar Address) {
    if (auto Def = Defs.find(Address);
        Def.Op && !Def.Ambiguous && Def.Op->Opcode == NdOp::INT_ADD &&
        Def.Op->NumInputs == 2 && Def.Op->Inputs[1].isConst())
      Address = Def.Op->Inputs[0];
    if (Address.Kind == MedVar::Reg || Address.Kind == MedVar::Param)
      for (unsigned I = 0; I < Fixed; ++I)
        if (Address.Id == F.Params[I].Id &&
            Address.SSAVer == F.Params[I].SSAVer)
          return I;
    return Fixed;
  };
  // A fixed field of the incoming object is disjoint from the
  // callee's own frame. This says nothing about a pointer loaded from
  // that object, or about the value stored through it.
  using Prefix = X86LinuxPatchSites::Logger::Prefix;
  const auto Form = Log ? std::optional{Log->Form} : std::nullopt;
  auto ContextAccess = [&](const MedOp &Op) {
    return (Form == Prefix::Context || Form == Prefix::Kobject ||
            Form == Prefix::LogLevel || Form == Prefix::ContextOffset) &&
           Fixed > 1 &&
           Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
           Op.MemoryOrdering == NdMemoryOrdering::None &&
           NamedBase(Op.Inputs[0]) == 0;
  };
  // RIP-relative memory operands can still have a single address
  // materialization here, before general copy propagation. A direct
  // image access (e.g. vmcoreinfo_size in BSS) cannot alias this
  // activation's private stack. Check the stored value separately.
  auto ImageAccess = [&](const MedOp &Op, unsigned Bytes) {
    if (Op.MemoryOrdering != NdMemoryOrdering::None)
      return false;
    const auto *Address = &Op.Inputs[0];
    if (!Address->isConst()) {
      const auto D = Defs.find(*Address);
      if (!D.Op || D.Ambiguous || D.Op->Opcode != NdOp::COPY ||
          !D.Op->Inputs[0].isConst())
        return false;
      Address = &D.Op->Inputs[0];
    }
    const auto VA = Address->ConstVal;
    const auto *Segment = Image.getSegmentFor(VA);
    return Segment && Segment->isReadable() &&
           Bytes <= Segment->Size - (VA - Segment->VA) &&
           !Image.isCodeAddress(VA);
  };
  auto Lists = findKernelVaLists(F, Fixed, Offsets, ContextAccess);
  if (Lists.empty())
    return;
  const auto *V = &Lists.front();
  // The fs_context logger also indexes its array of message pointers.
  // Require the incoming object itself, a scaled word index and a bound
  // on every path; a pointer loaded out of that object is not the base.
  llvm::SmallVector<MedVar, 2> MessageIndices;
  auto MessageSlot = [&](const MedOp &Op, unsigned Bytes) {
    if (Form != Prefix::LogLevel || Bytes != 8 ||
        Op.MemoryOrdering != NdMemoryOrdering::None)
      return false;
    const auto Field = Defs.find(Op.Inputs[0]);
    if (!Field.Op || Field.Ambiguous || Field.Op->Opcode != NdOp::INT_ADD ||
        !Field.Op->Inputs[1].isConst() ||
        Field.Op->Inputs[1].ConstVal > UINT32_MAX)
      return false;
    const auto Base = Defs.find(Field.Op->Inputs[0]);
    if (!Base.Op || Base.Ambiguous || Base.Op->Opcode != NdOp::INT_ADD ||
        NamedBase(Base.Op->Inputs[0]) != 0)
      return false;
    const auto Scale = Defs.find(Base.Op->Inputs[1]);
    if (!Scale.Op || Scale.Ambiguous || Scale.Op->Opcode != NdOp::INT_MULT ||
        !Scale.Op->Inputs[1].isConst() || Scale.Op->Inputs[1].ConstVal != Bytes)
      return false;
    const auto &Index = Scale.Op->Inputs[0];
    const auto Def = Defs.find(Index);
    if (Def.Ambiguous)
      return false;
    if (!Def.Phi) {
      MessageIndices.push_back(Index);
    } else {
      // Full and non-full buffer paths can mask the index separately.
      // A recursive join or any unproved arm still has no scalar bound.
      if (Def.Phi->Args.empty() ||
          Def.Phi->Args.size() != Def.Block->Preds.size())
        return false;
      for (const auto &[Pred, Value] : Def.Phi->Args)
        MessageIndices.push_back(Value);
    }
    return true;
  };
  llvm::SmallVector<MedOp *, 6> Spills(Regs.size(), nullptr);
  llvm::SmallVector<MedOp *, 6> Seeds;
  auto Anonymous = [&](const MedVar &Arg) -> std::optional<size_t> {
    if (Arg.Kind != MedVar::Reg && Arg.Kind != MedVar::Param)
      return std::nullopt;
    for (size_t I = Fixed; I < Regs.size(); ++I)
      if (Arg.Id == F.Params[I].Id && Arg.SSAVer == F.Params[I].SSAVer)
        return I;
    return std::nullopt;
  };
  const int64_t Begin = V->Registers + Fixed * 8;
  const int64_t End = V->Registers + 48;
  const auto InArea = [&](const MedVar &Value) {
    if (Value.Size != 8 || Value.isConst())
      return false;
    const auto At = Offsets.offset(Value);
    return At && *At >= V->Registers && *At < End;
  };
  auto &Entry = F.Blocks.front();
  const bool Guarded = V->Init != &Entry;
  // A conditional or repeated va_start must end on its own path. Every
  // restart of the same list needs its own complete initializer and
  // returning consumer before another start or a control-flow edge.
  const bool Repeated = Lists.size() > 1;
  const bool Scoped = Guarded || Repeated;
  // Some formatters consume a word themselves after forwarding the
  // va_list. Prove both cursor increments and the register-save reload
  // just as for a local va_arg loop; a logger name alone is not enough.
  const bool WalkCursor = !Log || Form == Prefix::CursorReader;
  if (WalkCursor && Scoped)
    return;
  bool AdvanceGP = false, AdvanceOverflow = false, ReadSave = false;
  auto CursorAccess = [&](const MedOp &Op, int64_t At, unsigned Bytes) {
    if (!WalkCursor || Op.MemoryOrdering != NdMemoryOrdering::None)
      return false;
    if (At == V->Base + 16 && Bytes == 8 && Op.Opcode == NdOp::LOAD) {
      ReadSave = true;
      return true;
    }
    const bool GP = At == V->Base && Bytes == 4;
    if (!GP && (At != V->Base + 8 || Bytes != 8))
      return false;
    if (Op.Opcode == NdOp::LOAD)
      return true;
    if (!advancesCursor(Op.Inputs[1], At, Defs, Offsets))
      return false;
    (GP ? AdvanceGP : AdvanceOverflow) = true;
    return true;
  };
  // A repeated list has no saved address outside its own lifetime. This
  // permits reloads from other local objects, but not of a va_list field.
  const auto ListField = [&](int64_t At) {
    return At >= V->Base && At < V->Base + 24;
  };
  // Pointers read from the two cursor fields belong to the private
  // implementation of va_start. Reading *through* them yields an actual
  // operand, but publishing or writing through the cursor itself would
  // expose the relative layout of the compiler's new frame. Visit each
  // definition at most once across all observable uses.
  llvm::SmallDenseSet<std::pair<int, int>, 8> PrivateUses;
  auto ExposesCursor = [&](const MedVar &Root) {
    if (!WalkCursor)
      return false;
    llvm::SmallVector<MedVar, 4> Pending{Root};
    while (!Pending.empty()) {
      const auto Value = Pending.pop_back_val();
      if (Value.isConst() || Value.Id < 0 ||
          !PrivateUses.insert({Value.Id, Value.SSAVer}).second)
        continue;
      if (const auto At = Offsets.offset(Value)) {
        if (ListField(*At))
          return true;
        continue;
      }
      const auto D = Defs.find(Value);
      if (D.Ambiguous)
        return true;
      if (D.Phi) {
        for (const auto &[Pred, Arg] : D.Phi->Args)
          Pending.push_back(Arg);
      } else if (D.Op && D.Op->Opcode == NdOp::LOAD) {
        const auto At = Offsets.offset(D.Op->Inputs[0]);
        if (At && ListField(*At))
          return true;
      } else if (D.Op && D.Op->Opcode != NdOp::CALL &&
                 D.Op->Opcode != NdOp::INDIR_CALL) {
        Pending.append(D.Op->Inputs.begin(),
                       D.Op->Inputs.begin() + D.Op->NumInputs);
      }
    }
    return false;
  };
  llvm::SmallVector<int64_t, 2> ClearedLocals;
  llvm::SmallDenseMap<std::pair<int, int>, KernelVaList *, 4> Consumers;
  size_t Next = 0;
  // Nested guards may merge unnamed inputs or a register holding the
  // save base with call clobbers. Compute their forward phi closure
  // once; remove it only if no value escapes to a non-phi user.
  using Key = std::pair<int, int>;
  const auto key = [](const MedVar &V) { return Key{V.Id, V.SSAVer}; };
  llvm::SmallDenseSet<Key, 8> Joins;
  llvm::SmallVector<Key, 8> Work;
  auto Enqueue = [&](Key K) {
    if (Joins.insert(K).second)
      Work.push_back(K);
  };
  // A save pointer materialized in a GPR may also seed a low-word
  // view on a cold edge. Treat it like an unused spill join, but
  // only if neither the view nor any of its phis is observed.
  auto SaveView = [&](const MedOp &Op) {
    return Op.Opcode == NdOp::SUBBYTES && Op.Inputs[0] == V->Save->Inputs[1] &&
           Op.Inputs[1].isConst() && !Op.Inputs[1].ConstVal;
  };
  for (auto &Op : Entry.Ops)
    if (!Op.Dead && SaveView(Op)) {
      Enqueue(key(Op.Output));
      Seeds.push_back(&Op);
    }
  for (const auto &B : F.Blocks)
    for (const auto &Phi : B.Phis)
      if (llvm::any_of(Phi.Args, [&](const auto &A) {
            return Anonymous(A.second).has_value() || InArea(A.second);
          }))
        Enqueue(key(Phi.Output));
  auto Joined = [&](const MedVar &V) {
    return !Joins.empty() && V.Id >= 0 && Joins.contains(key(V));
  };
  if (!Joins.empty()) {
    llvm::SmallDenseMap<Key, llvm::SmallVector<Key, 2>, 8> Users;
    for (const auto &B : F.Blocks)
      for (const auto &Phi : B.Phis)
        for (const auto &[Pred, Value] : Phi.Args)
          if (!Value.isConst() && Value.Id >= 0)
            Users[key(Value)].push_back(key(Phi.Output));
    while (!Work.empty())
      if (const auto It = Users.find(Work.pop_back_val()); It != Users.end())
        for (Key Next : It->second)
          Enqueue(Next);
    for (const auto &Kill : F.CallClobbers)
      if (Joined(Kill.PreservedInput))
        return;
    for (const auto &Candidate : F.StructReturnCandidates)
      if (llvm::any_of(Candidate.Fields, Joined))
        return;
  }
  // A guard may traverse the logger's input objects, e.g. a chain
  // of parent descriptors or a table indexed by an object field. Walk
  // the address dependencies once, including every phi arm. A stack
  // reload of an unproved slot, an implicit input or an opaque result
  // cannot certify independence from the private register-save area.
  llvm::SmallDenseSet<Key, 16> Checked;
  auto ExternalValue = [&](const MedVar &Root) {
    llvm::SmallVector<MedVar, 8> Pending{Root};
    while (!Pending.empty()) {
      const auto Value = Pending.pop_back_val();
      if (Value.isConst() || NamedBase(Value) != Fixed)
        continue;
      if (Value.Id < 0)
        return false;
      if (!Checked.insert(key(Value)).second)
        continue;
      if (Offsets.offset(Value))
        return false;
      const auto Def = Defs.find(Value);
      if (Def.Ambiguous)
        return false;
      if (Def.Phi) {
        if (Def.Phi->Args.empty() ||
            Def.Phi->Args.size() != Def.Block->Preds.size())
          return false;
        for (const auto &[Pred, Input] : Def.Phi->Args)
          Pending.push_back(Input);
        continue;
      }
      if (!Def.Op || Def.Op->Dead || !Def.Op->NumInputs)
        return false;
      const auto &Op = *Def.Op;
      switch (Op.Opcode) {
      case NdOp::CALL:
        if (!Op.Inputs[0].isConst() || Op.NumInputs == 1)
          return false;
        if (Form == Prefix::Factory) {
          // Only follow the factory's fresh allocation. Do not allow
          // a generic consumer to return the cursor or a frame alias.
          // Its arguments are checked by the worklist below.
          const auto *S = Image.findSymbolAt(Op.Inputs[0].ConstVal);
          if (!S || S->Name != "kmalloc_trace" || !S->IsFunc ||
              S->Origin != NameOrigin::Stated || S->IsBoundaryGuess ||
              S->IsSection || !Image.isCodeAddress(S->Addr) ||
              Image.functionHasBytePatch(S->Addr))
            return false;
          break;
        }
        // Both consumers return a separately allocated object, never
        // storage from the register save area. clkdev also links the
        // result into the global clock list after formatting the name.
        if ((Repeated || Form == Prefix::Clock) && Op.NumInputs == 5 &&
            Offsets.offset(Op.Inputs[4]) == V->Base) {
          const auto Target = Op.Inputs[0].ConstVal;
          if (const auto *S = Image.findSymbolAt(Target);
              S && S->IsFunc && S->Origin == NameOrigin::Stated &&
              ((Repeated && S->Name == "tomoyo_init_log") ||
               (Form == Prefix::Clock && S->Name == "vclkdev_alloc")) &&
              !Image.functionHasBytePatch(Target))
            continue;
        }
        break;
      case NdOp::LOAD:
        if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
            Op.MemoryOrdering != NdMemoryOrdering::None)
          return false;
        // The list fields themselves remain in the original frame. Only
        // the storage reached through the two pointers moves to the ABI
        // va_list. Their only permitted writes are checked separately.
        if (WalkCursor)
          if (const auto At = Offsets.offset(Op.Inputs[0]);
              At && ListField(*At))
            continue;
        if (Repeated && Op.Output.Size == 8)
          if (const auto At = Offsets.offset(Op.Inputs[0]);
              At && *At % 8 == 0 && *At < V->Base)
            continue;
        break;
      case NdOp::COPY:
        if (Op.Inputs[0] == Value)
          return false;
        break;
      case NdOp::SUBBYTES:
      case NdOp::INT_ZEXT:
      case NdOp::INT_SEXT:
      case NdOp::INT_ADD:
      case NdOp::INT_SUB:
      case NdOp::INT_MULT:
      case NdOp::INT_LEFT:
      case NdOp::INT_AND:
        break;
      default:
        return false;
      }
      Pending.append(Op.Inputs.begin(), Op.Inputs.begin() + Op.NumInputs);
    }
    return true;
  };
  llvm::SmallVector<MedDefSite, 2> MessageBases;
  bool HasExit = false;
  for (auto &B : F.Blocks) {
    if (!B.ExceptionalPreds.empty() || !B.ExceptionalSuccs.empty() ||
        (&B != &F.Blocks.front() && B.Preds.empty()))
      return;
    bool Before = &B == &Entry;
    unsigned Fields = 0;
    KernelVaList *Active = nullptr;
    for (auto &Op : B.Ops) {
      if (Op.Dead)
        continue;
      auto *Group = Next < Lists.size() ? &Lists[Next] : nullptr;
      const bool Initializer =
          Group &&
          (&Op == Group->GP || &Op == Group->Overflow || &Op == Group->Save);
      if (Initializer) {
        if (Fields == 3)
          return;
        Active = Group;
        if (++Fields == 3)
          ++Next;
        Before = false;
      }
      // Calls before initialization or after the consumer need not
      // consume the list (e.g. releasing the scanned input). Check all
      // argument uses against the one consumer below.
      if (Scoped &&
          (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)) {
        const bool InGuard = Guarded && &B == V->Init;
        if ((Active || InGuard) && (Op.DoesNotReturn || !Op.NumInputs))
          return;
        const auto Inputs = llvm::ArrayRef(Op.Inputs).take_front(Op.NumInputs);
        const bool UsesList = llvm::any_of(Inputs, [&](const MedVar &Arg) {
          return Offsets.offset(Arg) == V->Base;
        });
        if (Active) {
          if (Fields != 3)
            return;
          Active->Consumer = &Op;
          Active->Observed = UsesList;
          Consumers.try_emplace(std::pair{B.Id, int(&Op - B.Ops.data())},
                                Active);
          Fields = 0;
          Active = nullptr;
        } else if (UsesList ||
                   (InGuard && !llvm::all_of(Inputs, ExternalValue)))
          return;
      }
      if (Op.IsTailCall)
        return;
      if (Op.Opcode == NdOp::RETURN) {
        if (&Op != &B.Ops.back() || Before ||
            llvm::any_of(llvm::ArrayRef(Op.Inputs).take_front(Op.NumInputs),
                         ExposesCursor))
          return;
        HasExit = true;
      }
      // A final non-returning consumer has no following va_end. The
      // initializer and the complete spill area are still mandatory.
      if (!Scoped && !Before && Op.Opcode == NdOp::CALL && Op.DoesNotReturn &&
          &Op == &B.Ops.back() && B.Succs.empty() &&
          llvm::any_of(llvm::ArrayRef(Op.Inputs).take_front(Op.NumInputs),
                       [&](const MedVar &Arg) {
                         return Offsets.offset(Arg) == V->Base;
                       }))
        HasExit = true;
      // No part of the old save area can be read separately or have a
      // second purpose. The compiler will now provide it in its own frame.
      if (isRepStore(Op)) {
        if (!disjointRepStore(Op, Offsets, V->Base, Begin, End, Before))
          return;
        if (Repeated && &B == &Entry && Op.Inputs[2].ConstVal &&
            Op.Inputs[3].isConst() && !Op.Inputs[3].ConstVal) {
          const auto At = *Offsets.offset(Op.Inputs[1]);
          if (At < V->Base)
            ClearedLocals.push_back(At);
        }
      }
      if ((Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
        const auto At = Offsets.offset(Op.Inputs[0]);
        const auto Bytes =
            Op.Opcode == NdOp::STORE ? Op.Inputs[1].Size : Op.Output.Size;
        if (!At && !ContextAccess(Op) && !MessageSlot(Op, Bytes) &&
            !ImageAccess(Op, Bytes) &&
            !(Guarded && Bytes == 1 &&
              Op.MemoryOrdering == NdMemoryOrdering::None &&
              formattedImageByte(Op.Inputs[0], *V, Defs, Offsets, Image,
                                 MessageBases)) &&
            !((WalkCursor || Repeated || Form == Prefix::Clock ||
               Form == Prefix::Factory ||
               (Guarded && Op.Opcode == NdOp::LOAD)) &&
              Op.MemoryOrdering == NdMemoryOrdering::None &&
              ExternalValue(Op.Inputs[0])))
          return;
        if (Op.Opcode == NdOp::STORE) {
          // A different local object may be linked into an external
          // list. Never publish the cursor or its private save area.
          if (!Initializer && (!At || !ListField(*At)) &&
              (ExposesCursor(Op.Inputs[0]) || ExposesCursor(Op.Inputs[1])))
            return;
          const auto Stored = Offsets.offset(Op.Inputs[1]);
          if (Stored && ((!At && !llvm::is_contained(ClearedLocals, *Stored)) ||
                         (Repeated && ListField(*Stored))))
            return;
        }
        if (At && !Before && *At < V->Base + 24 && *At > V->Base - Bytes &&
            !Initializer &&
            !(*At == V->Base && &B == V->Init && &Op < V->GP &&
              clearsOffsetWord(Op)) &&
            !CursorAccess(Op, *At, Bytes))
          return;
        if (At && *At < End && *At > Begin - Bytes &&
            (Op.Opcode != NdOp::STORE || !Anonymous(Op.Inputs[1])))
          return;
      }
      for (unsigned K = 0; K < Op.NumInputs; ++K) {
        // The spill block may only feed address arithmetic and the
        // matched store of reg_save_area. Do not lose an escaped pointer.
        if (InArea(Op.Inputs[K]) && !(&B == &Entry && SaveView(Op)) &&
            !(Op.Opcode == NdOp::STORE &&
              (K == 0 || (Initializer && &Op == Group->Save))) &&
            Op.Opcode != NdOp::COPY && Op.Opcode != NdOp::INT_ADD &&
            Op.Opcode != NdOp::INT_SUB)
          return;
        if (Joined(Op.Inputs[K]))
          return;
        const auto N = Anonymous(Op.Inputs[K]);
        if (!N)
          continue;
        if (Before && Op.Opcode == NdOp::COPY && Op.Output == Op.Inputs[K]) {
          Seeds.push_back(&Op);
          continue;
        }
        if (!Before || Op.Opcode != NdOp::STORE || K != 1 ||
            Op.Inputs[1].Size != 8 || Spills[*N] ||
            Op.MemoryOrdering != NdMemoryOrdering::None ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
            Offsets.offset(Op.Inputs[0]) != V->Registers + int64_t(*N) * 8)
          return;
        Spills[*N] = &Op;
      }
    }
    if (Scoped && Active)
      return;
  }
  // A scoped list ends immediately after its returning consumer. The
  // enclosing function may itself be non-returning. A cold caller probes
  // this frame before interprocedural no-return propagation, so prove the
  // exits on the current graph rather than relying on a cached flag.
  if (!HasExit && !(Scoped && hasProvenNoReturnExit(F, Image.Arch, &Image)))
    return;
  if (Next != Lists.size() ||
      (WalkCursor && (!AdvanceGP || !AdvanceOverflow || !ReadSave)))
    return;
  // include/linux/fs_context.h: one bit per buffer slot in need_free.
  if (!MessageIndices.empty())
    for (auto Upper : unsignedScalarUpperBounds(F, Image, MessageIndices))
      if (!Upper || *Upper >= 8)
        return;
  for (const auto &Call : F.CallInfos) {
    auto *Consumer = Consumers.lookup({Call.BlockId, Call.OpIdx});
    for (const auto &[Index, Arg] : llvm::enumerate(Call.Args)) {
      if (Anonymous(Arg) || InArea(Arg) || Joined(Arg))
        return;
      // vsnprintf takes the whole list, not either of its private
      // cursor pointers. The caller can continue with va_arg afterwards.
      if (Form == Prefix::CursorReader && Index == 3 && Call.Args.size() == 4 &&
          !Call.IsIndirect && Offsets.offset(Arg) == V->Base &&
          Image.statedFunctionNameAt(Call.TargetAddr) == "vsnprintf" &&
          !Image.functionHasBytePatch(Call.TargetAddr))
        continue;
      if (ExposesCursor(Arg))
        return;
      if (Guarded && Call.BlockId == V->Init->Id && !Consumer &&
          !ExternalValue(Arg))
        return;
      if (Scoped) {
        if (const auto At = Offsets.offset(Arg); At && ListField(*At)) {
          if (!Consumer || *At != V->Base)
            return;
          Consumer->Observed = true;
        }
      }
    }
  }
  if (Scoped &&
      llvm::any_of(Lists, [](const KernelVaList &L) { return !L.Observed; }))
    return;
  for (size_t I = Fixed; I < Regs.size(); ++I)
    if (!Spills[I])
      return;

  // Commit only after the complete frame proof, before compaction.
  for (const auto &Site : MessageBases) {
    auto &B = F.Blocks[Site.Block - F.Blocks.data()];
    auto &Base = B.Ops[Site.Op - B.Ops.data()].Inputs[0];
    Base.Provenance = ConstantAddressProvenance::DataAddress;
  }
  const auto List = V->GP->Inputs[0];
  // DCE must keep stores. Replace the entire proved prologue now,
  // before the two C paths diverge, and retain every call's position.
  llvm::SmallPtrSet<const MedOp *, 16> Replaced(Seeds.begin(), Seeds.end());
  Replaced.insert(Spills.begin() + Fixed, Spills.end());
  llvm::SmallPtrSet<MedBlock *, 4> Touched{&Entry};
  llvm::SmallDenseMap<const MedOp *, MedVar, 4> EndAfter;
  for (const auto &L : Lists) {
    Touched.insert(L.Init);
    Replaced.insert(L.Overflow);
    Replaced.insert(L.Save);
    const auto Address = L.GP->Inputs[0];
    *L.GP = linuxVaLifetime(Intrinsic::X86LinuxVaStart, *L.GP, Address);
    if (L.Consumer)
      EndAfter.try_emplace(L.Consumer, Address);
  }
  // Each endpoint follows two removed pointer stores in its own block.
  // Compact in place once, preserving the original indices until the
  // matching call has been visited (including two starts in one block).
  llvm::SmallDenseMap<Key, MedCallInfo *, 8> Calls;
  for (auto &CI : F.CallInfos)
    Calls.try_emplace(Key{CI.BlockId, CI.OpIdx}, &CI);
  if (!MessageBases.empty()) {
    auto &Buffer = V->Consumer->Inputs[1];
    const int OpIdx = V->Consumer - V->Init->Ops.data();
    if (auto *CI = Calls.lookup({V->Init->Id, OpIdx});
        CI && !CI->Args.empty() && CI->Args.front() == Buffer)
      CI->Args.front().Provenance = ConstantAddressProvenance::DataAddress;
    Buffer.Provenance = ConstantAddressProvenance::DataAddress;
  }
  for (auto *B : Touched) {
    size_t Out = 0;
    auto &Ops = B->Ops;
    for (size_t I = 0; I < Ops.size(); ++I) {
      auto &Op = Ops[I];
      if (Replaced.contains(&Op))
        continue;
      if (auto *CI = Calls.lookup({B->Id, int(I)}))
        CI->OpIdx = int(Out);
      if (I != Out)
        Ops[Out] = std::move(Op);
      ++Out;
      if (auto End = EndAfter.find(&Op); End != EndAfter.end()) {
        Ops[Out] = linuxVaLifetime(Intrinsic::X86LinuxVaEnd, Ops[Out - 1],
                                   End->second);
        ++Out;
      }
    }
    Ops.resize(Out);
  }
  if (!Joins.empty())
    for (auto &B : F.Blocks)
      llvm::erase_if(B.Phis,
                     [&](const PhiNode &P) { return Joined(P.Output); });
  F.Params.resize(Fixed);
  // A format forwarded straight to an indirect va_list consumer can
  // have a positional placeholder instead of a bound SSA parameter.
  // With the frame proved, bind only a matching full entry marker.
  for (auto &Param : F.Params) {
    if (Param.Id >= 0)
      continue;
    for (const auto &Op : Entry.Ops) {
      if (Op.Opcode != NdOp::COPY)
        break;
      if (Op.Output.Size == Param.Size &&
          med_calling_conv_detail::isEntryLiveInCopy(Op, Param.RegOff)) {
        Param.Id = Op.Output.Id;
        break;
      }
    }
  }
  if (F.TypedParams.size() > Fixed)
    F.TypedParams.resize(Fixed);
  // A wrapper can forward a format or a level string without reading
  // it. Keep the external pointer contract on a co-selected definition
  // too, or LLVM can fold the address round trip to a stale image VA.
  if (Log && F.TypedParams.size() == Fixed)
    for (unsigned I = 0; I < Fixed; ++I) {
      auto &Type = F.TypedParams[I].Type;
      if (!Type || Type->Kind != NdTypeKind::Int ||
          Type->Size != Image.getPointerSize())
        continue;
      auto Expected = x86LinuxLoggerParameter(*Log, I, Image.getPointerSize());
      if (Expected->Kind == NdTypeKind::Ptr)
        Type = std::move(Expected);
    }
  F.IsVariadic = true;
  F.NativeIntegerVaList = true;
  if (Scoped)
    return;
  for (auto &B : F.Blocks)
    if (!B.Ops.empty() && B.Ops.back().Opcode == NdOp::RETURN)
      B.Ops.insert(B.Ops.end() - 1, linuxVaLifetime(Intrinsic::X86LinuxVaEnd,
                                                    B.Ops.back(), List));
}

} // namespace neverd
