//===- AArch64UnwindRecovery.cpp - Implicit return provenance ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/analysis/AArch64UnwindRecovery.h"

#include "neverd/decode/AArch64/AArch64RegisterCopy.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/intrinsics/AArch64/AArch64PAuth.h"
#include "neverd/ir/intrinsics/AArch64/AArch64WritebackMemory.h"
#include "neverd/ir/intrinsics/IntrinsicTermination.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ExceptionFunction.h"
#include "neverd/loader/MachO/CompactUnwind.h"
#include "neverd/loader/MachO/FunctionBody.h"
#include "neverd/support/AArch64Literal.h"
#include "neverd/support/ISAEncoding.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Errc.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <array>
#include <bit>
#include <bitset>
#include <climits>
#include <deque>
#include <map>
#include <utility>

namespace neverd {
namespace {
using namespace aarch64_unwind;
using namespace dwarf_eh;
#define NEVERD_UNWIND_TEXT(Name, Text) constexpr char Name[] = Text;
#include "neverd/analysis/AArch64UnwindRecovery.def"

class RecoveryError : public llvm::ErrorInfo<RecoveryError> {
public:
  static char ID;
  AArch64RAQueryResult Result;
  RecoveryError(const char *Message, AArch64RAQueryStatus Status)
      : Result{Status, std::nullopt, Message} {}
  void log(llvm::raw_ostream &OS) const override { OS << Result.Diagnostic; }
  std::error_code convertToErrorCode() const override {
    return Result.Status == AArch64RAQueryStatus::ResourceLimit
               ? llvm::errc::result_out_of_range
               : llvm::errc::not_supported;
  }
};
char RecoveryError::ID;

llvm::Error
fail(const char *Message,
     AArch64RAQueryStatus Status = AArch64RAQueryStatus::Unsupported) {
  return llvm::make_error<RecoveryError>(Message, Status);
}

std::optional<unsigned> reg(unsigned R) {
  if (R >= AARCH64_REG_X0 && R <= AARCH64_REG_X28)
    return R - AARCH64_REG_X0;
  if (R >= AARCH64_REG_W0 && R <= AARCH64_REG_W30)
    return R - AARCH64_REG_W0;
  if (R == AARCH64_REG_FP)
    return kFP;
  if (R == AARCH64_REG_LR)
    return kLR;
  if (R == AARCH64_REG_SP || R == AARCH64_REG_WSP)
    return kSP;
  return std::nullopt;
}

// Capstone reports writes through the smallest view selected by the opcode.
std::optional<unsigned> preservedDSlot(unsigned R) {
  for (unsigned First : {AARCH64_REG_B8, AARCH64_REG_H8, AARCH64_REG_S8,
                         AARCH64_REG_D8, AARCH64_REG_Q8, AARCH64_REG_Z8})
    if (R >= First && R - First < NDArm64ePreservedDCount)
      return kFirstDSlot + R - First;
  return std::nullopt;
}

bool wide(unsigned R) {
  return R == AARCH64_REG_FP || R == AARCH64_REG_LR || R == AARCH64_REG_SP ||
         R == AARCH64_REG_XZR || (R >= AARCH64_REG_X0 && R <= AARCH64_REG_X28);
}

// Min and Max fill unknown bits with zero and one respectively. Extension
// and fixed shifts only select, replicate or discard bits. Their results
// agree for all incoming values exactly when both completions agree.
struct IndexBits {
  uint64_t Min = 0;
  uint64_t Max = UINT64_MAX;
  bool operator==(const IndexBits &) const = default;

  static IndexBits constant(uint64_t V) { return {V, V}; }

  std::optional<int64_t> offset(auto Transform) const {
    const std::optional<int64_t> Result = Transform(Min);
    if (Min != Max && Result != Transform(Max))
      return std::nullopt;
    return Result;
  }
};

struct Value {
  std::optional<int64_t> StackOffset;
  std::optional<va_t> CodeAddress;
  IndexBits Index;
  std::optional<unsigned> IncomingRegister;
  std::optional<AArch64ReturnAddressState> Return;
  bool operator==(const Value &) const = default;
};

std::optional<int64_t> add(std::optional<int64_t> Base, int64_t Delta) {
  int64_t Result;
  if (!Base || llvm::AddOverflow(*Base, Delta, Result))
    return std::nullopt;
  return Result;
}

// A signed bit index names the original signing PC bit or its complement.
// Zero denotes unknown. Two separate symbols encode frame-memory literals.
struct SigningBytes {
  static constexpr unsigned Width = kRegisterBytes * CHAR_BIT;
  static constexpr int8_t One = Width + 1, Zero = -One;
  std::array<int8_t, Width> Bits{};
  bool operator==(const SigningBytes &) const = default;

  // Frame fragments also retain the literal bits adjacent to a signing bit.
  // Registers keep their numeric facts in Value::Index.
  void addConstants(const IndexBits &Index) {
    for (unsigned I = 0; I < Width; ++I) {
      if (Bits[I])
        continue;
      const uint64_t Mask = uint64_t(1) << I;
      if (Index.Min & Mask)
        Bits[I] = One;
      else if (!(Index.Max & Mask))
        Bits[I] = Zero;
    }
  }
  void takeConstants(IndexBits &Index) {
    for (unsigned I = 0; I < Width; ++I) {
      const uint64_t Mask = uint64_t(1) << I;
      if (Bits[I] == One)
        Index.Min |= Mask;
      else if (Bits[I] == Zero)
        Index.Max &= ~Mask;
      else
        continue;
      Bits[I] = 0;
    }
  }
  std::optional<unsigned> sourceByte(unsigned Byte) const {
    const int Start = Bits[Byte * CHAR_BIT] - 1;
    if (Start < 0 || unsigned(Start) >= Width || Start % CHAR_BIT)
      return std::nullopt;
    for (unsigned J = 1; J < CHAR_BIT; ++J)
      if (Bits[Byte * CHAR_BIT + J] != Start + int(J) + 1)
        return std::nullopt;
    return unsigned(Start) / CHAR_BIT;
  }
  static constexpr SigningBytes identity() {
    SigningBytes Result;
    for (unsigned I = 0; I < Width; ++I)
      Result.Bits[I] = I + 1;
    return Result;
  }
  SigningBytes common(const SigningBytes &Other) const {
    auto Result = *this;
    for (unsigned I = 0; I < Width; ++I)
      if (Bits[I] != Other.Bits[I])
        Result.Bits[I] = 0;
    return Result;
  }
};

// Compare distances before narrowing them. End addresses could overflow.
struct FrameOverlap {
  unsigned CellLane = 0, Count = 0;

  uint64_t cellMask() const {
    return Count ? llvm::maskTrailingOnes<uint64_t>(Count * CHAR_BIT)
                       << (CellLane * CHAR_BIT)
                 : 0;
  }
};

FrameOverlap overlap(int64_t Cell, int64_t Address, unsigned Size) {
  const uint64_t Start = Cell < Address ? uint64_t(Address) - Cell : 0;
  const uint64_t Skip = Cell > Address ? uint64_t(Cell) - Address : 0;
  if (Start >= kRegisterBytes || Skip >= Size)
    return {};
  return {unsigned(Start),
          std::min(kRegisterBytes - unsigned(Start), Size - unsigned(Skip))};
}

// Different signing instructions can reach the same PC. Track the GPRs and
// frame bytes that match the live LR's signing address on every incoming path.
struct SigningModifiers {
  struct Slot {
    int64_t Offset;
    SigningBytes Contents;
    bool operator==(const Slot &) const = default;
  };

  AArch64RAKey Key = AArch64RAKey::A;
  uint32_t Registers = 0;
  llvm::SmallVector<va_t, 2> SigningPCs;
  llvm::SmallVector<Slot, 0> Slots;

  // Keep only partially known or rearranged GPRs outside the full-GPR bitset.
  llvm::SmallVector<std::pair<unsigned, SigningBytes>, 0> Fragments;

  // Frame facts may include literal bits. Only a complete identity in a
  // register or in the active stack can supply an unwind modifier.
  bool hasFacts() const {
    return Registers || !Slots.empty() || !Fragments.empty();
  }
  SigningBytes registerBytes(unsigned R) const {
    if (Registers & (uint32_t(1) << R))
      return SigningBytes::identity();
    for (const auto &[Reg, Bytes] : Fragments)
      if (Reg == R)
        return Bytes;
    return {};
  }
  void setRegister(unsigned R, SigningBytes Bytes = {}) {
    const uint32_t Mask = uint32_t(1) << R;
    Registers &= ~Mask;
    const bool Full = Bytes == SigningBytes::identity();
    const bool Partial = !Full && Bytes != SigningBytes{};
    if (Full)
      Registers |= Mask;
    if (Fragments.empty() && !Partial)
      return;
    auto It =
        llvm::lower_bound(Fragments, R, [](const auto &Item, unsigned Reg) {
          return Item.first < Reg;
        });
    if (Partial) {
      if (It == Fragments.end() || It->first != R)
        Fragments.insert(It, {R, Bytes});
      else
        It->second = Bytes;
    } else if (It != Fragments.end() && It->first == R)
      Fragments.erase(It);
  }
  void intersectRegisters(const SigningModifiers &Other) {
    if (Fragments.empty() && Other.Fragments.empty()) {
      Registers &= Other.Registers;
      return;
    }
    for (unsigned R = 0; R < kLR; ++R)
      setRegister(R, registerBytes(R).common(Other.registerBytes(R)));
  }
  // Partition physical CFA addresses into aligned words. A narrow store can
  // split a signing byte across registers; its spill still has exactly the
  // same bits, including any independently known zeroes or ones.
  static auto findSlot(auto &Cells, int64_t Base) {
    return llvm::lower_bound(Cells, Base, [](const Slot &S, int64_t Offset) {
      return S.Offset < Offset;
    });
  }
  static void visitStack(int64_t At, unsigned Width, auto Visit) {
    for (unsigned I = 0; I < Width;) {
      const auto Address = At + I;
      const unsigned Lane = uint64_t(Address) % kRegisterBytes;
      const unsigned Count = std::min(kRegisterBytes - Lane, Width - I);
      Visit(Address - Lane, Lane * CHAR_BIT, I * CHAR_BIT, Count * CHAR_BIT);
      I += Count;
    }
  }
  SigningBytes stackBytes(int64_t At, unsigned Width) const {
    SigningBytes Result;
    visitStack(At, Width,
               [&](int64_t Base, unsigned D, unsigned S, unsigned N) {
                 auto It = findSlot(Slots, Base);
                 if (It != Slots.end() && It->Offset == Base)
                   std::copy_n(It->Contents.Bits.begin() + D, N,
                               Result.Bits.begin() + S);
               });
    return Result;
  }
  void writeStack(int64_t At, unsigned Width, const SigningBytes &Value) {
    visitStack(At, Width,
               [&](int64_t Base, unsigned D, unsigned S, unsigned N) {
                 auto Input = llvm::ArrayRef(Value.Bits).slice(S, N);
                 if (llvm::all_of(Input, [](int8_t Bit) { return !Bit; }))
                   return;
                 auto It = findSlot(Slots, Base);
                 if (It == Slots.end() || It->Offset != Base)
                   It = Slots.insert(It, {Base, {}});
                 llvm::copy(Input, It->Contents.Bits.begin() + D);
               });
  }
  void discardStack(int64_t At, unsigned Width) {
    llvm::erase_if(Slots, [&](Slot &S) {
      auto Span = overlap(S.Offset, At, Width);
      std::fill_n(S.Contents.Bits.begin() + Span.CellLane * CHAR_BIT,
                  Span.Count * CHAR_BIT, 0);
      return S.Contents == SigningBytes{};
    });
  }
  void releaseStack(std::optional<int64_t> SP) {
    llvm::erase_if(Slots, [&](Slot &S) {
      if (!SP)
        return true;
      if (S.Offset >= *SP)
        return false;
      const uint64_t Released = uint64_t(*SP) - uint64_t(S.Offset);
      if (Released >= kRegisterBytes)
        return true;
      std::fill_n(S.Contents.Bits.begin(), Released * CHAR_BIT, 0);
      return S.Contents == SigningBytes{};
    });
  }
  void intersectStack(const SigningModifiers &Other) {
    llvm::erase_if(Slots, [&](Slot &S) {
      const auto It = findSlot(Other.Slots, S.Offset);
      if (It == Other.Slots.end() || It->Offset != S.Offset)
        return true;
      S.Contents = S.Contents.common(It->Contents);
      return S.Contents == SigningBytes{};
    });
  }
  std::optional<int64_t> completeSlot() const {
    for (const auto &S : Slots) {
      if (S.Contents == SigningBytes::identity())
        return S.Offset;
      for (unsigned I = 0; I < kRegisterBytes; ++I)
        if (S.Contents.Bits[I * CHAR_BIT] == 1 &&
            S.Offset + I <= -int(kRegisterBytes) &&
            stackBytes(S.Offset + I, kRegisterBytes) ==
                SigningBytes::identity())
          return S.Offset + I;
    }
    return std::nullopt;
  }
  void storeBytes(int64_t At, int64_t Lower, unsigned Width,
                  const SigningBytes &Source, AArch64FrameAccess *Access) {
    writeStack(At, Width, Source);
    if (!Access ||
        (Width == kRegisterBytes && Source == SigningBytes::identity()))
      return;
    for (unsigned I = 0; I < Width; ++I) {
      const auto Origin = Source.sourceByte(I);
      if (!Origin)
        continue;
      const auto Base = add(At, int(I) - int(*Origin));
      if (!Base || *Base < Lower || *Base > -int(kRegisterBytes) ||
          Access->CompletedSigningSlot == Base ||
          stackBytes(*Base, kRegisterBytes) != SigningBytes::identity())
        continue;
      if (Access->CompletedSigningSlot)
        Access->SecondSigningSlotDistance =
            *Base - *Access->CompletedSigningSlot;
      else
        Access->CompletedSigningSlot = *Base;
      if (Source == SigningBytes::identity())
        Access->Register = Access->ByteRegister;
    }
  }
  bool operator==(const SigningModifiers &) const = default;
};

struct State {
  std::array<Value, kFrameRegisters> Registers;
  std::map<int64_t, Value> Stack;
  std::optional<bool> PACM = false;
  SigningModifiers Modifiers;
};

template <typename T>
bool intersect(std::optional<T> &A, const std::optional<T> &B) {
  if (!A || A == B)
    return false;
  A.reset();
  return true;
}

bool intersect(Value &A, const Value &B) {
  bool Changed = intersect(A.StackOffset, B.StackOffset);
  Changed |= intersect(A.CodeAddress, B.CodeAddress);
  const IndexBits Common{A.Index.Min & B.Index.Min, A.Index.Max | B.Index.Max};
  Changed |= A.Index != Common;
  A.Index = Common;
  Changed |= intersect(A.IncomingRegister, B.IncomingRegister);
  Changed |= intersect(A.Return, B.Return);
  return Changed;
}

std::optional<va_t> liveSigningPC(const State &S) {
  const auto &LR = S.Registers[kLR].Return;
  if (LR && LR->Kind == AArch64RASigningKind::SPAndPC &&
      LR->Recipe == AArch64RARecipe::NonHintPAuthLR)
    return LR->SigningPC;
  return std::nullopt;
}

SigningBytes signingBytes(const State &S, unsigned R) {
  if (const auto PC = S.Registers[R].CodeAddress; PC && PC == liveSigningPC(S))
    return SigningBytes::identity();
  return S.Modifiers.registerBytes(R);
}

void transferSigningBits(State &After, const State &Before,
                         const neverd::aarch64::RegisterBitTransfer &T,
                         AArch64SigningBitWitness *Witness) {
  using Transfer = neverd::aarch64::RegisterBitTransfer;
  constexpr auto Literal = Transfer::Expression::Literal;
  struct Operand {
    SigningBytes Signing;
    IndexBits Index;
    int symbol(unsigned Bit) const {
      if (const int Symbol = Signing.Bits[Bit])
        return Symbol;
      const uint64_t Mask = uint64_t(1) << Bit;
      if (Index.Min & Mask)
        return Literal;
      return Index.Max & Mask ? 0 : -Literal;
    }
  };
  const auto Input = [&](aarch64_reg Source) -> Operand {
    if (const auto R = reg(Source))
      return {signingBytes(Before, *R), Before.Registers[*R].Index};
    if (Source == AARCH64_REG_XZR || Source == AARCH64_REG_WZR)
      return {{}, IndexBits::constant(0)};
    return {};
  };
  const auto First = Input(T.FirstReg), Second = Input(T.SecondReg);
  const auto Read = [&](Transfer::Source S) {
    return S.From == Transfer::First ? First.symbol(S.Index)
                                     : Second.symbol(S.Index);
  };
  SigningBytes Bytes;
  IndexBits Index = IndexBits::constant(0);
  for (unsigned I = 0; I < T.Width; ++I) {
    const auto E = T.bit(I);
    const auto V = E.evaluate(Read(E.Left), Read(E.Right));
    const uint64_t Mask = uint64_t(1) << I;
    if (V.Symbol == Literal)
      Index.Min |= Mask;
    if (V.Symbol != -Literal)
      Index.Max |= Mask;
    if (!V.Symbol || V.Symbol == Literal || V.Symbol == -Literal)
      continue;
    Bytes.Bits[I] = V.Symbol;
    if (Witness)
      (V.Witness.From == Transfer::First ? Witness->First : Witness->Second) |=
          Mask;
  }
  const auto Dest = *reg(T.Destination);
  After.Registers[Dest].Index = Index;
  if (Dest < kLR) {
    After.Modifiers.setRegister(Dest, Bytes);
    if (Witness)
      Witness->Full = Bytes == SigningBytes::identity();
  }
}

SigningModifiers signingModifiers(const State &S) {
  auto Result = S.Modifiers;
  if (const auto PC = liveSigningPC(S)) {
    Result.Key = S.Registers[kLR].Return->Key;
    for (unsigned R = 0; R < kLR; ++R)
      if (S.Registers[R].CodeAddress == PC)
        Result.setRegister(R, SigningBytes::identity());
    if (auto SP = S.Registers[kSP].StackOffset)
      for (auto It = S.Stack.lower_bound(*SP);
           It != S.Stack.end() && It->first <= -int(kRegisterBytes); ++It)
        if (It->second.CodeAddress == PC)
          Result.writeStack(It->first, kRegisterBytes,
                            SigningBytes::identity());
    if (Result.hasFacts())
      Result.SigningPCs.assign(1, *PC);
  }
  return Result;
}

bool merge(State &A, const State &B) {
  bool Changed = intersect(A.PACM, B.PACM);
  if (A.Modifiers.hasFacts() || B.Modifiers.hasFacts() ||
      A.Registers[kLR].Return != B.Registers[kLR].Return) {
    auto Common = signingModifiers(A);
    const auto Other = signingModifiers(B);
    if (Common.Key != Other.Key)
      Common = {};
    else
      Common.intersectRegisters(Other);
    Common.intersectStack(Other);
    if (Common.hasFacts()) {
      for (va_t PC : Other.SigningPCs) {
        auto It = llvm::lower_bound(Common.SigningPCs, PC);
        if (It == Common.SigningPCs.end() || *It != PC)
          Common.SigningPCs.insert(It, PC);
      }
    } else {
      Common = {};
    }
    Changed |= Common != A.Modifiers;
    A.Modifiers = std::move(Common);
  }
  for (unsigned R = 0; R < kFrameRegisters; ++R)
    Changed |= intersect(A.Registers[R], B.Registers[R]);
  for (auto I = A.Stack.begin(); I != A.Stack.end();) {
    const auto Other = B.Stack.find(I->first);
    if (Other != B.Stack.end()) {
      Changed |= intersect(I->second, Other->second);
      if (I->second != Value{}) {
        ++I;
        continue;
      }
    }
    I = A.Stack.erase(I);
    Changed = true;
  }
  return Changed;
}

struct FrameRow {
  uint32_t OutgoingArgsSize = 0;
  std::optional<unsigned> CFARegister;
  int64_t CFAOffset = 0;
  std::array<AArch64UnwindRegister, kFrameRegisters> Registers;
  std::bitset<NDArm64ePreservedDCount> DeclaredD;
  bool operator==(const FrameRow &) const = default;
};

llvm::Expected<std::map<uint64_t, FrameRow>> frameRows(const DwarfCIE &CIE,
                                                       const DwarfFDE &FDE,
                                                       size_t Limit,
                                                       bool HasLandingPads) {
  FrameRow Row, Initial;
  std::vector<FrameRow> Remembered;
  std::map<uint64_t, FrameRow> Rows;
  for (const auto *Program : {&CIE.InitialInstructions, &FDE.Instructions}) {
    for (const auto &I : *Program) {
      switch (I.Kind) {
      case CFIOpKind::DefCFA:
      case CFIOpKind::DefCFARegister:
        if (I.Register != kSP && I.Register != kFP)
          return fail(kCFI);
        if (!Row.CFARegister && I.Kind == CFIOpKind::DefCFARegister)
          return fail(kCFI);
        Row.CFARegister = I.Register;
        if (I.Kind == CFIOpKind::DefCFA)
          Row.CFAOffset = I.Offset;
        break;
      case CFIOpKind::DefCFAOffset:
        if (!Row.CFARegister)
          return fail(kCFI);
        Row.CFAOffset = I.Offset;
        break;
      case CFIOpKind::Offset:
      case CFIOpKind::Restore:
      case CFIOpKind::SameValue:
      case CFIOpKind::Undefined: {
        auto R = I.Register;
        if (R >= kRegisters) {
          constexpr unsigned First = kDwarfV0 + NDArm64eFirstPreservedD;
          if (R < First || R - First >= NDArm64ePreservedDCount)
            break;
          const unsigned D = R - First;
          Row.DeclaredD[D] =
              I.Kind != CFIOpKind::Restore || Initial.DeclaredD[D];
          R = kFirstDSlot + D;
        }
        if (I.Kind == CFIOpKind::Offset)
          Row.Registers[R] = {AArch64UnwindRegister::AtCFA, I.Offset};
        else if (I.Kind == CFIOpKind::Restore)
          Row.Registers[R] = Initial.Registers[R];
        else
          Row.Registers[R] = {I.Kind == CFIOpKind::SameValue
                                  ? AArch64UnwindRegister::SameValue
                                  : AArch64UnwindRegister::Undefined,
                              0};
        break;
      }
      case CFIOpKind::RememberState:
        if (Remembered.size() >= Limit)
          return fail(kBudget, AArch64RAQueryStatus::ResourceLimit);
        Remembered.push_back(Row);
        break;
      case CFIOpKind::RestoreState:
        if (Remembered.empty())
          return fail(kCFI);
        Row = Remembered.back();
        Remembered.pop_back();
        break;
      case CFIOpKind::Nop:
      case CFIOpKind::AdvanceLoc:
      case CFIOpKind::SetLoc:
        break;
      case CFIOpKind::GnuArgsSize:
        if (HasLandingPads) {
          if (!std::in_range<uint32_t>(I.Offset))
            return fail(kCFI);
          Row.OutgoingArgsSize = uint32_t(I.Offset);
        }
        break;
      default:
        return fail(kCFI);
      }
      if (Program == &FDE.Instructions)
        Rows[I.CodeOffset] = Row;
    }
    if (Program == &CIE.InitialInstructions) {
      Initial = Row;
      Rows[0] = Row;
    }
  }
  return Rows;
}

// Signatures are recipes on the incoming LR. AUT proves an unsigned result
// only when both its modifiers match the recorded signing operation.
void updateSignature(State &S, const State &Before, AArch64RAKey Key,
                     bool Authenticate, std::optional<AArch64RARecipe> Recipe,
                     std::optional<va_t> ModifierPC) {
  auto &LR = S.Registers[kLR];
  S.Modifiers = {};
  LR = {};
  const auto &Prior = Before.Registers[kLR].Return;
  if (!Prior || Before.Registers[kSP].StackOffset != 0 ||
      (Recipe && !ModifierPC))
    return;
  AArch64ReturnAddressState Signed;
  Signed.Key = Key;
  Signed.Kind =
      Recipe ? AArch64RASigningKind::SPAndPC : AArch64RASigningKind::SP;
  if (Recipe) {
    Signed.Recipe = *Recipe;
    Signed.SigningPC = ModifierPC;
  }
  if (Authenticate && *Prior == Signed)
    LR.Return = AArch64ReturnAddressState{};
  else if (!Authenticate && Prior->Kind == AArch64RASigningKind::Unsigned)
    LR.Return = Signed;
}

bool pointerOperation(State &S, const State &Before, uint32_t Word, va_t PC) {
  // Use the lifter's complete encodings, including hints presented as NOPs.
  enum class Operand { X15, X16, X17, X30, Zero, SP, PC, PCRel, Rn };
  const auto UpdateHint = [&](Intrinsic Id, Operand Pointer, Operand Modifier) {
    const unsigned Dest = Pointer == Operand::X30 ? kLR : kHintDestination;
    S.Registers[Dest] = {};
    if (Dest == kLR)
      S.Modifiers = {};
    else
      S.Modifiers.setRegister(Dest);
    if (Dest != kLR || Modifier != Operand::SP || !Before.PACM)
      return;
    const auto Op = *aarch64PAuthOperation(Id);
    const auto Key =
        Op.Key == kAArch64PAuthKeyIB ? AArch64RAKey::B : AArch64RAKey::A;
    const auto Recipe =
        *Before.PACM ? std::optional(AArch64RARecipe::HintPACM) : std::nullopt;
    const auto ModPC = Op.Authenticate
                           ? Before.Registers[kPACMAuthModifier].CodeAddress
                           : std::optional(PC);
    updateSignature(S, Before, Key, Op.Authenticate, Recipe, ModPC);
  };
  switch (Word) {
#define NEVERD_A64_PAUTH_HINT(Insn, Encoding, Id, Pointer, Mod)                \
  case Encoding:                                                               \
    UpdateHint(Intrinsic::Id, Operand::Pointer, Operand::Mod);                 \
    return true;
#define NEVERD_A64_PAUTH_STRIP_HINT(Insn, Encoding, Id, Pointer)               \
  case Encoding:                                                               \
    S.Modifiers = {};                                                          \
    S.Registers[kLR] = {};                                                     \
    return true;
#include "neverd/ir/intrinsics/AArch64/AArch64PAuth.def"
  default:
    break;
  }
  const auto UpdateExplicit = [&](Intrinsic Id, Operand Pointer, Operand Mod2) {
    if (Pointer != Operand::X30) {
      S.Modifiers.setRegister(kHintDestination);
      S.Registers[kHintDestination] = {};
      return;
    }
    const auto Op = *aarch64PAuthLROperation(Id);
    const auto Key =
        Op.Key == kAArch64PAuthKeyIB ? AArch64RAKey::B : AArch64RAKey::A;
    std::optional<va_t> Address;
    if (Mod2 == Operand::PC)
      Address = PC;
    else if (Mod2 == Operand::PCRel) {
      const auto Distance =
          ((Word >> kAArch64PAuthLRImmShift) & kAArch64PAuthLRImmMask) *
          kAArch64PAuthLRScale;
      if (Distance <= PC)
        Address = PC - Distance;
    } else if (Mod2 == Operand::Rn) {
      const auto R = (Word >> kAArch64PAuthLRImmShift) & kAArch64PAuthLRRegMask;
      Address =
          R == kSP ? std::optional<va_t>(0) : Before.Registers[R].CodeAddress;
    }
    updateSignature(S, Before, Key, Op.Authenticate,
                    AArch64RARecipe::NonHintPAuthLR, Address);
    if (Op.Authenticate && Mod2 == Operand::Rn && Before.Modifiers.Key == Key &&
        Before.Registers[kSP].StackOffset == 0) {
      const auto R = (Word >> kAArch64PAuthLRImmShift) & kAArch64PAuthLRRegMask;
      if (Before.Modifiers.Registers & (uint32_t(1) << R))
        S.Registers[kLR].Return = AArch64ReturnAddressState{};
    }
  };
#define NEVERD_A64_PAUTH_LR_INSTRUCTION(Mask, Encoding, Id, Pointer, Mod,      \
                                        Mod2)                                  \
  if ((Word & Mask) == Encoding) {                                             \
    UpdateExplicit(Intrinsic::Id, Operand::Pointer, Operand::Mod2);            \
    return true;                                                               \
  }
#include "neverd/ir/intrinsics/AArch64/AArch64PAuthLR.def"
  return false;
}

// Stack cells describe declared frame saves. Foreign stores cannot establish a
// saved return. Runtime authentication still checks actual memory against the
// resolved recipe, just as the source CFI requires uncorrupted register saves.
void memory(State &S, const State &Before, const DecodedInsn &I,
            llvm::SmallVectorImpl<AArch64FrameAccess> *Accesses) {
  const auto &D = I.Raw->detail->aarch64;
  const auto Word = readLE<uint32_t>(I.Raw->bytes);
  const auto AddressOp = aarch64AddressMemoryInstruction(Word);
  const auto WritebackOp = aarch64WritebackMemoryInstruction(Word);
  const auto [Bytes, Load] = [&]() -> std::pair<unsigned, bool> {
    if (AddressOp)
      return {AddressOp->accessBytes(), AddressOp->isLoad()};
    if (WritebackOp)
      return {WritebackOp->accessBytes(), WritebackOp->isLoad()};
    switch (I.Id) {
#define NEVERD_A64_ACQUIRE_RELEASE(Insn, IsLoad, Size)                         \
  case AARCH64_INS_##Insn:                                                     \
    return {Size                      ? Size                                   \
            : wide(D.operands[0].reg) ? sizeof(uint64_t)                       \
                                      : sizeof(uint32_t),                      \
            IsLoad};
#include "neverd/decode/AArch64/AArch64AcquireRelease.def"
    default:
      return {};
    }
  }();
  const bool Store = Bytes && !Load;
  if (WritebackOp && WritebackOp->isStructure() && Load) {
    // Some decoders expose a whole tuple as one written register. Apply the
    // architecture's register list, including wrapped lists and lane inserts.
    const auto Op = WritebackOp->structure();
    for (unsigned I = 0; I < Op.vectors(); ++I) {
      const auto V = (Op.destination() + I) & kAddressMemoryRegisterMask;
      const auto D = preservedDSlot(AARCH64_REG_Q0 + V);
      if (!D)
        continue;
      const bool Upper = Op.Lane * Op.ElementBytes >= kRegisterBytes;
      S.Registers[*D] = Op.laneLoad() && Upper ? Before.Registers[*D] : Value{};
      const unsigned H = *D + NDArm64ePreservedDCount;
      S.Registers[H] = Op.laneLoad() && !Upper ? Before.Registers[H] : Value{};
    }
  }
  const auto UnknownStore = [&](std::optional<int64_t> Address,
                                bool FrameBase) {
    if (Accesses)
      Accesses->push_back({true, Address, 0, std::nullopt});
    S.Modifiers.Slots.clear();
    if (FrameBase)
      S.Stack.clear();
    else
      for (auto &[Offset, Cell] : S.Stack) {
        Cell.CodeAddress.reset();
        Cell.Index = {};
      }
  };
  if (Bytes && Bytes < kRegisterBytes && liveSigningPC(S))
    S.Modifiers = signingModifiers(S);
  const auto DiscardOverlapping = [&](int64_t Address, unsigned Size) {
    // Partial signing cells are evidence only for subsequent repairs. The
    // unwinder can expose a slot only when every byte matches the live signer.
    S.Modifiers.discardStack(Address, Size);
    for (auto It = S.Stack.begin(); It != S.Stack.end();) {
      const uint64_t Mask = overlap(It->first, Address, Size).cellMask();
      if (!Mask) {
        ++It;
        continue;
      }
      // Keep undisturbed numeric bits in Darwin's little-endian stack cells.
      if (It->second.Index != IndexBits{}) {
        const IndexBits Remaining{It->second.Index.Min & ~Mask,
                                  It->second.Index.Max | Mask};
        if (Remaining != IndexBits{}) {
          It->second = Value{.Index = Remaining};
          ++It;
          continue;
        }
      }
      It = S.Stack.erase(It);
    }
  };
  const auto Ops = llvm::ArrayRef(D.operands, D.op_count);
  for (const auto &[Index, Op] : llvm::enumerate(Ops)) {
    if (Op.type != AARCH64_OP_MEM)
      continue;
    const auto Base = reg(Op.mem.base);
    const bool Writes = Store || (Op.access & CS_AC_WRITE);
    if (!Base) {
      if (Writes)
        UnknownStore(std::nullopt, false);
      continue;
    }
    std::optional<int64_t> Address;
    const auto BaseOffset = Before.Registers[*Base].StackOffset;
    if (BaseOffset && AddressOp && AddressOp->hasRegisterIndex()) {
      const auto IndexReg = AddressOp->index();
      const auto Index = IndexReg == kAddressMemoryRegisterMask
                             ? IndexBits::constant(0)
                             : Before.Registers[IndexReg].Index;
      if (auto Delta = Index.offset([&](uint64_t Bits) {
            return int64_t(AddressOp->addressOffset(Bits));
          }))
        Address = add(BaseOffset, *Delta);
    } else if (Op.mem.index == AARCH64_REG_INVALID) {
      Address = add(BaseOffset, D.post_index ? 0 : Op.mem.disp);
    }
    if (!I.Raw->detail->writeback && WritebackOp && WritebackOp->isStructure())
      S.Registers[*Base] = Before.Registers[*Base];
    if (I.Raw->detail->writeback) {
      S.Registers[*Base] = {};
      if (D.post_index && Index + 1 < Ops.size()) {
        if (Ops[Index + 1].type == AARCH64_OP_IMM)
          S.Registers[*Base].StackOffset =
              add(Before.Registers[*Base].StackOffset, Ops[Index + 1].imm);
      } else if (Op.mem.index == AARCH64_REG_INVALID) {
        S.Registers[*Base].StackOffset =
            add(Before.Registers[*Base].StackOffset, Op.mem.disp);
      }
    }
    if (!Address || (!Load && !Store)) {
      if (Writes)
        UnknownStore(Address, Before.Registers[*Base].StackOffset.has_value());
      continue;
    }
    // Structure accesses interleave elements or update individual lanes.
    // They cannot be treated as flat D/Q saves at successive offsets.
    if (WritebackOp && WritebackOp->isStructure()) {
      if (Store) {
        const auto Size = WritebackOp->totalAccessBytes();
        DiscardOverlapping(*Address, Size);
        if (Accesses)
          Accesses->push_back({true, Address, Size, std::nullopt});
      }
      continue;
    }
    if (llvm::any_of(Ops.take_front(Index),
                     [](const auto &O) { return O.type != AARCH64_OP_REG; })) {
      if (Store)
        UnknownStore(Address, true);
      continue;
    }
    for (size_t N = 0; N < Index; ++N) {
      const unsigned Reg = Ops[N].reg;
      const auto Slot = add(Address, N * Bytes);
      if (!Slot) {
        if (Store)
          UnknownStore(std::nullopt, true);
        continue;
      }
      if (Store)
        DiscardOverlapping(*Slot, Bytes);
      const auto SP = Before.Registers[kSP].StackOffset;
      // A pre-indexed allocation makes its new slot live at this instruction.
      const auto Lower = Store && I.Raw->detail->writeback && *Base == kSP
                             ? S.Registers[kSP].StackOffset
                             : SP;
      const bool Active =
          Lower && *Slot >= *Lower && *Slot <= -int(kRegisterBytes);
      const auto Physical = reg(Reg);
      const bool ActiveTransfer =
          Lower && *Slot >= *Lower && *Slot <= -int(Bytes);
      const auto Operand =
          ActiveTransfer && Bytes <= kRegisterBytes ? Physical : std::nullopt;
      const auto WholeRegister =
          wide(Reg) && Bytes == kRegisterBytes ? Operand : std::nullopt;
      AArch64FrameAccess *Access = nullptr;
      if (Accesses && (Store || Operand))
        Access = &Accesses->emplace_back(
            AArch64FrameAccess{Store, Slot, Bytes, WholeRegister, Operand});
      const auto Transfer = [&](unsigned R, int64_t Offset) {
        if (Store) {
          auto Cell = Before.Registers[R];
          if (!Active) {
            Cell.CodeAddress.reset();
            Cell.Index = {};
          }
          if (Cell != Value{})
            S.Stack[Offset] = Cell;
        } else {
          const auto It = Before.Stack.find(Offset);
          if (It != Before.Stack.end())
            S.Registers[R] = It->second;
        }
      };
      if (const auto R = reg(Reg); R && wide(Reg) && Bytes == kRegisterBytes) {
        Transfer(*R, *Slot);
      } else if (const auto D = preservedDSlot(Reg);
                 D && Bytes >= kRegisterBytes) {
        Transfer(*D, *Slot);
        if (Bytes == 2 * kRegisterBytes)
          if (const auto High = add(Slot, kRegisterBytes))
            Transfer(*D + NDArm64ePreservedDCount, *High);
      }
      if (!ActiveTransfer ||
          (!Before.Modifiers.hasFacts() && !liveSigningPC(Before)))
        continue;
      if (Store && (Reg == AARCH64_REG_XZR || Reg == AARCH64_REG_WZR)) {
        SigningBytes Zero;
        Zero.Bits.fill(SigningBytes::Zero);
        S.Modifiers.writeStack(*Slot, Bytes, Zero);
      }
      if (Operand && *Operand < kLR) {
        if (Store) {
          auto Source = signingBytes(Before, *Operand);
          Source.addConstants(Before.Registers[*Operand].Index);
          S.Modifiers.storeBytes(*Slot, *Lower, Bytes, Source, Access);
        } else {
          auto Loaded = Before.Modifiers.stackBytes(*Slot, Bytes);
          const unsigned ResultBits =
              (wide(Reg) ? kRegisterBytes : sizeof(uint32_t)) * CHAR_BIT;
          const bool Signed =
              AddressOp ? AddressOp->operation().Signed
                        : WritebackOp && WritebackOp->operation().Signed;
          if (Access && Signed)
            Access->SignExtendedBytes = ResultBits / CHAR_BIT;
          const auto Fill =
              Signed ? Loaded.Bits[Bytes * CHAR_BIT - 1] : SigningBytes::Zero;
          std::fill(Loaded.Bits.begin() + Bytes * CHAR_BIT,
                    Loaded.Bits.begin() + ResultBits, Fill);
          std::fill(Loaded.Bits.begin() + ResultBits, Loaded.Bits.end(),
                    SigningBytes::Zero);
          Loaded.takeConstants(S.Registers[*Operand].Index);
          S.Modifiers.setRegister(*Operand, Loaded);
        }
      }
    }
  }
}

void discardInactiveStack(State &S) {
  if (const auto SP = S.Registers[kSP].StackOffset)
    S.Stack.erase(S.Stack.begin(), S.Stack.lower_bound(*SP));
  else
    S.Stack.clear();
}

void clobberCallState(State &S) {
  S.Modifiers = {};
  for (unsigned R = 0; R < kVolatileEnd; ++R)
    S.Registers[R] = {};
  S.Registers[kLR] = {};
  for (unsigned R = kFirstHighSlot; R < kFrameRegisters; ++R)
    S.Registers[R] = {};
  S.PACM = false;
  // A callee owns the stack below its incoming SP, including its red zone.
  discardInactiveStack(S);
}

std::optional<int64_t> operandOffset(const cs_aarch64_op &Op, uint64_t Bits) {
  if (Op.type == AARCH64_OP_REG) {
    switch (Op.ext) {
    case AARCH64_EXT_INVALID:
      break;
#define NEVERD_A64_EXTEND(Name, Bytes, Signed, Spelling)                       \
  case AARCH64_EXT_##Name:                                                     \
    Bits = Signed ? uint64_t(llvm::SignExtend64(Bits, Bytes * CHAR_BIT))       \
                  : Bits & llvm::maskTrailingOnes<uint64_t>(Bytes * CHAR_BIT); \
    break;
#include "neverd/decode/AArch64/AArch64RegisterExtend.def"
    default:
      return std::nullopt;
    }
  }
  switch (Op.shift.type) {
  case AARCH64_SFT_INVALID:
    return int64_t(Bits);
  case AARCH64_SFT_LSL:
    return int64_t(Bits << Op.shift.value);
  case AARCH64_SFT_LSR:
    return int64_t(Bits >> Op.shift.value);
  case AARCH64_SFT_ASR:
    return int64_t(Bits) >> Op.shift.value;
  default:
    return std::nullopt;
  }
}

std::optional<int64_t> addressDelta(const cs_aarch64_op &Op,
                                    const State &Before) {
  if (Op.type == AARCH64_OP_IMM)
    return operandOffset(Op, Op.imm);
  if (Op.type == AARCH64_OP_REG)
    if (const auto R = reg(Op.reg))
      return Before.Registers[*R].Index.offset(
          [&](uint64_t Bits) { return operandOffset(Op, Bits); });
  return std::nullopt;
}

void adjustAddress(Value &Dest, const Value &Base, const cs_aarch64_op &Index,
                   const State &Before, bool Subtract) {
  if (!Base.StackOffset && !Base.CodeAddress)
    return;
  const auto Delta = addressDelta(Index, Before);
  if (!Delta)
    return;
  if (Base.StackOffset) {
    int64_t Offset;
    const bool Overflow =
        Subtract ? llvm::SubOverflow(*Base.StackOffset, *Delta, Offset)
                 : llvm::AddOverflow(*Base.StackOffset, *Delta, Offset);
    if (!Overflow)
      Dest.StackOffset = Offset;
  }
  if (Base.CodeAddress) {
    const uint64_t Magnitude = llvm::AbsoluteValue(*Delta);
    const bool Backward = Subtract != (*Delta < 0);
    if (Backward ? *Base.CodeAddress >= Magnitude
                 : Magnitude <= UINT64_MAX - *Base.CodeAddress)
      Dest.CodeAddress = Backward ? *Base.CodeAddress - Magnitude
                                  : *Base.CodeAddress + Magnitude;
  }
}

bool transfer(State &S, const State &Before, Decoder &Decode,
              const DecodedInsn &I, const BinaryImage &Image,
              llvm::SmallVectorImpl<AArch64FrameAccess> *Accesses,
              AArch64SigningBitWitness *Witness) {
  const auto &D = I.Raw->detail->aarch64;
  const auto Ops = llvm::ArrayRef(D.operands, D.op_count);
  cs_regs Reads, Writes;
  uint8_t NumReads = 0, NumWrites = 0;
  if (cs_regs_access(Decode.getHandle(), I.Raw, Reads, &NumReads, Writes,
                     &NumWrites) != CS_ERR_OK)
    return false;
  for (const auto R : llvm::ArrayRef(Writes, NumWrites)) {
    if (const auto Number = reg(R)) {
      S.Registers[*Number] = {};
      if (*Number == kLR)
        S.Modifiers = {};
      else
        S.Modifiers.setRegister(*Number);
    } else if (const auto D = preservedDSlot(R)) {
      S.Registers[*D] = {};
      S.Registers[*D + NDArm64ePreservedDCount] = {};
    }
  }
  // INS replaces one element. Capstone names the entire destination Q
  // register in its write set even when the other 64-bit half survives.
  if (I.Id == AARCH64_INS_INS && !Ops.empty()) {
    const auto &Dest = Ops.front();
    if (Dest.type == AARCH64_OP_REG && Dest.vector_index >= 0)
      if (const auto D = preservedDSlot(Dest.reg)) {
        const unsigned Bits = Dest.vas;
        if (Bits >= AARCH64LAYOUT_VL_B && Bits <= AARCH64LAYOUT_VL_D &&
            llvm::isPowerOf2_32(Bits)) {
          const unsigned Offset = unsigned(Dest.vector_index) * Bits;
          if (Offset < kAddressMemoryVectorBytes * CHAR_BIT) {
            const unsigned Other = Offset < kRegisterBytes * CHAR_BIT
                                       ? *D + NDArm64ePreservedDCount
                                       : *D;
            S.Registers[Other] = Before.Registers[Other];
          }
        }
      }
  }
  S.PACM = false;
  const uint32_t Word = readLE<uint32_t>(I.Raw->bytes);
  if (Word == kAArch64PACMEncoding) {
    S.PACM = true;
    return true;
  }
  if (pointerOperation(S, Before, Word, I.Addr))
    return true;
  if ((I.Id == AARCH64_INS_ADR || I.Id == AARCH64_INS_ADRP) &&
      Ops.size() == 2 && Ops[0].type == AARCH64_OP_REG &&
      Ops[1].type == AARCH64_OP_IMM)
    if (const auto R = reg(Ops[0].reg))
      S.Registers[*R].CodeAddress = static_cast<va_t>(Ops[1].imm);
  // The loader proves an immutable ordinary rebase. A mutable or unbound
  // cell cannot establish the second modifier of a register authentication.
  if (neverd::aarch64::isPointerLiteralLoad(Word))
    if (const auto R = reg(Ops.front().reg))
      S.Registers[*R].CodeAddress =
          machORebasedLiteralAddress(Image, Word, I.Addr);
  if (const auto Copy = neverd::aarch64::fullWidthRegisterTransfer(I)) {
    const auto Dest = *reg(Copy->Destination), First = *reg(Copy->First),
               Second = *reg(Copy->Second);
    S.Registers[Dest] = Before.Registers[First];
    if (First != Second)
      intersect(S.Registers[Dest], Before.Registers[Second]);
    if (Dest == kLR && First == kLR && Second == kLR)
      S.Modifiers = Before.Modifiers;
    if (Dest < kLR)
      S.Modifiers.setRegister(
          Dest,
          signingBytes(Before, First).common(signingBytes(Before, Second)));
  } else if (const auto T = neverd::aarch64::registerBitTransfer(I)) {
    transferSigningBits(S, Before, *T, Witness);
  }
  const bool Subtract = I.Id == AARCH64_INS_SUB || I.Id == AARCH64_INS_SUBS;
  if ((Subtract || I.Id == AARCH64_INS_ADD || I.Id == AARCH64_INS_ADDS) &&
      Ops.size() == 3 && Ops[0].type == AARCH64_OP_REG &&
      Ops[1].type == AARCH64_OP_REG && wide(Ops[0].reg) && wide(Ops[1].reg)) {
    const auto Dest = reg(Ops[0].reg), Src = reg(Ops[1].reg);
    if (Dest && Src)
      adjustAddress(S.Registers[*Dest], Before.Registers[*Src], Ops[2], Before,
                    Subtract);
  }
  memory(S, Before, I, Accesses);
  if (S.Modifiers.SigningPCs.empty() && S.Modifiers.hasFacts())
    if (const auto PC = liveSigningPC(S)) {
      S.Modifiers.Key = S.Registers[kLR].Return->Key;
      S.Modifiers.SigningPCs.push_back(*PC);
    }
  if (S.Registers[kSP].StackOffset != Before.Registers[kSP].StackOffset) {
    const auto SP = S.Registers[kSP].StackOffset;
    S.Modifiers.releaseStack(SP);
    // A released cell cannot re-establish a signing address on reallocation.
    const auto End = SP ? S.Stack.lower_bound(*SP) : S.Stack.end();
    for (auto It = S.Stack.begin(); It != End; ++It) {
      It->second.CodeAddress.reset();
      It->second.Index = {};
    }
  }
  if (cs_insn_group(Decode.getHandle(), I.Raw, CS_GRP_CALL))
    clobberCallState(S);
  return true;
}

// Compact unwind describes a completed prologue. Synchronous DWARF can also
// leave that row in effect while the frame is being built or torn down.
// Use its register columns when the declared CFA is the incoming SP. Otherwise
// reconstruct an interrupt row from carriers that agree on every path.
FrameRow instructionFrameRow(const State &S, const FrameRow *Declared,
                             const CompactUnwindEntry *Compact) {
  const bool UseCFI =
      Declared && add(S.Registers[*Declared->CFARegister].StackOffset,
                      Declared->CFAOffset) == 0;
  FrameRow Row = UseCFI ? *Declared : FrameRow{};
  const auto SP = S.Registers[kSP].StackOffset;
  if (!UseCFI) {
    for (unsigned Base : {kSP, kFP}) {
      const auto Offset = S.Registers[Base].StackOffset;
      if (Offset && *Offset != INT64_MIN) {
        Row.CFARegister = Base;
        Row.CFAOffset = -*Offset;
        break;
      }
    }
  }
  for (unsigned R = UseCFI ? kFirstDSlot : 0; R < kFrameRegisters; ++R) {
    if (R == kSP ||
        (UseCFI && R < kFirstHighSlot && Declared->DeclaredD[R - kFirstDSlot]))
      continue;
    if (Declared &&
        Declared->Registers[R].Location == AArch64UnwindRegister::Undefined) {
      Row.Registers[R] = Declared->Registers[R];
      continue;
    }
    const auto Holds = [&](const Value &V) {
      return R == kLR ? V.Return.has_value() : V.IncomingRegister == R;
    };
    if (Holds(S.Registers[R]) ||
        (R == kLR && (S.Modifiers.Registers || S.Modifiers.completeSlot())))
      continue;
    auto &Rule = Row.Registers[R];
    Rule.Location = AArch64UnwindRegister::Undefined;
    if (R < NDArm64eFirstPreservedGPR || !SP)
      continue;
    std::optional<AArch64ReturnAddressState> SavedReturn;
    for (auto I = S.Stack.lower_bound(*SP);
         I != S.Stack.end() && I->first <= -int(kRegisterBytes); ++I) {
      if (!Holds(I->second))
        continue;
      if (R == kLR && SavedReturn && SavedReturn != I->second.Return) {
        // No declared LR column selects between differently signed copies.
        Rule = {AArch64UnwindRegister::Undefined, 0};
        break;
      }
      if (Rule.Location == AArch64UnwindRegister::Undefined)
        Rule = {AArch64UnwindRegister::AtCFA, I->first};
      if (R != kLR)
        break;
      SavedReturn = I->second.Return;
    }
  }
  // A compact FP frame can retain both the live LR and its saved copy. Use
  // the frame record when both carry the same proved return/signing state;
  // a throw thunk may then overwrite LR without losing the interrupted frame.
  // Query that one slot, not every saved value. Partial or released saves and
  // copies with a different signing recipe cannot authorize this choice.
  if (!Declared && Compact &&
      Compact->Kind == CompactUnwindKind::FramePointer && SP &&
      Row.Registers[kLR].Location == AArch64UnwindRegister::SameValue) {
    const auto Offset = add(S.Registers[kFP].StackOffset, kRegisterBytes);
    // Compact FP unwinding fixes CFA at FP + two words and LR at CFA - one.
    if (Offset && *Offset == -int(kRegisterBytes) && *Offset >= *SP) {
      const auto Saved = S.Stack.find(*Offset);
      if (Saved != S.Stack.end() && Saved->second.Return &&
          Saved->second.Return == S.Registers[kLR].Return)
        Row.Registers[kLR] = {AArch64UnwindRegister::AtCFA, *Offset};
    }
  }
  return Row;
}

bool implicitProfile(const BinaryImage &Image,
                     const ExceptionFunction &Function,
                     const AArch64UnwindSigningQuery &Query) {
  if (!Image.isArm64e())
    return false;
  if (Function.Dwarf)
    return Query.HasImplicitDarwinSigning;
  if (!Query.CompactRecipe || !Function.Compact)
    return false;
  const auto &Entry = *Function.Compact;
  return (Query.CompactRecipe->Status == AArch64RAQueryStatus::Unknown ||
          Query.CompactRecipe->Status == AArch64RAQueryStatus::Known) &&
         (Entry.Kind == CompactUnwindKind::FramePointer ||
          Entry.Kind == CompactUnwindKind::FramelessImmediate) &&
         !(Entry.NativeEncoding & macho_unwind::kIsNotFunctionStart);
}

bool hasDarwinCallSitePersonality(ExceptionPersonality Personality) {
  return Personality == ExceptionPersonality::GxxPersonalityV0 ||
         Personality == ExceptionPersonality::ObjCPersonalityV0;
}

// Darwin C++ and Objective-C personalities select a landing pad by its PC
// range. Index only the owning frame's aligned, disjoint ranges. In
// particular, the entry order of an SJLJ table does not describe PC ranges.
llvm::Expected<llvm::SmallVector<const ItaniumCallSite *, 0>>
landingPads(const ExceptionFunction &Function, ExceptionAddressRange Range,
            size_t Limit) {
  const va_t DwarfLSDA = Function.Dwarf ? Function.Dwarf->LSDAVA : 0;
  const auto *Compact = Function.Compact ? &*Function.Compact : nullptr;
  const va_t CompactLSDA = Compact ? Compact->LSDAVA : 0;
  const bool HasCompactLSDA =
      Compact &&
      (Compact->HasLSDA || (Compact->NativeEncoding & macho_unwind::kHasLSDA));
  if (!Function.Itanium && !DwarfLSDA && !CompactLSDA && !HasCompactLSDA)
    return llvm::SmallVector<const ItaniumCallSite *, 0>{};
  const auto &Info = Function.Itanium;
  if (!Info || !hasDarwinCallSitePersonality(Function.Personality) ||
      !Info->IsCallSiteAddressForm || !Info->LSDAVA ||
      (!DwarfLSDA && !CompactLSDA) ||
      (DwarfLSDA && DwarfLSDA != Info->LSDAVA) ||
      ((HasCompactLSDA || CompactLSDA) && CompactLSDA != Info->LSDAVA))
    return fail(kLandingPad);
  if (Info->CallSites.size() > Limit)
    return fail(kBudget, AArch64RAQueryStatus::ResourceLimit);

  llvm::SmallVector<const ItaniumCallSite *, 0> Pads;
  va_t PreviousEnd = Range.Begin;
  for (const auto &Site : Info->CallSites) {
    const auto Guard = Site.GuardedRange;
    if (Guard.Begin == Guard.End)
      continue; // An empty encoded range protects no instructions.
    if (!Range.contains(Guard) || Guard.Begin < PreviousEnd ||
        Guard.Begin % neverd::aarch64::kInsnSize ||
        Guard.End % neverd::aarch64::kInsnSize)
      return fail(kLandingPad);
    PreviousEnd = Guard.End;
    if (!Site.LandingPadVA)
      continue;
    if (!Range.contains(Site.LandingPadVA) ||
        Site.LandingPadVA % neverd::aarch64::kInsnSize)
      return fail(kLandingPad);
    Pads.push_back(&Site);
  }
  return Pads;
}

llvm::SmallVector<va_t> frameEntries(const BinaryImage &Image,
                                     ExceptionAddressRange Range) {
  llvm::SmallVector<va_t> Entries{Range.Begin};
  for (va_t Next = Image.nextKnownFunctionEntryAfter(Range.Begin);
       Next < Range.End; Next = Image.nextKnownFunctionEntryAfter(Next))
    Entries.push_back(Next);
  // LC_FUNCTION_STARTS also supplies typed symbols independently of unwind.
  const auto Guesses = Image.boundaryGuessFunctionStarts();
  const auto Add = [&](va_t VA) {
    if (VA > Range.Begin && VA < Range.End && !Guesses.count(VA) &&
        Image.isFunctionEntryCandidateAt(VA))
      Entries.push_back(VA);
  };
  for (const auto &Symbol : Image.Symbols)
    if (Symbol.IsFunc)
      Add(Symbol.Addr);
  for (const auto &Export : Image.Exports)
    if (Range.contains(Export.Addr) &&
        Image.hasAuthenticatedFunctionEntryAt(Export.Addr))
      Add(Export.Addr);
  for (const auto VA : Image.VerifiedFunctionEntries)
    Add(VA);
  if (Image.Entry)
    Add(Image.Entry);
  llvm::sort(Entries);
  Entries.erase(std::unique(Entries.begin(), Entries.end()), Entries.end());
  return Entries;
}

// At an ordinary callable entry a direct tail branch has the incoming SP and
// a live unsigned LR. The displaced prologue and its language scope haven't
// executed. Limit that rule to the instruction whose bytes prove it.
bool isForwardingEntry(const BinaryImage &Image,
                       const ExceptionFunction &Function, va_t PC) {
  constexpr auto Width = neverd::aarch64::kInsnSize;
  const auto Range = Function.CodeRange;
  if (!Range.contains(PC) || Range.End - PC < Width || Image.isImportStubAt(PC))
    return false;
  if (Function.Dwarf) {
    const auto *CIE =
        Image.ExceptionMetadata.findCIE(Function.Dwarf->CIESectionOffset);
    if (!CIE || CIE->IsSignalFrame || CIE->ReturnAddressRegister != kLR)
      return false;
  }
  auto Source = machOLiftedSource(Image, PC, PC + Width);
  return Source && Source->ForwardTarget;
}

AArch64RecoveredUnwindRow forwardingRow(uint64_t Offset) {
  AArch64RecoveredUnwindRow Row;
  Row.CodeOffset = Offset;
  Row.CFARegister = kSP;
  Row.StackOffset = 0;
  Row.Signing = {AArch64RAQueryStatus::Known, AArch64ReturnAddressState{}};
  Row.IsForwardingEntry = true;
  return Row;
}

// A restored caller can re-enter this activation only where the input FDE
// describes that same CFA and return address. A signed live LR or a different
// SP-based CFA contradicts it. A saved LR with an unknown CFA proves neither.
enum class ClassicReentry { Incompatible, Caller, Unresolved };

bool sourceSignsLR(const AArch64ClassicReturnCFI &Source, uint64_t Offset) {
  const auto Next = llvm::upper_bound(
      Source.SigningRows, Offset,
      [](uint64_t PC, const auto &Row) { return PC < Row.Offset; });
  return Next != Source.SigningRows.begin() && std::prev(Next)->Signed;
}

std::optional<AArch64ReturnAddressState> savedReturn(const State &S,
                                                     const FrameRow &Row) {
  if (!Row.CFARegister)
    return std::nullopt;
  const auto &LR = Row.Registers[kLR];
  if (LR.Location == AArch64UnwindRegister::SameValue)
    return S.Registers[kLR].Return;
  if (LR.Location == AArch64UnwindRegister::AtCFA) {
    const auto Slot = S.Stack.find(LR.Offset);
    if (Slot != S.Stack.end())
      return Slot->second.Return;
  }
  return std::nullopt;
}

bool matchesClassicRow(const State &S, const FrameRow &Row,
                       const std::optional<AArch64ReturnAddressState> &Signing,
                       bool Signed) {
  if (!Signing ||
      add(S.Registers[*Row.CFARegister].StackOffset, Row.CFAOffset) != 0)
    return false;
  if (!Signed)
    return Signing->Kind == AArch64RASigningKind::Unsigned;
  return Signing->Kind == AArch64RASigningKind::SP &&
         Signing->Key == AArch64RAKey::B &&
         Signing->Recipe == AArch64RARecipe::HintPACM;
}

ClassicReentry classicReentry(const std::map<uint64_t, FrameRow> &Rules,
                              const AArch64ClassicReturnCFI &Source,
                              uint64_t Offset) {
  const FrameRow &Row = std::prev(Rules.upper_bound(Offset))->second;
  if (Row.CFARegister == kSP && Row.CFAOffset != 0)
    return ClassicReentry::Incompatible;
  // With the incoming FP restored, a row that saves the caller's FP at
  // [FP] would make the caller's Darwin frame record point to itself.
  const auto &SavedFP = Row.Registers[kFP];
  if (Row.CFARegister == kFP &&
      SavedFP.Location == AArch64UnwindRegister::AtCFA &&
      add(Row.CFAOffset, SavedFP.Offset) == 0)
    return ClassicReentry::Incompatible;
  if (Row.Registers[kLR].Location != AArch64UnwindRegister::SameValue)
    return ClassicReentry::Unresolved;
  if (sourceSignsLR(Source, Offset))
    return ClassicReentry::Incompatible;
  return Row.CFARegister == kSP ? ClassicReentry::Caller
                                : ClassicReentry::Unresolved;
}

bool hasRestoredCaller(const State &S) {
  const auto &LR = S.Registers[kLR].Return;
  if (S.Registers[kSP].StackOffset != 0 || !LR ||
      LR->Kind != AArch64RASigningKind::Unsigned)
    return false;
  for (unsigned R = NDArm64eFirstPreservedGPR; R <= kFP; ++R)
    if (S.Registers[R].IncomingRegister != R)
      return false;
  for (unsigned R = kFirstDSlot; R < kFirstHighSlot; ++R)
    if (S.Registers[R].IncomingRegister != R)
      return false;
  return true;
}

llvm::Expected<std::vector<AArch64RecoveredUnwindRow>> recoverImplicitFrame(
    const BinaryImage &Image, const ExceptionFunction &Function,
    llvm::ArrayRef<va_t> Roots, const AArch64UnwindRecoveryLimits &Limits,
    const AArch64ClassicReturnCFI *Source = nullptr,
    AArch64FrameAccesses *Accesses = nullptr,
    llvm::SmallVectorImpl<va_t> *UnsignedLRSites = nullptr,
    AArch64SigningBitWitnesses *Witnesses = nullptr) {
  const auto Start = Function.CodeRange.Begin;
  const uint64_t Size = Function.Dwarf ? Function.Dwarf->AddressRange
                                       : Function.Compact->CodeRange.size();
  if (Start % neverd::aarch64::kInsnSize || Size % neverd::aarch64::kInsnSize)
    return fail(kProfile);
  const auto Count = Size / neverd::aarch64::kInsnSize;
  const bool Sparse = Count > Limits.MaxInstructions;
  auto Pads =
      landingPads(Function, {Start, Start + Size}, Limits.MaxInstructions);
  if (!Pads)
    return Pads.takeError();
  std::map<uint64_t, FrameRow> Rules;
  if (Function.Dwarf) {
    const auto &FDE = *Function.Dwarf;
    const auto *CIE = Image.ExceptionMetadata.findCIE(FDE.CIESectionOffset);
    if (FDE.InitialLocation != Start || CIE->IsSignalFrame ||
        CIE->ReturnAddressRegister != kLR)
      return fail(kProfile);
    auto Parsed = frameRows(*CIE, FDE, Limits.MaxInstructions,
                            Function.Itanium.has_value());
    if (!Parsed)
      return Parsed.takeError();
    Rules = std::move(*Parsed);
    for (const auto &[Offset, Row] : Rules)
      if (!Row.CFARegister || Offset % neverd::aarch64::kInsnSize ||
          Offset > Size)
        return fail(kCFI);
  } else if (Function.Compact->CodeRange.Begin != Start) {
    return fail(kProfile);
  }
  const auto *Bytes = Image.readVA(Start, Size);
  const auto Data = Image.DataInCode.lower_bound(Start);
  const auto Embedded = machOFrameDataInCode(Image, Start, Size);
  if (!Bytes || !Embedded ||
      (Data != Image.DataInCode.end() && *Data - Start < Size))
    return fail(kCode);
  // A linker may coalesce identical compact recipes across several functions.
  // Keep their entry states and control-flow domains separate while retaining
  // offsets relative to the original metadata range. DWARF, language tables
  // and explicit signing-PC offsets still belong to one function.
  llvm::SmallVector<size_t> Entries;
  for (va_t VA : Roots) {
    if (VA - Start >= Size)
      break;
    if ((VA - Start) % neverd::aarch64::kInsnSize)
      return fail(kCode);
    Entries.push_back((VA - Start) / neverd::aarch64::kInsnSize);
  }
  if (Entries.size() > 1 &&
      (Function.Dwarf || !Function.describesUnwindOnly() ||
       Function.Compact->ReturnAddressSigningOffset))
    return fail(kProfile);
  Decoder Decode;
  if (!Decode.init(Image))
    return fail(kCode);
  // Large gaps between reachable blocks need no instruction states. Keep
  // direct indexing for small frames and charge the same instruction budget
  // to each distinct reachable word in a sparse frame.
  std::vector<std::optional<State>> States(Sparse ? 0 : Count);
  std::map<size_t, State> SparseStates;
  const auto StateAt = [&](size_t Index) -> State * {
    if (!Sparse)
      return States[Index] ? &*States[Index] : nullptr;
    const auto It = SparseStates.find(Index);
    return It == SparseStates.end() ? nullptr : &It->second;
  };
  State Entry;
  Entry.Registers[kSP].StackOffset = 0;
  Entry.Registers[kLR].Return = AArch64ReturnAddressState{};
  for (unsigned R = NDArm64eFirstPreservedGPR; R <= kFP; ++R)
    Entry.Registers[R].IncomingRegister = R;
  for (unsigned R = kFirstDSlot; R < kFrameRegisters; ++R)
    Entry.Registers[R].IncomingRegister = R;
  std::deque<size_t> Work;
  const auto Enqueue = [&](size_t Index, const State &Incoming) {
    if (auto *Previous = StateAt(Index)) {
      if (!merge(*Previous, Incoming))
        return;
    } else if (Sparse) {
      SparseStates.try_emplace(Index, Incoming);
    } else {
      States[Index] = Incoming;
    }
    Work.push_back(Index);
  };
  for (size_t Index : Entries)
    Enqueue(Index, Entry);
  Entries.push_back(Count);
  std::optional<llvm::SmallVector<size_t>> Reentries;
  bool CheckSourceRows = false;
  size_t Transitions = 0;
  while (!Work.empty()) {
    if (++Transitions > Limits.MaxTransitions ||
        SparseStates.size() > Limits.MaxInstructions)
      return fail(kBudget, AArch64RAQueryStatus::ResourceLimit);
    const size_t Index = Work.front();
    Work.pop_front();
    const auto Boundary = llvm::upper_bound(Entries, Index);
    const size_t Begin = *std::prev(Boundary);
    const size_t End = *Boundary;
    const uint64_t Offset = Index * neverd::aarch64::kInsnSize;
    DecodedInsn I{};
    if (!machODataInCodeRanges(*Embedded, Start + Offset,
                               neverd::aarch64::kInsnSize)
             .empty() ||
        Decode.decodeOne(Bytes + Offset, Size - Offset, Start + Offset, I) !=
            int(neverd::aarch64::kInsnSize) ||
        !I.Raw || !I.Raw->detail)
      return fail(kCode);
    const auto &Before = *StateAt(Index);
    State After = Before;
    llvm::SmallVector<AArch64FrameAccess, 2> Memory;
    AArch64SigningBitWitness Witness;
    if (!transfer(After, Before, Decode, I, Image, Accesses ? &Memory : nullptr,
                  Witnesses ? &Witness : nullptr))
      return fail(kCode);
    if (Witnesses) {
      if (Witness.First || Witness.Second)
        (*Witnesses)[I.Addr] = Witness;
      else
        Witnesses->erase(I.Addr);
    }
    if (Accesses) {
      if (Memory.empty())
        Accesses->erase(I.Addr);
      else
        (*Accesses)[I.Addr].assign(Memory.begin(), Memory.end());
    }
    if (After.Stack.size() > Limits.MaxStackCells ||
        After.Modifiers.Slots.size() > Limits.MaxStackCells)
      return fail(kBudget, AArch64RAQueryStatus::ResourceLimit);
    const auto &D = I.Raw->detail->aarch64;
    const auto Ops = llvm::ArrayRef(D.operands, D.op_count);
    const auto Queue = [&](size_t Next, const State &Incoming) {
      if (Next < Begin || Next >= End)
        return;
      Enqueue(Next, Incoming);
    };
    const bool IsEpilogue =
        Source && llvm::binary_search(Source->Epilogues, Offset);
    const auto QueueLocal = [&](va_t Target) {
      const auto Distance = Target - Start;
      if (Distance % neverd::aarch64::kInsnSize)
        return false;
      if (IsEpilogue) {
        const auto &Row = std::prev(Rules.upper_bound(Distance))->second;
        if (!matchesClassicRow(After, Row, savedReturn(After, Row),
                               sourceSignsLR(*Source, Distance)))
          return false;
        CheckSourceRows = true;
      }
      const size_t Next = Distance / neverd::aarch64::kInsnSize;
      if (Next >= Begin && Next < End)
        Queue(Next, After);
      else if (!llvm::binary_search(Entries, Next))
        return false;
      return true;
    };
    const bool IsCall = cs_insn_group(Decode.getHandle(), I.Raw, CS_GRP_CALL);
    const va_t PC = Start + Offset;
    const auto Pad =
        llvm::upper_bound(*Pads, PC, [](va_t At, const auto *Site) {
          return At < Site->GuardedRange.End;
        });
    if (Pad != Pads->end() && (*Pad)->GuardedRange.contains(PC)) {
      // The unwinder preserves the callee-saved registers and frame slots.
      // The personality supplies its exception arguments. No incoming LR or
      // volatile value can be inferred from them. A protected range can also
      // include non-call instructions. Retain only facts common to either
      // side of such an instruction when admitting that exceptional edge.
      State Handler = After;
      if (!IsCall) {
        merge(Handler, Before);
        clobberCallState(Handler);
      }
      if (!Rules.empty()) {
        const auto PCOffset = Index * neverd::aarch64::kInsnSize;
        const auto Size =
            std::prev(Rules.upper_bound(PCOffset))->second.OutgoingArgsSize;
        if (Size) {
          // Darwin libunwind pops these outgoing arguments when resuming the
          // handler. Ordinary call fallthrough still owns the argument area.
          auto &SP = Handler.Registers[kSP].StackOffset;
          SP = add(SP, Size);
          discardInactiveStack(Handler);
        }
      }
      Queue(((*Pad)->LandingPadVA - Start) / neverd::aarch64::kInsnSize,
            Handler);
    }
    if (I.Id == AARCH64_INS_B || I.Id == AARCH64_INS_CBZ ||
        I.Id == AARCH64_INS_CBNZ || I.Id == AARCH64_INS_TBZ ||
        I.Id == AARCH64_INS_TBNZ) {
      if (Ops.empty() || Ops.back().type != AARCH64_OP_IMM)
        return fail(kCode);
      const auto Target = va_t(Ops.back().imm);
      if (Target >= Start && Target - Start < Size && !QueueLocal(Target))
        return fail(kCode);
      if (I.Id != AARCH64_INS_B ||
          (D.cc != AArch64CC_Invalid && D.cc != AArch64CC_AL &&
           D.cc != AArch64CC_NV)) {
        if (Index + 1 == End)
          return fail(kCode);
        Queue(Index + 1, After);
      }
    } else if (cs_insn_group(Decode.getHandle(), I.Raw, CS_GRP_RET) ||
               isAArch64PAuthLRReturnWord(readLE<uint32_t>(I.Raw->bytes))) {
      continue;
    } else if (IsCall) {
      if (I.Id == AARCH64_INS_BL && Ops.size() == 1 &&
          Ops.front().type == AARCH64_OP_IMM) {
        const va_t Target = Ops.front().imm;
        if (Target - Start < Size &&
            ((Target - Start) % neverd::aarch64::kInsnSize ||
             !llvm::binary_search(Entries, (Target - Start) /
                                               neverd::aarch64::kInsnSize)))
          return fail(kCode);
        if (libc::isNoReturnTarget(Image, Target))
          continue;
      }
      if (Index + 1 == End)
        return fail(kCode);
      Queue(Index + 1, After);
    } else if (I.Id == AARCH64_INS_BR && Ops.size() == 1 &&
               Ops.front().type == AARCH64_OP_REG) {
      const auto R = reg(Ops.front().reg);
      if (!R)
        return fail(kCode);
      const Value &Destination = Before.Registers[*R];
      if (const auto Target = Destination.CodeAddress) {
        if (*Target >= Start && *Target - Start < Size) {
          if (!QueueLocal(*Target))
            return fail(kCode);
        } else if (!Image.hasAuthenticatedFunctionEntryAt(*Target)) {
          return fail(kCode);
        }
      } else if (Destination.Return) {
        if (Destination.Return->Kind != AArch64RASigningKind::Unsigned)
          return fail(kCode);
      } else {
        // An opaque target can be outside this FDE, at its entry or inside it.
        // The input object's original rows constrain only the in-frame edges.
        // Never infer a mutable function pointer's value from its initializer.
        if (!IsEpilogue || Destination.StackOffset || !hasRestoredCaller(After))
          return fail(IsEpilogue ? kTailReentry : kCode);
        CheckSourceRows = true;
        if (!Reentries) {
          if (Sparse)
            return fail(kBudget, AArch64RAQueryStatus::ResourceLimit);
          Reentries.emplace();
          for (size_t Next = 0; Next < Count; ++Next) {
            switch (classicReentry(Rules, *Source,
                                   Next * neverd::aarch64::kInsnSize)) {
            case ClassicReentry::Incompatible:
              break;
            case ClassicReentry::Caller:
              Reentries->push_back(Next);
              break;
            case ClassicReentry::Unresolved:
              return fail(kTailReentry);
            }
          }
        }
        if (Reentries->size() > Limits.MaxTransitions - Transitions)
          return fail(kBudget, AArch64RAQueryStatus::ResourceLimit);
        Transitions += Reentries->size();
        for (size_t Next : *Reentries)
          Queue(Next, After);
      }
    } else if (I.Id == AARCH64_INS_HLT || I.Id == AARCH64_INS_UDF ||
               (I.Id == AARCH64_INS_BRK && Ops.size() == 1 &&
                Ops.front().type == AARCH64_OP_IMM &&
                intrinsicNeverReturns(Intrinsic::Brk, Ops.front().imm))) {
      // A compiler trap ends this path. The interrupted PC still has a row.
      continue;
    } else if (I.Id == AARCH64_INS_BRK ||
               cs_insn_group(Decode.getHandle(), I.Raw, CS_GRP_INT) ||
               cs_insn_group(Decode.getHandle(), I.Raw, CS_GRP_JUMP) ||
               cs_insn_group(Decode.getHandle(), I.Raw, CS_GRP_IRET)) {
      return fail(kCode);
    } else {
      if (Index + 1 == End)
        return fail(kCode);
      Queue(Index + 1, After);
    }
  }
  if (UnsignedLRSites) {
    llvm::erase_if(*UnsignedLRSites, [&](va_t PC) {
      const auto Offset = PC - Start;
      if (Offset >= Size || Offset % neverd::aarch64::kInsnSize)
        return true;
      const State *At = StateAt(Offset / neverd::aarch64::kInsnSize);
      if (!At)
        return true;
      const auto &LR = At->Registers[kLR].Return;
      return !LR || LR->Kind != AArch64RASigningKind::Unsigned;
    });
  }
  // At an unreachable word only a declared CFI transition can change the
  // row. End every reached run explicitly so a gap never inherits its LR.
  llvm::SmallVector<size_t> Boundaries;
  if (Sparse) {
    for (const auto &[Index, S] : SparseStates) {
      Boundaries.push_back(Index);
      if (Index + 1 < Count)
        Boundaries.push_back(Index + 1);
    }
    for (const auto &[Offset, Rule] : Rules)
      if (Offset < Size)
        Boundaries.push_back(Offset / neverd::aarch64::kInsnSize);
    llvm::sort(Boundaries);
    Boundaries.erase(std::unique(Boundaries.begin(), Boundaries.end()),
                     Boundaries.end());
  }
  std::vector<AArch64RecoveredUnwindRow> Result;
  const size_t RowCount = Sparse ? Boundaries.size() : Count;
  for (size_t N = 0; N < RowCount; ++N) {
    const auto I = Sparse ? Boundaries[N] : N;
    const State *At = StateAt(I);
    const auto Offset = I * neverd::aarch64::kInsnSize;
    const FrameRow *Declared =
        Rules.empty() ? nullptr : &std::prev(Rules.upper_bound(Offset))->second;
    FrameRow Rule;
    std::optional<AArch64ReturnAddressState> Signing;
    std::optional<AArch64LiveSigningModifier> Live;
    if (At) {
      const auto &S = *At;
      Rule = instructionFrameRow(
          S, Declared, Function.Compact ? &*Function.Compact : nullptr);
      Signing = savedReturn(S, Rule);
      if (!Signing && Rule.CFARegister &&
          Rule.Registers[kLR].Location == AArch64UnwindRegister::SameValue) {
        const auto Slot = S.Modifiers.completeSlot();
        if (S.Modifiers.Registers || Slot)
          Live.emplace(S.Modifiers.Registers
                           ? unsigned(std::countr_zero(S.Modifiers.Registers))
                           : kRegisters,
                       S.Modifiers.Key, S.Modifiers.SigningPCs, Slot);
      }
      // Local epilogue edges use the source unwind contract. Check that
      // every reached instruction also reproduces its effective source row.
      if (CheckSourceRows && !matchesClassicRow(S, *Declared, Signing,
                                                sourceSignsLR(*Source, Offset)))
        return fail(kTailReentry);
    } else if (Declared) {
      Rule = *Declared;
    }
    const auto SP = At ? At->Registers[kSP].StackOffset : std::nullopt;
    const auto FP = At ? At->Registers[kFP].StackOffset : std::nullopt;
    if (!Result.empty() && Result.back().StackOffset == SP &&
        Result.back().FramePointerOffset == FP &&
        Result.back().CFARegister == Rule.CFARegister &&
        Result.back().CFAOffset == Rule.CFAOffset &&
        Result.back().Registers == Rule.Registers &&
        Result.back().Signing.State == Signing &&
        Result.back().LiveSigningModifier == Live)
      continue;
    Result.push_back(
        {Offset,
         Rule.CFARegister,
         Rule.CFAOffset,
         Rule.Registers,
         {Signing ? AArch64RAQueryStatus::Known : AArch64RAQueryStatus::Unknown,
          Signing, Signing ? nullptr : kUnknown},
         SP,
         FP,
         false,
         std::move(Live)});
  }
  return Result;
}

bool preservesLiveFrame(Decoder &Decode, const DecodedInsn &I) {
  cs_regs Reads, Writes;
  uint8_t NumReads = 0, NumWrites = 0;
  if (cs_regs_access(Decode.getHandle(), I.Raw, Reads, &NumReads, Writes,
                     &NumWrites) != CS_ERR_OK)
    return false;
  return llvm::all_of(llvm::ArrayRef(Writes, NumWrites), [](unsigned R) {
    const auto Number = reg(R);
    return (!Number || *Number <= kLastDarwinScratch) && !preservedDSlot(R);
  });
}

// At a synchronous throwing call the personality can rely on preserved
// registers and memory. A preceding straight-line setup or unconditional
// branch can select that same landing pad if it leaves all of them intact.
// Never cross a row boundary, a different action or an instruction with
// memory side effects. A spill reload is restricted to this live stack frame.
bool isTransparentCallSetup(const DecodedInsn &I,
                            const AArch64RecoveredUnwindRow &Row) {
  const auto &D = I.Raw->detail->aarch64;
  if (I.Raw->alias_id == AARCH64_INS_ALIAS_NOP)
    return true;
  const bool Move =
      I.Id == AARCH64_INS_MOV || I.Raw->alias_id == AARCH64_INS_ALIAS_MOV;
  if (!Move && I.Id != AARCH64_INS_LDR && I.Id != AARCH64_INS_LDUR)
    return false;
  if (D.op_count != 2 || I.Raw->detail->writeback || D.post_index ||
      D.operands[0].type != AARCH64_OP_REG)
    return false;
  const auto Target = reg(D.operands[0].reg);
  if (!Target || *Target > kLastDarwinScratch)
    return false;
  const auto &Source = D.operands[1];
  if (Move)
    return Source.type == AARCH64_OP_IMM ||
           (Source.type == AARCH64_OP_REG && reg(Source.reg));
  if (!Row.StackOffset || Source.type != AARCH64_OP_MEM ||
      Source.mem.index != AARCH64_REG_INVALID)
    return false;
  auto Base = Row.StackOffset;
  if (Source.mem.base == AARCH64_REG_FP && Row.FramePointerOffset)
    Base = Row.FramePointerOffset;
  else if (Source.mem.base != AARCH64_REG_SP)
    return false;
  const auto Offset = add(Base, Source.mem.disp);
  const int64_t Width =
      wide(D.operands[0].reg) ? sizeof(uint64_t) : sizeof(uint32_t);
  return Offset && *Offset >= *Row.StackOffset && *Offset <= -Width;
}

} // namespace

bool sameDarwinAArch64UnwindScope(const BinaryImage &Image,
                                  const ExceptionFunction &Function,
                                  llvm::ArrayRef<va_t> PCs) {
  if (PCs.empty() || !llvm::all_of(PCs, [&](va_t PC) {
        return Function.CodeRange.contains(PC);
      }))
    return false;
  if (Function.Itanium) {
    const auto &Sites = Function.Itanium->CallSites;
    const auto Scope = [&](va_t PC) {
      return llvm::find_if(Sites, [&](const auto &Site) {
        return Site.GuardedRange.contains(PC);
      });
    };
    const auto First = Scope(PCs.front());
    if (!llvm::all_of(PCs.drop_front(),
                      [&](va_t PC) { return Scope(PC) == First; }))
      return false;
  }
  if (!Function.Dwarf)
    return Function.Compact && !Function.Compact->ReturnAddressSigningOffset;
  const auto &FDE = *Function.Dwarf;
  const auto *CIE = Image.ExceptionMetadata.findCIE(FDE.CIESectionOffset);
  if (!CIE || FDE.InitialLocation != Function.CodeRange.Begin)
    return false;
  auto Rules =
      frameRows(*CIE, FDE, kMaxInstructions, Function.Itanium.has_value());
  if (!Rules) {
    llvm::consumeError(Rules.takeError());
    return false;
  }
  const auto At = [&](va_t PC) -> const FrameRow & {
    return std::prev(Rules->upper_bound(PC - FDE.InitialLocation))->second;
  };
  return llvm::all_of(PCs.drop_front(),
                      [&](va_t PC) { return At(PC) == At(PCs.front()); });
}

llvm::Expected<std::vector<AArch64RecoveredUnwindRow>>
recoverDarwinAArch64Unwind(const BinaryImage &Image,
                           const ExceptionFunction &Function,
                           const AArch64UnwindRecoveryLimits &Limits) {
  return recoverDarwinAArch64Unwind(Image, Function, Limits, nullptr);
}

llvm::Expected<std::vector<AArch64RecoveredUnwindRow>>
recoverDarwinAArch64Unwind(const BinaryImage &Image,
                           const ExceptionFunction &Function,
                           const AArch64UnwindRecoveryLimits &Limits,
                           AArch64FrameAccesses *Accesses) {
  return recoverDarwinAArch64Unwind(Image, Function, Limits, Accesses, nullptr);
}

llvm::Expected<std::vector<AArch64RecoveredUnwindRow>>
recoverDarwinAArch64Unwind(const BinaryImage &Image,
                           const ExceptionFunction &Function,
                           const AArch64UnwindRecoveryLimits &Limits,
                           AArch64FrameAccesses *Accesses,
                           llvm::SmallVectorImpl<va_t> *UnsignedLRSites) {
  return recoverDarwinAArch64Unwind(Image, Function, Limits, Accesses,
                                    UnsignedLRSites, nullptr);
}

llvm::Expected<std::vector<AArch64RecoveredUnwindRow>>
recoverDarwinAArch64Unwind(const BinaryImage &Image,
                           const ExceptionFunction &Function,
                           const AArch64UnwindRecoveryLimits &Limits,
                           AArch64FrameAccesses *Accesses,
                           llvm::SmallVectorImpl<va_t> *UnsignedLRSites,
                           AArch64SigningBitWitnesses *Witnesses) {
  const auto Range = Function.CodeRange;
  if (!Image.isArm64e() || Range.End <= Range.Begin)
    return fail(kProfile);
  const auto Roots = frameEntries(Image, Range);
  if (Roots.size() > Limits.MaxInstructions)
    return fail(kBudget, AArch64RAQueryStatus::ResourceLimit);
  llvm::SmallVector<va_t> Forwarders;
  for (va_t VA : Roots)
    if (isForwardingEntry(Image, Function, VA))
      Forwarders.push_back(VA);
  std::vector<AArch64RecoveredUnwindRow> Base;
  if (Forwarders.size() != Roots.size()) {
    const auto Query = queryAArch64UnwindSigning(Image, Function, Range.Begin);
    if (implicitProfile(Image, Function, Query)) {
      auto Rows = recoverImplicitFrame(Image, Function, Roots, Limits, nullptr,
                                       Accesses, UnsignedLRSites, Witnesses);
      if (!Rows || Forwarders.empty())
        return Rows;
      Base = std::move(*Rows);
    } else if (Forwarders.empty()) {
      return fail(kProfile);
    } else {
      if (UnsignedLRSites)
        UnsignedLRSites->clear();
      Base.emplace_back(); // Other entries have no instruction-derived row.
    }
  } else if (UnsignedLRSites) {
    UnsignedLRSites->clear();
  }
  std::vector<AArch64RecoveredUnwindRow> Rows;
  for (size_t I = 0; I < Roots.size(); ++I) {
    const auto Begin = Roots[I] - Range.Begin;
    const auto End =
        I + 1 < Roots.size() ? Roots[I + 1] - Range.Begin : Range.size();
    if (llvm::binary_search(Forwarders, Roots[I])) {
      Rows.push_back(forwardingRow(Begin));
      const auto After = Begin + neverd::aarch64::kInsnSize;
      if (After < End)
        Rows.push_back({.CodeOffset = After});
      continue;
    }
    // Compact records can coalesce a forwarding entry with an untouched
    // function. Keep that function's original interrupt rows and CFA.
    auto Rule = std::prev(
        llvm::upper_bound(Base, Begin, [](auto Offset, const auto &R) {
          return Offset < R.CodeOffset;
        }));
    for (; Rule != Base.end() && Rule->CodeOffset < End; ++Rule) {
      Rows.push_back(*Rule);
      Rows.back().CodeOffset = std::max(Begin, Rule->CodeOffset);
    }
  }
  return Rows;
}

llvm::Expected<std::vector<AArch64RecoveredUnwindRow>>
recoverDarwinAArch64ObjectUnwind(const BinaryImage &Image,
                                 const ExceptionFunction &Function,
                                 const AArch64ClassicReturnCFI &Source) {
  const auto Range = Function.CodeRange;
  if (!Image.isArm64e() || !Function.Dwarf || Range.End <= Range.Begin ||
      !queryAArch64UnwindSigning(Image, Function, Range.Begin)
           .HasImplicitDarwinSigning)
    return fail(kProfile);
  return recoverImplicitFrame(Image, Function, frameEntries(Image, Range), {},
                              &Source);
}

const AArch64RecoveredUnwindRow &
aarch64UnwindRowAt(llvm::ArrayRef<AArch64RecoveredUnwindRow> Rows,
                   uint64_t Offset) {
  return *std::prev(
      llvm::upper_bound(Rows, Offset, [](uint64_t PC, const auto &R) {
        return PC < R.CodeOffset;
      }));
}

std::optional<AArch64SystemCallerPlan>
prepareDarwinArm64eSystemCaller(const AArch64RecoveredUnwindRow &Row,
                                ExceptionAddressRange Range,
                                va_t LoadedFrameStart) {
  return prepareDarwinArm64eSystemCaller(Row, Range, LoadedFrameStart, {});
}

std::optional<AArch64SystemCallerPlan> prepareDarwinArm64eSystemCaller(
    const AArch64RecoveredUnwindRow &Row, ExceptionAddressRange Range,
    va_t LoadedFrameStart, llvm::ArrayRef<va_t> InterruptedGPRs) {
  return prepareDarwinArm64eSystemCaller(Row, Range, LoadedFrameStart,
                                         InterruptedGPRs, {});
}

std::optional<AArch64SystemCallerPlan> prepareDarwinArm64eSystemCaller(
    const AArch64RecoveredUnwindRow &Row, ExceptionAddressRange Range,
    va_t LoadedFrameStart, llvm::ArrayRef<va_t> InterruptedGPRs,
    llvm::ArrayRef<uint8_t> ActiveStack) {
  auto Signing = Row.Signing.State;
  if (Row.Signing.Status == AArch64RAQueryStatus::Unknown &&
      Row.LiveSigningModifier) {
    const auto &Live = *Row.LiveSigningModifier;
    va_t LoadedPC;
    if (Live.Register < kRegisters && Live.Register < InterruptedGPRs.size()) {
      LoadedPC = InterruptedGPRs[Live.Register];
    } else {
      if (!Live.CFASlot || !Row.StackOffset ||
          *Live.CFASlot < *Row.StackOffset ||
          *Live.CFASlot > -int(kRegisterBytes))
        return std::nullopt;
      const uint64_t Offset =
          uint64_t(*Live.CFASlot) - uint64_t(*Row.StackOffset);
      if (!rangeInBounds(Offset, kRegisterBytes, ActiveStack.size()))
        return std::nullopt;
      LoadedPC = readLE<va_t>(ActiveStack.data() + Offset);
    }
    if (LoadedPC < LoadedFrameStart ||
        LoadedPC - LoadedFrameStart >= Range.size())
      return std::nullopt;
    const auto PC = Range.Begin + (LoadedPC - LoadedFrameStart);
    if (!llvm::binary_search(Live.SigningPCs, PC))
      return std::nullopt;
    Signing = AArch64ReturnAddressState{AArch64RASigningKind::SPAndPC, Live.Key,
                                        AArch64RARecipe::NonHintPAuthLR, PC};
  } else if (Row.Signing.Status != AArch64RAQueryStatus::Known || !Signing) {
    return std::nullopt;
  }
  if ((Row.CFARegister != kSP && Row.CFARegister != kFP) ||
      Row.CodeOffset >= Range.size() ||
      !std::in_range<ptrdiff_t>(Row.CFAOffset))
    return std::nullopt;
  AArch64SystemCallerPlan Plan;
  auto &Frame = Plan.Frame;
  Frame.CFAFromFP = Row.CFARegister == kFP;
  Frame.CFAOffset = Row.CFAOffset;
  for (unsigned R = NDArm64eFirstPreservedGPR; R <= kLR; ++R) {
    const auto &Rule = Row.Registers[R];
    if (Rule.Location == AArch64UnwindRegister::SameValue)
      continue;
    if (Rule.Location != AArch64UnwindRegister::AtCFA ||
        !std::in_range<ptrdiff_t>(Rule.Offset))
      return std::nullopt;
    if (R == kLR) {
      Frame.SavedLR = true;
      Frame.LROffset = Rule.Offset;
    } else if (R == kFP) {
      Frame.SavedFP = true;
      Frame.FPOffset = Rule.Offset;
    } else {
      Plan.Saved[Plan.Count++] = {R, static_cast<ptrdiff_t>(Rule.Offset)};
    }
  }
  auto &Vectors = Plan.Vectors;
  Vectors.Complete = true;
  for (unsigned D = 0; D < NDArm64ePreservedDCount; ++D) {
    const auto &Low = Row.Registers[kFirstDSlot + D];
    const auto &High = Row.Registers[kFirstHighSlot + D];
    if (Low.Location == AArch64UnwindRegister::AtCFA &&
        std::in_range<ptrdiff_t>(Low.Offset)) {
      Vectors.LowMask |= 1u << D;
      Vectors.LowOffsets[D] = Low.Offset;
    } else if (Low.Location != AArch64UnwindRegister::SameValue) {
      Vectors.Complete = false;
    }
    if (High.Location == AArch64UnwindRegister::AtCFA &&
        std::in_range<ptrdiff_t>(High.Offset)) {
      Vectors.HighMask |= 1u << D;
      Vectors.HighOffsets[D] = High.Offset;
    }
  }
  const auto &State = *Signing;
  const bool B = State.Key == AArch64RAKey::B;
  switch (State.Kind) {
  case AArch64RASigningKind::Unsigned:
    Frame.Signing = NDArm64eUnsigned;
    break;
  case AArch64RASigningKind::SP:
    Frame.Signing = B ? NDArm64eSignedIBWithCFA : NDArm64eSignedIAWithCFA;
    break;
  case AArch64RASigningKind::SPAndPC: {
    if (!State.SigningPC || *State.SigningPC < Range.Begin)
      return std::nullopt;
    const uint64_t Offset = *State.SigningPC - Range.Begin;
    if (Offset >= Range.size() || LoadedFrameStart > UINTPTR_MAX ||
        Offset > UINTPTR_MAX - LoadedFrameStart)
      return std::nullopt;
    Frame.SigningPC = LoadedFrameStart + Offset;
    if (State.Recipe == AArch64RARecipe::HintPACM)
      Frame.Signing =
          B ? NDArm64eSignedIBWithCFAPACM : NDArm64eSignedIAWithCFAPACM;
    else
      Frame.Signing = B ? NDArm64eSignedIBWithCFAPC : NDArm64eSignedIAWithCFAPC;
    break;
  }
  }
  return Plan;
}

std::optional<NDDarwinArm64eExceptionSite>
prepareDarwinArm64eExceptionSite(const BinaryImage &Image,
                                 const ExceptionFunction &Function,
                                 llvm::ArrayRef<AArch64RecoveredUnwindRow> Rows,
                                 va_t PC, va_t LoadedFrameStart) {
  const auto Range = Function.CodeRange;
  constexpr auto Width = neverd::aarch64::kInsnSize;
  if (!Image.isArm64e() || Rows.empty() || Rows.front().CodeOffset ||
      !Range.contains(PC) || PC % Width || LoadedFrameStart % Width ||
      Range.size() > UINTPTR_MAX - LoadedFrameStart)
    return std::nullopt;
  const auto &Row = aarch64UnwindRowAt(Rows, PC - Range.Begin);
  auto Plan = prepareDarwinArm64eSystemCaller(Row, Range, LoadedFrameStart);
  if (!Plan)
    return std::nullopt;
  if (Row.IsForwardingEntry) {
    if (Row.CodeOffset != PC - Range.Begin || Range.End - PC < Width)
      return std::nullopt;
    const va_t Begin = LoadedFrameStart + Row.CodeOffset;
    return NDDarwinArm64eExceptionSite{Begin, Begin + Width, false, 0};
  }
  const auto *Next = &Row + 1;
  auto Begin = Range.Begin + Row.CodeOffset;
  auto End = Next == Rows.end() ? Range.End : Range.Begin + Next->CodeOffset;
  bool AtCall = false;
  va_t Return = 0;
  if (!Function.describesUnwindOnly()) {
    if (Function.ParseStatus != ExceptionParseStatus::Complete ||
        !Function.Itanium || !Function.Itanium->IsCallSiteAddressForm ||
        !hasDarwinCallSitePersonality(Function.Personality))
      return std::nullopt;
    bool RetainsCaller = Plan->Frame.SavedLR;
    if (!RetainsCaller && Function.Dwarf) {
      // The bridge restores a live LR as a separate DWARF register. Admit it
      // only when the system's actual row uses that LR and the same CFA.
      // An inferred interrupt row alone cannot repair synchronous metadata.
      const auto &FDE = *Function.Dwarf;
      const auto *CIE = Image.ExceptionMetadata.findCIE(FDE.CIESectionOffset);
      if (!CIE || !CIE->UsesArm64eReturnAddressABI ||
          CIE->ReturnAddressRegister != kLR || CIE->IsSignalFrame)
        return std::nullopt;
      auto Declared = frameRows(*CIE, FDE, kMaxInstructions, true);
      if (!Declared) {
        llvm::consumeError(Declared.takeError());
        return std::nullopt;
      }
      for (auto Offset : {PC - Range.Begin, PC - Range.Begin + Width}) {
        const auto &System = std::prev(Declared->upper_bound(Offset))->second;
        RetainsCaller =
            System.CFARegister == Row.CFARegister &&
            System.CFAOffset == Row.CFAOffset &&
            System.Registers[kLR].Location == AArch64UnwindRegister::SameValue;
        if (!RetainsCaller)
          break;
      }
    } else if (!RetainsCaller && Function.Compact) {
      // Darwin's frameless consumer retains LR and adds the encoded size to
      // SP when no register pairs are present. Pair encodings instead restore
      // from different slots and adjust SP by the pair bytes; publication
      // uses indexed DWARF for those bodies. Do not infer that system recipe
      // from the normalized compact slots or an interrupted prologue.
      const auto &Compact = *Function.Compact;
      RetainsCaller =
          Compact.Kind == CompactUnwindKind::FramelessImmediate &&
          Compact.HasStackSize &&
          !(Compact.NativeEncoding & macho_unwind::kARM64RegisterPairsMask) &&
          Row.CFARegister == kSP && Row.CFAOffset == Compact.StackSize;
      for (unsigned R = NDArm64eFirstPreservedGPR;
           RetainsCaller && R < kFirstHighSlot; ++R)
        if (R != kSP)
          RetainsCaller =
              Row.Registers[R].Location == AArch64UnwindRegister::SameValue;
    }
    const auto &Sites = Function.Itanium->CallSites;
    const auto Lookup = [&](va_t At) {
      return llvm::find_if(
          Sites, [&](const auto &S) { return S.GuardedRange.contains(At); });
    };
    const auto Initial = Lookup(PC);
    auto Protected = Sites.end();
    bool PreservesLiveFrame = false;
    auto At = PC;
    Decoder Decode;
    if (!Decode.init(Image))
      return std::nullopt;
    llvm::SmallDenseSet<va_t, 8> Visited;
    for (;;) {
      const auto Site = Lookup(At);
      if (Site != Sites.end() && !Range.contains(Site->GuardedRange))
        return std::nullopt;
      if (Site != Sites.end() && Site->LandingPadVA) {
        if (!RetainsCaller || !Range.contains(Site->LandingPadVA) ||
            (Protected != Sites.end() && Protected != Site))
          return std::nullopt;
        Protected = Site;
      } else if (Protected != Sites.end()) {
        break;
      }
      const auto *Code = Image.readVA(At, Width);
      DecodedInsn I{};
      if (!Code || Decode.decodeOne(Code, Width, At, I) != int(Width) ||
          !I.Raw || !I.Raw->detail)
        return std::nullopt;
      if (At == PC)
        PreservesLiveFrame = preservesLiveFrame(Decode, I);
      if (cs_insn_group(Decode.getHandle(), I.Raw, CS_GRP_CALL)) {
        // Outside a protected range the next call may belong to a newly
        // entered lexical scope. Only its own return edge, looping directly
        // back to it through transparent instructions, proves the same action.
        if (Site != Sites.end() && Site->LandingPadVA &&
            (Initial == Site || At + Width == PC) &&
            Site->GuardedRange.End - At >= Width && End - At >= Width) {
          AtCall = true;
          Begin = PC;
          End = PC + Width;
          if (At != PC)
            Return = LoadedFrameStart + (At - Range.Begin) + Width;
        }
        break;
      }
      if (!Plan->Frame.SavedLR || !Visited.insert(At).second ||
          Visited.size() >= kMaxInstructions)
        break;
      va_t NextPC;
      const auto &D = I.Raw->detail->aarch64;
      if (I.Id == AARCH64_INS_B && D.op_count == 1 &&
          D.operands[0].type == AARCH64_OP_IMM &&
          (D.cc == AArch64CC_Invalid || D.cc == AArch64CC_AL))
        NextPC = D.operands[0].imm;
      else if (isTransparentCallSetup(I, Row))
        NextPC = At + Width;
      else
        break;
      if (NextPC < Begin || NextPC >= End || NextPC % Width)
        break;
      At = NextPC;
    }
    // An explicitly guarded non-call instruction can supply its own virtual
    // return edge. The complete recovery row must remain unchanged at that
    // edge: the throw thunk replaces the instruction without executing it.
    // In particular, do not skip a stack adjustment, spill or signing change.
    if (!AtCall && PreservesLiveFrame && Initial != Sites.end() &&
        Initial->LandingPadVA && RetainsCaller &&
        Initial->GuardedRange.End - PC >= Width && End - PC > Width) {
      AtCall = true;
      Begin = PC;
      End = PC + Width;
    }
    if (!AtCall) {
      if (Initial == Sites.end() || Initial->LandingPadVA)
        return std::nullopt;
      // Only the queried instruction was considered for forwarding. An
      // adjacent PC may have its own proved path to a protected call.
      Begin = PC;
      End = PC + Width;
    }
  }
  if (!AtCall && !Plan->Vectors.Complete)
    return std::nullopt;
  return NDDarwinArm64eExceptionSite{LoadedFrameStart + (Begin - Range.Begin),
                                     LoadedFrameStart + (End - Range.Begin),
                                     AtCall, Return};
}

AArch64AnalyzedUnwindSigning
analyzeAArch64UnwindSigning(const BinaryImage &Image,
                            const ExceptionFunction &Function, va_t PC,
                            const AArch64UnwindRecoveryLimits &Limits) {
  AArch64AnalyzedUnwindSigning Result{
      queryAArch64UnwindSigning(Image, Function, PC), {}};
  if (isForwardingEntry(Image, Function, PC)) {
    Result.InstructionStateAtPC =
        forwardingRow(PC - Function.CodeRange.Begin).Signing;
    return Result;
  }
  if (!implicitProfile(Image, Function, Result.Metadata))
    return Result;
  using Status = dwarf_eh::AArch64RAQueryStatus;
  if (PC % neverd::aarch64::kInsnSize) {
    Result.InstructionStateAtPC = {Status::Unsupported, {}, kUnaligned};
    return Result;
  }
  auto Rows = recoverDarwinAArch64Unwind(Image, Function, Limits);
  if (Rows) {
    Result.InstructionStateAtPC =
        aarch64UnwindRowAt(*Rows, PC - Function.CodeRange.Begin).Signing;
  } else {
    llvm::handleAllErrors(Rows.takeError(), [&](const RecoveryError &E) {
      Result.InstructionStateAtPC = E.Result;
    });
  }
  return Result;
}

} // namespace neverd
