//===- RegistrationStdioCall.cpp - PE32 formatter argument forwarding -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Bind a variadic caller to the actual UCRT arguments across ordinary frames.

#include "RegistrationABIPrivate.h"
#include "RegistrationCRTFrame.h"
#include "RegistrationFrame.h"
#include "RegistrationMemoryPermissions.h"
#include "RegistrationSEHPrivateCall.h"
#include "RegistrationSourceCall.h"

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/LowNoReturn.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/COFF/RuntimeProviders.h"
#include "neverd/loader/ReadOnlyBytes.h"

#include "llvm/ADT/ScopeExit.h"

#include <array>

namespace neverd::registration_state {
namespace {

// The ordinary frame domain owns all arithmetic and address identities.
// These three additional facts survive only exact full-word transport. In
// particular an options load has a storage identity, never file-initial bits.
struct Word {
  enum Kind { IncomingFormat, ImageContents, PrintResult } Role;
  uint32_t Address = 0;
  bool operator==(const Word &) const = default;
};

class ForwardingProof {
  const BinaryImage &Image;
  size_t &Work;
  Decoder Dec;
  FrameState Frame;
  std::map<int32_t, std::optional<Word>> Stack;
  std::array<std::optional<Word>, 8> Registers{};
  std::set<va_t> Active;
  std::optional<StdioForwarding> Print;

  static constexpr unsigned SP = x86reg::RSP / x86reg::GeneralRegStride;
  static constexpr unsigned AX = x86reg::RAX / x86reg::GeneralRegStride;
  using Temps = std::map<uint64_t, Word>;

  std::optional<Word> source(const NdVar &V, const Temps &Local) const {
    if (V.Size != 4)
      return std::nullopt;
    if (V.isReg() && V.Offset < 8 * x86reg::GeneralRegStride &&
        V.Offset % x86reg::GeneralRegStride == 0)
      return Registers[V.Offset / x86reg::GeneralRegStride];
    if (V.isTemp())
      if (auto It = Local.find(V.Offset); It != Local.end())
        return It->second;
    return std::nullopt;
  }

  void assign(const NdVar &V, std::optional<Word> Value, Temps &Local) {
    if (V.isTemp()) {
      if (Value && V.Size == 4)
        Local.insert_or_assign(V.Offset, *Value);
      else
        Local.erase(V.Offset);
    } else if (V.isReg() && V.Offset < 8 * x86reg::GeneralRegStride) {
      Registers[V.Offset / x86reg::GeneralRegStride] =
          V.Offset % x86reg::GeneralRegStride == 0 && V.Size == 4
              ? Value
              : std::nullopt;
    }
  }

  bool readPacket(const LowOp &Op, uint32_t Slot, int32_t Top) {
    if (Print || Top > -24)
      return false;
    for (int32_t At = Top; At < Top + 24; At += 4)
      if (!Stack.contains(At))
        return false;
    const auto &Lower = Stack.at(Top);
    const auto &Upper = Stack.at(Top + 4);
    const auto File = Frame.load(Top + 8, 4);
    if (!Lower || !Upper || Lower->Role != Word::ImageContents ||
        Lower->Address > UINT32_MAX - 7 ||
        *Upper != Word{Word::ImageContents, Lower->Address + 4} ||
        !File.StandardStream ||
        File != FrameValue::standardStream(*File.StandardStream) ||
        Stack.at(Top + 12) != Word{Word::IncomingFormat} ||
        Frame.load(Top + 16, 4) != FrameValue::constant(0) ||
        Frame.load(Top + 20, 4) != FrameValue::frame(8))
      return false;
    Print =
        StdioForwarding{Op.Addr, Slot, Lower->Address, *File.StandardStream};
    return true;
  }

  bool call(const LowFunc &Func, const LowBlock &Block, const LowOp &Op,
            FrameTransfer &Transfer, Temps &Local, int32_t Top) {
    if (!isX86ScalarCallOutput(Op.Output) || Top > -4 || Top < INT32_MIN + 4)
      return false;
    FrameValue Result;
    std::optional<Word> Origin;
    if (const auto Slot = checkedCRTCallSlot(Image, Op, Work, true)) {
      const auto *Imported = Image.findImportAt(*Slot);
      if (!Imported || *Slot > UINT32_MAX || Imported->IsDelayImport ||
          !coff_loader::isUCRTStdioProvider(Imported->Module) ||
          !isFileBackedPEImportSlot(Image, *Slot))
        return false;
      if (Imported->Name == "__acrt_iob_func") {
        std::optional<RegistrationStandardStream> Stream;
        if (!Stack.contains(Top) ||
            !hasBindingPreservingCRTArgument(Image, Block, Op, *Slot, Work,
                                             &Stream) ||
            !Stream ||
            Frame.load(Top, 4) != FrameValue::constant(Stream->Index))
          return false;
        Result = FrameValue::standardStream(*Stream);
      } else if (Imported->Name == "__stdio_common_vfprintf" &&
                 readPacket(Op, uint32_t(*Slot), Top)) {
        Origin = Word{Word::PrintResult};
      } else
        return false;
    } else if (const auto Address = checkedRegistrationDataAddressReturn(
                   Image, Func, Op, Work)) {
      Result = FrameValue::imageAddress(*Address);
    } else {
      const auto *Insn = checkedRegistrationDirectCall(Image, Func, Op, Work);
      if (!Insn || isUnconditionalNoReturn(*Insn))
        return false;
      if (!body(Op.Inputs[0].Offset, Top - 4))
        return false;
      Result = Frame.Registers[AX];
      Origin = Registers[AX];
    }
    // Conditional on the formatter itself returning with private storage
    // intact. This certifies the wrappers, not that provider precondition.
    Transfer.write(Op, {}, 0, true, true);
    Frame.Registers[SP] = FrameValue::frame(Top);
    Frame.Registers[AX] = Result;
    for (unsigned Reg : {AX, unsigned(x86reg::RCX / x86reg::GeneralRegStride),
                         unsigned(x86reg::RDX / x86reg::GeneralRegStride)})
      Registers[Reg].reset();
    Registers[AX] = Origin;
    LowOp Copy;
    Copy.Opcode = NdOp::COPY;
    Copy.Output = Op.Output;
    Transfer.write(Copy, Result);
    assign(Op.Output, Origin, Local);
    Stack.erase(Stack.begin(), Stack.lower_bound(Top));
    return true;
  }

  bool body(va_t Target, int32_t EntrySP) {
    if (Active.size() >= limits::ir::kMaxReturningStackProofDepth ||
        !registration_abi::isPlainRegistrationCalleeEntry(Image, Target) ||
        !Active.insert(Target).second)
      return false;
    auto Leave = llvm::scope_exit([&] { Active.erase(Target); });
    auto Func = CFGBuilder().buildIntegerFrameProof(Image, Dec, Target, "");
    if (!Func.hasCompleteLiftCoverage() || Func.Blocks.empty() ||
        !registration_abi::chargeDecodedCallee(Work, Func))
      return false;
    if (auto E = validateLowInstructionBoundaries(
            Func, LowInstructionBoundaryRequirement::Required)) {
      llvm::consumeError(std::move(E));
      return false;
    }
    const auto Saved = Frame.Registers;
    const auto SavedOrigins = Registers;
    Frame.Registers[SP] = FrameValue::frame(EntrySP);
    FrameValue PC;
    PC.MayBeFrame = PC.ReturnPC = true;
    Frame.store(EntrySP, 4, PC);
    Stack[EntrySP] = std::nullopt;
    std::map<va_t, const LowBlock *> Blocks;
    for (const auto &B : Func.Blocks)
      if (!Blocks.emplace(B.StartAddr, &B).second)
        return false;
    va_t Next = Target;
    while (const auto *Block =
               Blocks.contains(Next) ? Blocks.at(Next) : nullptr) {
      if (Block->InstructionBoundaries.empty())
        return false;
      FrameTransfer Transfer(Frame, 0);
      for (const auto &Insn : Block->InstructionBoundaries) {
        if (Next != Insn.Address || !Insn.Size ||
            !registration_abi::hasImmutableCalleeInstruction(Image, Insn,
                                                             Dec) ||
            (Insn.Control != LowInstructionControl::None &&
             Insn.Control != LowInstructionControl::Call &&
             Insn.Control != LowInstructionControl::Return))
          return false;
        Next += Insn.Size;
        Transfer.beginInstruction(Insn.Address);
        Temps Local;
        for (const auto &Op :
             llvm::ArrayRef(Block->Ops).slice(Insn.FirstOp, Insn.OpCount)) {
          if (!registration_abi::chargeCalleeWork(Work, Frame.cellCount() +
                                                            Stack.size() + 1) ||
              Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
              Op.MemoryOrdering != NdMemoryOrdering::None)
            return false;
          const auto &Pointer = Frame.Registers[SP];
          if (!Pointer.Offset || Pointer != FrameValue::frame(*Pointer.Offset))
            return false;
          const auto Top = *Pointer.Offset;
          if (Op.Opcode == NdOp::RETURN) {
            return Top == EntrySP && Frame.load(Top, 4) == PC &&
                   registration_abi::checkedNearReturnStackPop(Image,
                                                               Op.Addr) == 0 &&
                   llvm::all_of(std::array<unsigned, 4>{3, 5, 6, 7},
                                [&](unsigned Reg) {
                                  return Frame.Registers[Reg] == Saved[Reg] &&
                                         Registers[Reg] == SavedOrigins[Reg];
                                });
          }
          if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
            if (!call(Func, *Block, Op, Transfer, Local, Top))
              return false;
            continue;
          }
          auto Value = Transfer.evaluate(Op, false);
          std::optional<Word> Origin;
          const auto Mem = lowMemoryOperands(Op);
          if (Mem.Address) {
            const auto Address = Transfer.read(*Mem.Address);
            if (!Mem.Complete || Mem.AccessSize != 4 ||
                (Op.Opcode != NdOp::STORE && Op.Opcode != NdOp::LOAD))
              return false;
            if (Address.Offset &&
                Address == FrameValue::frame(*Address.Offset)) {
              const int32_t At = *Address.Offset;
              if ((At & 3) || At < Top)
                return false;
              if (Mem.StoredValue) {
                if (At >= EntrySP)
                  return false;
                Frame.store(At, 4, Transfer.read(*Mem.StoredValue));
                Stack[At] = source(*Mem.StoredValue, Local);
              } else {
                const auto It = Stack.find(At);
                if (It == Stack.end())
                  return false;
                Origin = It->second;
              }
            } else if (!Mem.StoredValue && Address.ImageAddress &&
                       Address ==
                           FrameValue::imageAddress(*Address.ImageAddress) &&
                       registration_abi::
                           hasClosedOrdinaryRegistrationMemoryAccess(
                               Image, Op, Transfer, 0, Work)) {
              Origin = Word{Word::ImageContents, *Address.ImageAddress};
              Value = {};
            } else
              return false;
          } else if (!registration_abi::hasClosedRegistrationIntegerEffect(Op))
            return false;
          else if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1)
            Origin = source(Op.Inputs[0], Local);
          Transfer.write(Op, Value);
          assign(Op.Output, Origin, Local);
          if (Op.Output == NdVar::reg(x86reg::RSP, 4) &&
              Frame.Registers[SP].Offset && *Frame.Registers[SP].Offset > Top)
            Stack.erase(Stack.begin(),
                        Stack.lower_bound(*Frame.Registers[SP].Offset));
        }
      }
      if (Block->EndAddr != Next || Block->Succs.size() != 1 ||
          !Blocks.contains(Next) || Blocks.at(Next)->Id != Block->Succs.front())
        return false;
    }
    return false;
  }

public:
  ForwardingProof(const BinaryImage &Image, size_t &Work)
      : Image(Image), Work(Work) {}

  std::optional<StdioForwarding> run(va_t Target) {
    if (!Dec.init(Image))
      return std::nullopt;
    for (unsigned I : {3, 5, 6, 7}) {
      Frame.Registers[I].MayBeFrame = true;
      Frame.Registers[I].SavedRegister = uint8_t(I + 1);
    }
    Stack[4] = Word{Word::IncomingFormat};
    if (body(Target, 0) && Registers[AX] == Word{Word::PrintResult})
      return Print;
    return std::nullopt;
  }
};
} // namespace

bool isStdioForwardingCandidate(const BinaryImage &Image,
                                const RegistrationCalleeStackContract &Stack) {
  if (Stack.Indirect || Stack.ImportVeneer || Stack.StackPopBytes ||
      Stack.RequiredImports.size() != 2)
    return false;
  bool Stream = false, Formatter = false;
  for (va_t Slot : Stack.RequiredImports) {
    const auto *Import = Image.findImportAt(Slot);
    if (!Import || Import->IsDelayImport ||
        !coff_loader::isUCRTStdioProvider(Import->Module))
      return false;
    Stream |= Import->Name == "__acrt_iob_func";
    Formatter |= Import->Name == "__stdio_common_vfprintf";
  }
  return Stream && Formatter;
}

std::optional<StdioForwarding> SEHPrivateCallProof::stdioWrapper(va_t Target,
                                                                 size_t &Work) {
  if (const auto It = StdioTargets.find(Target); It != StdioTargets.end())
    return It->second;
  if (StdioTargets.size() >= registration_abi::kMaxObjectCallbackNodes)
    return std::nullopt;
  auto Forwarding = ForwardingProof(Image, Work).run(Target);
  if (Work >= limits::kMaxRegistrationEHStateWork)
    return std::nullopt;
  return StdioTargets.emplace(Target, Forwarding).first->second;
}

std::optional<StdioInvocation>
SEHPrivateCallProof::stdioInvocation(const LowOp &Op, const FrameState &Parent,
                                     const std::set<int32_t> *Initialized,
                                     size_t &Work) {
  if (!Parent.ImportBindingsIntact || Parent.CallbackEntry ||
      !registration_abi::chargeCalleeWork(Work, 1))
    return std::nullopt;
  const auto &SP = Parent.Registers[x86reg::RSP / x86reg::GeneralRegStride];
  if (!SP.Offset || SP != FrameValue::frame(*SP.Offset) ||
      *SP.Offset > INT32_MAX - 4)
    return std::nullopt;
  const auto Format = registration_abi::readCallerFrameWord(Parent, *SP.Offset,
                                                            Initialized, Work);
  if (!Format || !Format->ImageAddress ||
      *Format != FrameValue::imageAddress(*Format->ImageAddress))
    return std::nullopt;
  auto It = StdioOccurrences.find(&Op);
  if (It == StdioOccurrences.end()) {
    const auto *Insn = checkedRegistrationDirectCall(Image, Function, Op, Work);
    if (!Insn || isUnconditionalNoReturn(*Insn))
      return std::nullopt;
    const auto Shape = stdioWrapper(Op.Inputs[0].Offset, Work);
    if (Work >= limits::kMaxRegistrationEHStateWork)
      return std::nullopt;
    It = StdioOccurrences.emplace(&Op, Shape).first;
  }
  if (!It->second)
    return std::nullopt;
  return StdioInvocation{*It->second, *Format->ImageAddress, *SP.Offset + 4};
}
} // namespace neverd::registration_state
