//===- SBFCallXRouteFacts.cpp - Conditional route transfer ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Replay private spills, allocation commits and split pointers on one
/// selected route without changing the ordinary path query.
///
//===----------------------------------------------------------------------===//

#include "SBFCallXRouteFacts.h"

#include "SBFCallXQualificationDetail.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/Support/MathExtras.h"

#include <memory>
#include <optional>

namespace neverd::sbf::callx {

RouteFacts::RouteFacts(const Graph &G, CallXProof &Proof)
    : G(G), Proof(Proof) {}

const MedInstruction *RouteFacts::instruction(size_t Slot) const {
  return G.Index.find(Slot);
}

bool RouteFacts::permitsCall(const MedInstruction &I, const MachineState &S,
                             bool Returns) const {
  return G.permitsCall(I, S, Returns);
}

// Keep opportunities for a second, fully expanded replay. In particular
// a word copy in a guest loop needs the actual length, and an indirect
// getter needs an independently resolved entry. No effects are assumed.
void RouteFacts::skip(size_t Step, const MedInstruction &I,
                      std::optional<size_t> Target, const MachineState &M) {
  if (!Target || Calls.size() >= kCallXQualificationSliceCallers ||
      !G.Index.find(*Target) || !G.Reachable[*Target] ||
      G.Sources.NoReturn.contains(*Target))
    return;
  const auto Private = [](const Value &V) {
    return V.ValueKind == Kind::StackAddress ||
           V.ValueKind == Kind::SymbolicAddress;
  };
  if (I.Op == Operation::CallX ||
      (G.Options.FreshAllocations && G.guest(I) &&
       M[1].ValueKind == Kind::Constant && M[2].ValueKind == Kind::Constant &&
       M[1].Value && llvm::isPowerOf2_64(M[2].Value)) ||
      (G.guest(I) && Private(M[1]) && Private(M[2]) &&
       M[3].ValueKind == Kind::Constant))
    Calls.push_back({Step, *Target, M.Registers});
}

size_t privateFrameSize(const Graph &G) {
  if (!G.Options.PrivateFrames ||
      versionHasFeature(G.P.Low.TheVersion, VersionFeature::ManualStackFrames))
    return 0;
  return G.P.Config.StackFrameSize;
}

// A formatter can write a literal before looking up its first argument.
// Identify the caller fields the dispatcher reads through a saved pointer
// (including the scaled index). This is a filter on the private-frame
// premise, not a summary of the write or a source of new field values.
using Fields = llvm::SmallDenseSet<uint64_t, 4>;
static void borrowedFields(const Graph &G, const MedInstruction &I,
                           const MachineState &M, llvm::ArrayRef<unsigned> Tail,
                           Fields &Read) {
  if (I.Op != Operation::CallX || Tail.empty() ||
      !G.Options.BorrowedFormatting || !G.WriterCallbacks.contains(Tail.back()))
    return;
  const auto Size = privateFrameSize(G);
  const auto Frame = memoryAddress(M[kFramePointerRegister]);
  if (!Size || !Frame || Frame->ValueKind != Kind::StackAddress ||
      Frame->Value <= kStackStart + Size || M[2].ValueKind != Kind::Constant ||
      M[3].ValueKind != Kind::Constant || !M[3].Value ||
      !G.P.ExecutableImage.findRegion(M[2].Value, M[3].Value, true))
    return;
  for (auto R : kArgumentRegisters)
    if (M[R].ValueKind == Kind::StackAddress)
      return;

  RegisterState Saved{};
  for (unsigned R = kFirstCalleeSavedRegister; R < kFramePointerRegister; ++R)
    Saved[R] = M[R];
  for (auto PC : Tail.take_front(kCallXQualificationPrefix)) {
    const auto *Next = G.Index.find(PC);
    if (!Next || Next->Call != CallKind::None || Next->Op == Operation::Exit)
      break;
    if (Next->Op == Operation::Load &&
        Next->Semantics.MemoryWidth == kDoubleWordBitWidth) {
      auto A = memoryAddress(Saved[Next->Src], Next->Offset);
      if (A && A->ValueKind == Kind::StackAddress && A->Value >= kStackStart &&
          A->Value - kStackStart + sizeof(uint64_t) <= Size)
        Read.insert(A->Value);
    }
    applyRegisterTransfer(*Next, Saved, G.P.ExecutableImage);
  }
}

bool RouteFacts::preserve(const MedInstruction &I, MachineState &M,
                          llvm::ArrayRef<unsigned> Tail) {
  auto &V = M.Scratch.Values;
  if (!G.Options.PrivateFrames || V.empty())
    return false;
  Fields ReadBack;
  borrowedFields(G, I, M, Tail, ReadBack);
  // Never freeze an output discriminant across an opaque call.
  // Stores with known destinations are replayed.
  // Do not assume privacy for a discriminator and fat-pointer payload
  // at an immediately consumed out argument. Other pointer spills still
  // require the conditional private-frame premise.
  auto Output = memoryAddress(M[kFirstArgumentRegister]);
  const auto *Read = G.Index.find(after(I));
  if (I.Call == CallKind::None || !Output ||
      Output->ValueKind != Kind::StackAddress || !Read ||
      Read->Op != Operation::Load || Read->Src < kFirstCalleeSavedRegister ||
      memoryAddress(M[Read->Src], Read->Offset) != Output)
    Output.reset();
  auto Before = V;
  V.clear();
  M.Scratch.Memory.clear();
  V.includeCells(Before, [&](const Value &Cell) {
    const bool Stack = Cell.ValueKind == Kind::StackAddress;
    constexpr auto TaggedPairBytes = 3 * sizeof(uint64_t);
    if (Stack && Output && Cell.Value + sizeof(uint64_t) > Output->Value &&
        Cell.Value < Output->Value + TaggedPairBytes)
      return false;
    if (!Stack && Cell.ValueKind != Kind::SymbolicAddress)
      return false;
    auto Word = Before.readValues(Cell).singleton();
    if (Word.ValueKind == Kind::Constant) {
      // A loaded method can be spilled for reuse at subsequent calls.
      // Its address need not have an LDDW of its own.
      // A private zero cursor can be used as a scaled index into
      // the first element of a freshly allocated inline collection.
      if (Stack &&
          ((InlineAllocation && !Word.Value) || ReadBack.contains(Cell.Value)))
        return true;
      if (G.Materialized.contains(Word.Value))
        return true;
      const auto Entry = G.target(Word);
      return Stack && Entry && G.External[*Entry];
    }
    return Stack && (Word.ValueKind == Kind::StackAddress ||
                     Word.ValueKind == Kind::SymbolicAddress);
  });
  if (!V.empty())
    Proof.PrivateEffects.push_back(I.Slot);
  return true;
}

// An out-parameter allocator can move the committed pointer to the
// success register, then fill in the size of the result triple.
bool aggregateCommit(const Graph &G, const MedInstruction &I,
                     const MachineState &M) {
  const auto *Move = G.Index.find(after(I));
  if (!Move || Move->Op != Operation::Mov ||
      Move->Form != OperandForm::DstSrc || Move->Width != kDoubleWordBitWidth ||
      Move->Src != I.Src || Move->Dst != 1)
    return false;
  const auto *Size = G.Index.find(after(*Move));
  return Size && Size->Op == Operation::Store &&
         Size->Form == OperandForm::StoreReg &&
         Size->Semantics.MemoryWidth == kDoubleWordBitWidth &&
         Size->Offset == 16 && Size->Dst != 1 && Size->Src != 1 &&
         M[Size->Dst].ValueKind == Kind::StackAddress &&
         M[Size->Src].ValueKind == Kind::Constant && M[Size->Src].Value;
}

bool RouteFacts::store(const MedInstruction &I, MachineState &M) {
  const auto K = memoryAddress(M[I.Dst], I.Offset);
  if (!K)
    return preserve(I, M, {});
  if (!G.Options.FreshAllocations || *K != Value{Kind::Constant, kHeapStart} ||
      I.Form != OperandForm::StoreReg ||
      I.Semantics.MemoryWidth != kDoubleWordBitWidth)
    return false;
  const auto *Next = G.Index.find(after(I));
  const bool Spill = Next && Next->Op == Operation::Store &&
                     Next->Form == OperandForm::StoreReg &&
                     Next->Dst == kFramePointerRegister && Next->Src == I.Src &&
                     Next->Semantics.MemoryWidth == kDoubleWordBitWidth;
  const bool Init = Next && Next->Op == Operation::Store &&
                    Next->Dst == I.Src && Next->Offset == 0;
  // Ascending bump allocators store base + size and return the
  // base unchanged. Descending allocators commit the base itself.
  const bool End =
      Next && Next->Op == Operation::Exit && Bump[I.Src] == Cursor::End;
  if (I.Src != kReturnRegister && !Spill && !Init && !End &&
      !aggregateCommit(G, I, M) &&
      (!Next || Next->Op != Operation::Mov ||
       Next->Form != OperandForm::DstSrc || Next->Dst != kReturnRegister ||
       Next->Src != I.Src || Next->Width != kDoubleWordBitWidth))
    return false;
  const auto Base = End ? kReturnRegister : I.Src;
  const auto V = M[Base];
  if (V.ValueKind == Kind::Constant &&
      (V.Value < kHeapStart + sizeof(uint64_t) ||
       V.Value >= kHeapStart + kMemoryRegionSize))
    return false;
  if (!Heap) {
    Heap = std::make_shared<SymbolicAddressSpace>();
    M.Scratch.Values.setSymbolicAddresses(Heap);
  }
  Heap->push_back(
      {kHeapStart + sizeof(uint64_t), kHeapStart + kMemoryRegionSize - 1});
  InlineAllocation |= Spill;
  if (Init)
    FirstStore = Next->Slot;
  M.Registers[Base] = {Kind::SymbolicAddress, Heap->size() - 1};
  Bump = {};
  M.Scratch.Values.invalidate(kHeapStart, sizeof(uint64_t));
  Proof.Allocations.push_back(I.Slot);
  return true;
}

/// Older result builders split a pointer across two shifted words.
/// Reassemble it only if every output bit has the same immutable origin
/// and is back in its original position. No information travels through
/// an unsupported instruction or a call boundary.
void RouteFacts::transfer(const MedInstruction &I, MachineState &M) {
  const bool Init = FirstStore == I.Slot;
  FirstStore.reset();
  if (I.Op == Operation::Store && store(I, M))
    return;
  if (I.Op == Operation::Load &&
      I.Semantics.MemoryWidth == kDoubleWordBitWidth && I.Offset == 7 &&
      M[I.Src].ValueKind == Kind::SymbolicAddress && M[I.Src].Offset == 1 &&
      Heap && M[I.Src].Value < Heap->size()) {
    const auto K = *memoryAddress(M[I.Src], I.Offset);
    auto Table = M.Scratch.Values.readValues(K).singleton();
    if (Table.ValueKind == Kind::Constant &&
        G.Materialized.contains(Table.Value))
      Payload = Tagged{I.Slot, M[I.Src], Table};
  }
  if (I.Semantics.WritesDestination) {
    if (I.Dst == kReturnRegister)
      Bump = {};
    else if (I.Width == kDoubleWordBitWidth && I.Op == Operation::Mov &&
             I.Form == OperandForm::DstSrc && I.Src == kReturnRegister)
      Bump[I.Dst] = Cursor::Base;
    else if (Bump[I.Dst] == Cursor::Base && I.Op == Operation::Add &&
             I.Width == kDoubleWordBitWidth &&
             operand(I, M.Registers).ValueKind == Kind::Constant &&
             operand(I, M.Registers).Value &&
             operand(I, M.Registers).Value < kMemoryRegionSize)
      Bump[I.Dst] = Cursor::End;
    else
      Bump[I.Dst] = Cursor::Unknown;
  }
  auto part = [&](unsigned R) -> std::optional<Fragment> {
    if (M[R].ValueKind == Kind::SymbolicAddress ||
        M[R].ValueKind == Kind::StackAddress)
      return Fragment{M[R], UINT64_MAX, 0};
    if (M[R].ValueKind == Kind::Unknown)
      return Bits[R];
    if (M[R] == Value{Kind::Constant, 0})
      return Fragment{{}, 0, 0};
    return std::nullopt;
  };
  std::optional<Fragment> Next;
  if (I.Semantics.WritesDestination && I.Width == kDoubleWordBitWidth) {
    if (I.Op == Operation::Mov && I.Form == OperandForm::DstSrc) {
      Next = part(I.Src);
    } else if ((I.Op == Operation::LSh || I.Op == Operation::RSh) &&
               I.Form == OperandForm::DstImm &&
               I.Immediate < kDoubleWordBitWidth) {
      Next = part(I.Dst);
      if (Next) {
        if (I.Op == Operation::LSh) {
          Next->Mask <<= I.Immediate;
          Next->Shift += int(I.Immediate);
        } else {
          Next->Mask >>= I.Immediate;
          Next->Shift -= int(I.Immediate);
        }
      }
    } else if (I.Op == Operation::Or && I.Form == OperandForm::DstSrc) {
      auto A = part(I.Dst);
      auto B = part(I.Src);
      if (A && B) {
        if (!A->Mask)
          Next = B;
        else if (!B->Mask)
          Next = A;
        else if (A->Source == B->Source && A->Shift == B->Shift)
          Next = Fragment{A->Source, A->Mask | B->Mask, A->Shift};
      }
    }
  }
  // The first store at the new base is disjoint from still-live
  // words of earlier allocations under the fresh object premise.
  // This says nothing about stores at arbitrary computed offsets.
  const auto Separate = [&](const StoredRegisterMemory &, const Value &Old,
                            unsigned) {
    return Init && Old.ValueKind == Kind::SymbolicAddress && Old.Offset >= 0 &&
           M[I.Dst].ValueKind == Kind::SymbolicAddress && !M[I.Dst].Offset &&
           Old.Value < M[I.Dst].Value;
  };
  applyTransfer(I, M, G.P.ExecutableImage, ScratchLoadPolicy::ProvenValues,
                Separate);
  if (!I.Semantics.WritesDestination)
    return;
  Bits[I.Dst] = Next;
  if (!Next || M[I.Dst].ValueKind != Kind::Unknown)
    return;
  if (!Next->Mask)
    M.Registers[I.Dst] = {Kind::Constant, 0};
  else if (!Next->Shift && Next->Mask == UINT64_MAX)
    M.Registers[I.Dst] = Next->Source;
}

std::optional<bool> RouteFacts::branch(const MedInstruction &I,
                                       const MachineState &M) {
  return decide(I, M);
}

} // namespace neverd::sbf::callx
