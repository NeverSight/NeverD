//===- X64HandlerArguments.cpp - Stack arguments of handlers --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/X86/X64HandlerArguments.h"

#include "X64AddressWalk.h"

#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/MsvcCxxStates.h"
#include "neverd/loader/COFF/X64UnwindFrame.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>

namespace neverd {

using namespace x64_walk;

namespace {

/// The integer argument the runtime passes a handler its function's frame in.
constexpr unsigned kFrameArgument = 1;

/// The body of one handler.
class HandlerWalk final : public AddressWalk {
public:
  /// \p EntryAbove is how far above the frame the stack pointer the function
  /// is entered with lies.
  HandlerWalk(const BinaryImage &Img, CallRegisterBodyView F,
              const IntegerArgumentLayout &Layout,
              const libc::StackProbeIndex *StackProbes, int64_t EntryAbove,
              X64HandlerArguments &Found)
      : AddressWalk(Img, F, Layout, std::nullopt, StackProbes),
        EntryAbove(EntryAbove), Found(Found) {}

private:
  /// Whether the \p Bytes at \p Address lie below the stack arguments, or are
  /// words of them, which \p Reads and \p Writes say what happens to.
  bool note(const StackValue &Address, unsigned Bytes, bool Reads,
            bool Writes) {
    int64_t Begin, End;
    if (Address.K != StackValue::Range ||
        llvm::SubOverflow(Address.Lo, EntryAbove, Begin) ||
        llvm::SubOverflow(Address.Hi, EntryAbove, End) ||
        llvm::AddOverflow(End, int64_t(std::max(Bytes, 1u)), End))
      return false;
    const int64_t First = Layout.EntryStackBase;
    if (End <= First)
      return true;
    // An address that takes several values steps over an object, which none of
    // the arguments makes with the words around it.
    if (!Address.exact() || Begin < First ||
        Begin > limits::ir::kMaxIncomingStackOffset)
      return false;
    for (int64_t Word = Begin - (Begin - First) % kPointerBytes; Word < End;
         Word += kPointerBytes) {
      if (Reads)
        Found.Read.insert(Word);
      if (Writes)
        Found.Written.insert(Word);
    }
    return true;
  }

  bool read(const LowBlock &Block, size_t I, const StackValue &Address,
            unsigned Bytes, WalkState &) override {
    const NdOp Opcode = Block.Ops[I].Opcode;
    return note(Address, Bytes, /*Reads=*/true,
                /*Writes=*/Opcode != NdOp::LOAD && Opcode != NdOp::INTRINSIC);
  }
  /// An address leads to the word it names alone, but the frame's leads to all
  /// of them.
  bool escape(const StackValue &Address, WalkState &) override {
    return Address.exact() != 0 &&
           note(Address, 1, /*Reads=*/true, /*Writes=*/true);
  }
  /// The runtime reads nothing at what a handler returns to it.
  bool returned(const StackValue &, WalkState &) override { return true; }
  /// The frame itself goes to the unwinder, and stays in its register at other
  /// calls.
  bool pass(va_t, unsigned, const StackValue &Address, WalkState &S) override {
    return Address.exact() == 0 || escape(Address, S);
  }
  bool store(const LowBlock &, const LowOp &Op, WalkState &S) override {
    const StackValue Address = stackValueOf(S.Values, Op.Inputs[0]);
    return Address.K == StackValue::Unrelated || Op.NumInputs < 2 ||
           Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
           note(Address, Op.Inputs[1].Size, /*Reads=*/false, /*Writes=*/true);
  }

  const int64_t EntryAbove;
  X64HandlerArguments &Found;
};

} // namespace

std::optional<X64HandlerArguments> x64HandlerArguments(
    const BinaryImage &Img, const ExceptionFunction &EH,
    llvm::function_ref<void(va_t,
                            llvm::function_ref<void(CallRegisterBodyView)>)>
        VisitBody,
    const libc::StackProbeIndex *StackProbes) {
  const auto Layout = homeSlotLayout(Img);
  if (!Layout)
    return std::nullopt;
  llvm::Expected<X64UnwindFrame> Frame =
      decodeX64UnwindFrame(EH, /*AllowFrameRegister=*/true);
  if (!Frame) {
    llvm::consumeError(Frame.takeError());
    return std::nullopt;
  }
  const int64_t EntryAbove = int64_t(Frame->EstablisherBytes);

  X64HandlerArguments Found;
  // The runtime itself uses \p Offset of the frame: the place of an object, or
  // of the pointer to one a caller passed by value.
  const auto RuntimeUses = [&](int64_t Offset, bool Writes) {
    const int64_t Word = Offset - EntryAbove;
    if (Word < Layout->EntryStackBase)
      return true;
    if (Word % kPointerBytes || Word > limits::ir::kMaxIncomingStackOffset)
      return false;
    Found.Read.insert(Word);
    if (Writes)
      Found.Written.insert(Word);
    return true;
  };
  std::set<va_t> Handlers;
  if (EH.SEH)
    for (const SEHScopeRecord &Scope : EH.SEH->Scopes)
      if ((Scope.Kind == SEHScopeKind::Filter ||
           Scope.Kind == SEHScopeKind::Finally) &&
          Scope.FilterOrFinallyVA)
        Handlers.insert(Scope.FilterOrFinallyVA);
  if (EH.Cxx) {
    for (const CxxTryBlock &Try : EH.Cxx->TryBlocks)
      for (const CxxCatchHandler &Catch : Try.Handlers)
        if (Catch.HandlerVA) {
          Handlers.insert(Catch.HandlerVA);
          if (Catch.CatchObjectOffset &&
              !RuntimeUses(Catch.CatchObjectOffset, /*Writes=*/true))
            return std::nullopt;
        }
    for (const CxxUnwindAction &Action : EH.Cxx->UnwindMap) {
      if (!Action.ActionVA || Action.Kind == CxxUnwindAction::ActionKind::None)
        continue;
      if (!Action.isDestructor()) {
        Handlers.insert(Action.ActionVA);
        continue;
      }
      if (!RuntimeUses(Action.ObjectOffset,
                       Action.Kind ==
                           CxxUnwindAction::ActionKind::DestructorWithObject))
        return std::nullopt;
    }
  }
  bool Followed = true;
  for (const va_t Handler : Handlers) {
    bool Seen = false;
    VisitBody(Handler, [&](CallRegisterBodyView F) {
      if (!walkable(F))
        return;
      HandlerWalk Walk(Img, F, *Layout, StackProbes, EntryAbove, Found);
      size_t Work = 0;
      Seen = walk(F,
                  argumentEntry(Layout->Registers[kFrameArgument],
                                /*ThroughHomes=*/true),
                  Work, [&](const LowBlock &Block, size_t I, WalkState &S) {
                    // A jump whose targets no one found hides the rest.
                    return (Block.Ops[I].Opcode != NdOp::INDIR_BR ||
                            !Block.Succs.empty()) &&
                           Walk.step(Block, I, S);
                  });
    });
    Followed &= Seen;
  }
  if (!Followed)
    return std::nullopt;
  return Found;
}

} // namespace neverd
