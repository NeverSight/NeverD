//===- HighVaStartForwarder.cpp - A va_list built only to pass it on ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A System V x86-64 variadic function saves its argument registers to a
/// register save area and builds a va_list over it and its incoming stack
/// arguments.  Where it does nothing with them but pass the va_list's address
/// to parameters that take a va_list (`error(fmt, ...)` calling
/// `verror(fmt, va)`; MedFunc::VaListCalls), C says the same with `va_start`
/// on a `va_list` of its own: the C writer prints the function as
/// `T f(named, ...)`, and each call of it with the arguments its caller
/// passes.  Anything else the body does with the save area, the va_list or
/// the overflow homes keeps the function as it is.
///
//===----------------------------------------------------------------------===//

#include "HighFrameAddress.h"

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/HighSourceFlow.h"
#include "neverd/ir/high/MedToHigh.h"

#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <set>

namespace neverd {
namespace {

constexpr int64_t kVaListBytes = HighFunc::VaStartForwarder::VaListBytes;
constexpr int64_t kSaveAreaBytes = HighFunc::VaStartForwarder::SaveAreaBytes;

/// \p E without the conversions a spill puts around the parameter it saves:
/// a vector register's double is stored as its bits, widened to the slot,
/// and a parameter narrower than its register reads as its low bytes.
const HighExpr *spilledValue(const HighExpr *E) {
  for (unsigned Depth = 0;
       E &&
       Depth <
           ::neverd::limits::ir::kHighVaStartForwarderSpilledValueDepthLimit;
       ++Depth) {
    if ((E->Kind == ExprKind::Cast || E->Kind == ExprKind::BitCast ||
         (E->Kind == ExprKind::UnaryOp && E->Op == NdOp::INT_ZEXT)) &&
        E->Operands.size() == 1) {
      E = E->Operands[0].get();
      continue;
    }
    if (E->Kind == ExprKind::BinOp && E->Op == NdOp::SUBBYTES &&
        E->Operands.size() == 2 && E->Operands[1] &&
        E->Operands[1]->Kind == ExprKind::Const &&
        E->Operands[1]->ConstVal == 0) {
      E = E->Operands[0].get();
      continue;
    }
    return E;
  }
  return nullptr;
}

/// An atomic update yields the old word, like a load. With only constant
/// data operands it cannot store a frame pointer. The access itself stays
/// in the function, including a locked add of zero used as a fence.
bool constantAtomicUpdate(const HighExpr &E) {
  if (E.Kind != ExprKind::BinOp ||
      (E.Op != NdOp::ATOMIC_ADD && E.Op != NdOp::ATOMIC_XCHG &&
       E.Op != NdOp::ATOMIC_CMPXCHG) ||
      E.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      E.Operands.size() != (E.Op == NdOp::ATOMIC_CMPXCHG ? 3u : 2u) ||
      !E.Operands.front() || !E.Type || E.Type->Kind != NdTypeKind::Int ||
      !E.Type->Size)
    return false;
  return std::all_of(
      E.Operands.begin() + 1, E.Operands.end(), [&](const ExprPtr &Value) {
        return Value && Value->Kind == ExprKind::Const && Value->Type &&
               Value->Type->Kind == NdTypeKind::Int &&
               Value->Type->Size == E.Type->Size;
      });
}

/// A forwarder may put a pointer to a local buffer in the first word of
/// the output record it passes alongside the va_list. Require the record
/// below both reserved areas and the buffer above both. No access in the
/// forwarder may reload or partially overwrite that pointer.
bool passesLocalBuffer(
    const HighFunc &Func, const HighStmt &Store, va_t Site, unsigned Word,
    llvm::function_ref<std::optional<int64_t>(const ExprPtr &)> Offset,
    size_t &Budget) {
  if (Func.FrameSize <= 0 || Store.Kind != StmtKind::Store ||
      Store.ObservedStore || Store.MemoryOrdering != NdMemoryOrdering::None ||
      Store.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
      !Store.StoreVal || !Store.StoreVal->Type ||
      Store.StoreVal->Type->Size != Word)
    return false;
  const auto Home = Offset(Store.StoreAddr);
  const auto Buffer = Offset(Store.StoreVal);
  const int64_t List = *Func.VaListDisplacement;
  const int64_t Save = *Func.VaRegisterSaveArea;
  if (!Home || !Buffer || *Home < -Func.FrameSize || *Home >= 0 ||
      *Home + Word > std::min(List, Save) || *Buffer >= 0 ||
      *Buffer < std::max(List + kVaListBytes, Save + kSaveAreaBytes))
    return false;

  const auto Separate = [&](const ExprPtr &Address, const TypeRef &Type) {
    const auto At = Offset(Address);
    return At && Type && Type->Size &&
           (*At >= *Home + Word ||
            (*At < *Home && Type->Size <= static_cast<uint64_t>(*Home - *At)));
  };
  bool Valid = true, Passed = false;
  llvm::SmallVector<const HighExpr *> Work;
  const auto Add = [&](const ExprPtr &E) { Work.push_back(E.get()); };
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (!Valid)
      return;
    if (&S != &Store && S.Kind == StmtKind::Store &&
        (!S.StoreVal || !Separate(S.StoreAddr, S.StoreVal->Type))) {
      Valid = false;
      return;
    }
    forEachExpr(S, Add);
    while (Valid && !Work.empty()) {
      if (!Budget) {
        Valid = false;
        return;
      }
      --Budget;
      const HighExpr *E = Work.pop_back_val();
      if (E->Kind == ExprKind::Load) {
        Valid = E->Operands.size() == 1 && Separate(E->Operands[0], E->Type);
      } else if (constantAtomicUpdate(*E)) {
        Valid = Separate(E->Operands[0], E->Type);
      } else if (E->Kind == ExprKind::Var || E->Kind == ExprKind::Phi) {
        Valid = E->Var.Kind != MedVar::Stack;
      } else if (E->Kind == ExprKind::Call &&
                 E->IntrinsicId != Intrinsic::RequireAligned) {
        Valid = !Passed && E->CallSiteAddr == Site &&
                std::any_of(
                    E->Operands.begin(), E->Operands.end(),
                    [&](const ExprPtr &Arg) { return Offset(Arg) == Home; });
        Passed = true;
      }
      E->forEachChildExpr(Add);
    }
  });
  return Valid && Passed && Budget;
}

} // namespace

const HighStmt *variadicIntegerRegisterSave(const HighFunc &Func,
                                            Arch Architecture, size_t Index) {
  if (Architecture != Arch::X64 || !Func.IsVariadic ||
      !Func.VaRegisterSaveArea || *Func.VaRegisterSaveArea > -kSaveAreaBytes ||
      Func.VaNamedIntegerRegisters < 0 ||
      Index < static_cast<size_t>(Func.VaNamedIntegerRegisters) ||
      Index >= Func.Params.size())
    return nullptr;
  const auto &TRI = getTargetRegInfo(Architecture);
  if (Index >= TRI.IntParamRegs.size())
    return nullptr;
  for (size_t I = 0; I <= Index; ++I)
    if (Func.Params[I].RegOff != TRI.IntParamRegs[I])
      return nullptr;
  const int64_t Slot =
      *Func.VaRegisterSaveArea + static_cast<int64_t>(Index) * TRI.PointerSize;
  // Only the straight-line prologue can prove this spill. Track its entry
  // stack adjustments in order, so an overwritten base proves no address.
  size_t Budget = limits::ir::kHighVaStartForwarderAddressBudget;
  std::map<HighSourceLocalIdentity, int64_t> Offsets;
  auto Offset = [&](const ExprPtr &Address) {
    return high_detail::frameAddressOffsetFrom(
        Address, Func, Architecture, Budget, 0,
        [&](const MedVar &V, unsigned) -> std::optional<int64_t> {
          const auto It = Offsets.find(highSourceLocalIdentity(V));
          return It != Offsets.end() ? std::optional(It->second) : std::nullopt;
        });
  };
  for (const HighStmt &S : Func.Body) {
    if (S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind == ExprKind::Var &&
        (S.Dst->Var.Kind == MedVar::Reg || S.Dst->Var.Kind == MedVar::Temp)) {
      const auto Key = highSourceLocalIdentity(S.Dst->Var);
      if (auto At = Offset(S.Val))
        Offsets[Key] = *At;
      else
        Offsets.erase(Key);
      continue;
    }
    if (S.Kind != StmtKind::Store)
      break;
    const auto &V = S.StoreVal;
    if (V && V->Kind == ExprKind::Var && V->Var.Kind == MedVar::Param &&
        V->Var.Id == static_cast<int>(Index) && V->Type &&
        V->Type->Size == TRI.PointerSize && !S.ObservedStore &&
        S.MemoryOrdering == NdMemoryOrdering::None &&
        S.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
        Offset(S.StoreAddr) == Slot)
      return &S;
  }
  return nullptr;
}

void recognizeVaStartForwarder(HighFunc &Func, Arch Architecture) {
  Func.VaStart.reset();
  if (Architecture != Arch::X64 || !Func.IsVariadic ||
      !Func.VaListDisplacement || !Func.VaRegisterSaveArea ||
      Func.VaNamedIntegerRegisters < 1)
    return;
  const auto &TRI = getTargetRegInfo(Architecture);
  const unsigned Named = static_cast<unsigned>(Func.VaNamedIntegerRegisters);
  // The named parameters are the first integer argument registers, in order.
  if (Named > TRI.IntParamRegs.size() || Func.Params.size() < Named)
    return;
  for (size_t I = 0; I < Named; ++I)
    if (Func.Params[I].RegOff != TRI.IntParamRegs[I])
      return;
  const int64_t VaList = *Func.VaListDisplacement;
  const int64_t SaveArea = *Func.VaRegisterSaveArea;
  if (VaList > -kVaListBytes || SaveArea > -kSaveAreaBytes)
    return;
  const auto InVaList = [&](int64_t At) {
    return At >= VaList && At < VaList + kVaListBytes;
  };
  const auto InSaveArea = [&](int64_t At) {
    return At >= SaveArea && At < SaveArea + kSaveAreaBytes;
  };
  // The return address and the stack arguments past it, which hold the
  // overflow a va_arg walk would read.
  const auto Incoming = [](int64_t At) { return At >= 0; };
  const auto Reserved = [&](int64_t At) {
    return InVaList(At) || InSaveArea(At) || Incoming(At);
  };
  // A wider access can begin in a local and end inside va_start's storage.
  const auto TouchesReserved = [&](int64_t At, const TypeRef &Type) {
    if (!Type || !Type->Size || Reserved(At))
      return true;
    const auto Crosses = [&](int64_t Start) {
      return At < Start &&
             static_cast<uint64_t>(Start) - static_cast<uint64_t>(At) <
                 Type->Size;
    };
    return Crosses(VaList) || Crosses(SaveArea) || Crosses(0);
  };
  // A parameter reads as its slot in Func.Params.
  const auto ParamPosition = [&](const HighExpr *E) -> std::optional<size_t> {
    if (!E || (E->Kind != ExprKind::Var && E->Kind != ExprKind::Phi) ||
        E->Var.Kind != MedVar::Param || E->Var.Id < 0)
      return std::nullopt;
    return static_cast<size_t>(E->Var.Id);
  };

  // A local assigned once a frame address holds it at every use.
  std::map<HighSourceLocalIdentity, unsigned> Definitions;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (S.Dst && (S.Dst->Kind == ExprKind::Var || S.Dst->Kind == ExprKind::Phi))
      ++Definitions[highSourceLocalIdentity(S.Dst->Var)];
  });
  // An unnamed register used only for its prologue spill may have no
  // parameter in HighIR. Version zero can also name a local definition.
  const auto IncomingInteger = [&](const HighExpr &E) -> std::optional<size_t> {
    if (E.Kind != ExprKind::Var || E.Var.Kind != MedVar::Reg ||
        E.Var.SSAVer != 0 || E.Var.RenameTag >= 0 ||
        Definitions.count(highSourceLocalIdentity(E.Var)))
      return std::nullopt;
    for (size_t I = Named; I < TRI.IntParamRegs.size(); ++I)
      if (E.Var.RegOff == TRI.IntParamRegs[I])
        return I;
    return std::nullopt;
  };
  // Every local whose value derives from the entry stack pointer.  Each must
  // hold one address, or an access through it could reach the areas this
  // proof does not see.
  const auto &EntrySp = [&](const HighExpr &E) {
    return (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi) &&
           isSyntheticEntryStackPointer(E.Var, Func, Architecture);
  };
  std::set<HighSourceLocalIdentity> FrameLocals;
  // Whether \p E's value may be a frame address: one computed from the entry
  // stack pointer, not one read from memory or returned by a call.
  std::function<bool(const HighExpr &, unsigned)> FrameValue = [&](const HighExpr
                                                                       &E,
                                                                   unsigned
                                                                       Depth) {
    if (Depth >
        ::neverd::limits::ir::
            kHighVaStartForwarderRecognizeVaStartForwarderFrameValueDepthLimit)
      return true;
    if (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi)
      return EntrySp(E) || FrameLocals.count(highSourceLocalIdentity(E.Var));
    if (constantAtomicUpdate(E))
      return false;
    if (E.Kind != ExprKind::BinOp && E.Kind != ExprKind::UnaryOp &&
        E.Kind != ExprKind::Cast && E.Kind != ExprKind::BitCast)
      return false;
    for (const ExprPtr &Operand : E.Operands)
      if (Operand && FrameValue(*Operand, Depth + 1))
        return true;
    return false;
  };
  for (bool Grew = true; Grew;) {
    Grew = false;
    walkStmts(Func.Body, [&](const HighStmt &S) {
      if (S.Kind == StmtKind::Assign && S.Dst && S.Val &&
          (S.Dst->Kind == ExprKind::Var || S.Dst->Kind == ExprKind::Phi) &&
          FrameValue(*S.Val, 0) &&
          FrameLocals.insert(highSourceLocalIdentity(S.Dst->Var)).second)
        Grew = true;
    });
  }
  for (const HighSourceLocalIdentity &Local : FrameLocals)
    if (Definitions[Local] != 1)
      return;
  std::map<HighSourceLocalIdentity, ExprPtr> Aliases;
  size_t Budget = ::neverd::limits::ir::kHighVaStartForwarderAddressBudget;
  const auto Alias = [&](const MedVar &V) -> ExprPtr {
    const auto It = Aliases.find(highSourceLocalIdentity(V));
    return It == Aliases.end() ? nullptr : It->second;
  };
  const auto Offset = [&](const ExprPtr &E) {
    return high_detail::frameAddressOffset(E, Func, Architecture, Budget, 0,
                                           Alias);
  };
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Assign && S.Dst && S.Val &&
        (S.Dst->Kind == ExprKind::Var || S.Dst->Kind == ExprKind::Phi) &&
        S.Dst->Var.Kind != MedVar::Stack &&
        S.Dst->Var.Size == TRI.PointerSize &&
        Definitions[highSourceLocalIdentity(S.Dst->Var)] == 1 && Offset(S.Val))
      Aliases.emplace(highSourceLocalIdentity(S.Dst->Var), S.Val);
  });

  bool Valid = true;
  std::set<std::pair<va_t, unsigned>> Passes, Junk;
  // An expression outside va_start's own stores: it may pass the va_list's
  // address to a call, and nothing else of the three areas or of the saved
  // parameters.
  std::function<void(const ExprPtr &)> Check = [&](const ExprPtr &E) {
    if (!E || !Valid)
      return;
    if (const auto Position = ParamPosition(E.get())) {
      if (*Position >= Named)
        Valid = false;
      return;
    }
    if (IncomingInteger(*E)) {
      Valid = false;
      return;
    }
    if (E->Kind == ExprKind::Load || constantAtomicUpdate(*E)) {
      if (E->Kind == ExprKind::Load &&
          (E->Operands.size() != 1 || !E->Operands[0])) {
        Valid = false;
        return;
      }
      const auto At = Offset(E->Operands[0]);
      if (At ? TouchesReserved(*At, E->Type) : FrameValue(*E->Operands[0], 0)) {
        Valid = false;
        return;
      }
    } else if (E->Kind == ExprKind::Call) {
      for (size_t I = 0; I < E->Operands.size(); ++I) {
        const auto At = Offset(E->Operands[I]);
        if (!At || !Reserved(*At)) {
          Check(E->Operands[I]);
          continue;
        }
        // The C writer finds the operand by its call's address.
        if (!E->CallSiteAddr) {
          Valid = false;
          return;
        }
        // C's va_list goes only to a parameter that takes one.  Another
        // takes the frame's bytes, which C then has no object for: a buffer
        // the compiler placed where the list was once va_end was past.
        const auto Taken = Func.VaListCalls.find(E->CallSiteAddr);
        const bool Marked = *At == VaList && Taken != Func.VaListCalls.end();
        if (Marked && !Taken->second) {
          Valid = false;
          return;
        }
        (Marked ? Passes : Junk)
            .emplace(E->CallSiteAddr, static_cast<unsigned>(I));
      }
      Check(E->IndirectTarget);
      return;
    } else if (const auto At = Offset(E)) {
      if (Reserved(*At))
        Valid = false;
      return;
    } else if (FrameValue(*E, 0)) {
      // A frame address computed some other way may reach the areas.
      Valid = false;
      return;
    }
    for (const ExprPtr &Operand : E->Operands)
      Check(Operand);
    Check(E->IndirectTarget);
  };
  // MedIR located the list from its initial fields. Later writes to the
  // same bytes need not be initializers. Only the expected offsets and
  // pointers are represented by a C va_start over named integer registers.
  const auto ListField = [&](int64_t Field, const ExprPtr &Value) {
    if (!Value->Type)
      return false;
    const uint64_t GP = Named * limits::kX64VaGpOffsetStep;
    constexpr uint64_t FP = limits::kX64VaFpOffsetMin;
    if (Value->Kind == ExprKind::Const) {
      if (Value->Type->Size == sizeof(uint32_t))
        return (Field == 0 && Value->ConstVal == GP) ||
               (Field == sizeof(uint32_t) && Value->ConstVal == FP);
      return Field == 0 && Value->Type->Size == sizeof(uint64_t) &&
             Value->ConstVal == ((FP << 32) | GP);
    }
    if (Field == TRI.PointerSize) {
      const auto Layout = TRI.integerArgumentLayout(false);
      return Offset(Value) == Layout.EntryStackBase - Layout.CallStackBase;
    }
    return Field == 2 * TRI.PointerSize && Offset(Value) == SaveArea;
  };
  // Whether \p S is one of va_start's own stores: a field of the va_list, a
  // parameter saved to the register save area, or an overflow parameter
  // homed above the return address, or an alignment check of a save slot.
  const auto VaStartStore = [&](const HighStmt &S) {
    ExprPtr Address, Value;
    if (S.Kind == StmtKind::Store) {
      Address = S.StoreAddr;
      Value = S.StoreVal;
    } else if (S.Kind == StmtKind::Assign && S.Dst &&
               S.Dst->Kind == ExprKind::Load && S.Dst->Operands.size() == 1) {
      Address = S.Dst->Operands[0];
      Value = S.Val;
    } else if (S.Kind == StmtKind::Call && S.CallExpr &&
               S.CallExpr->IntrinsicId == Intrinsic::RequireAligned &&
               !S.CallExpr->Operands.empty()) {
      const auto At = Offset(S.CallExpr->Operands[0]);
      return At && InSaveArea(*At);
    }
    if (!Address || !Value)
      return false;
    const auto At = Offset(Address);
    if (!At)
      return false;
    if (!Reserved(*At)) {
      if (TouchesReserved(*At, Value->Type))
        Valid = false;
      return false;
    }
    if (S.ObservedStore || S.MemoryOrdering != NdMemoryOrdering::None ||
        S.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        (S.Kind == StmtKind::Assign &&
         (S.Dst->MemoryOrdering != NdMemoryOrdering::None ||
          S.Dst->MemoryAddressSpace != NdMemoryAddressSpace::Default)))
      return false;
    if (InVaList(*At))
      return ListField(*At - VaList, Value);
    if (InSaveArea(*At)) {
      if (const auto Position = IncomingInteger(*Value)) {
        // An unbound register stands for an argument only in its own
        // pointer-wide System V save slot, never at another displacement.
        return S.Kind == StmtKind::Store && Value->Type &&
               Value->Type->Size == TRI.PointerSize &&
               Value->Var.Size == TRI.PointerSize &&
               static_cast<uint64_t>(*At - SaveArea) ==
                   *Position * limits::kX64VaGpOffsetStep;
      }
    }
    if (InSaveArea(*At) || Incoming(*At)) {
      const auto Position = ParamPosition(spilledValue(Value.get()));
      return Position && *Position >= Named;
    }
    return false;
  };
  const HighStmt *BufferStore = nullptr;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (!Valid)
      return;
    // A frame alias's own assignment names its address; its uses count.
    if (S.Kind == StmtKind::Assign && S.Dst &&
        (S.Dst->Kind == ExprKind::Var || S.Dst->Kind == ExprKind::Phi) &&
        Aliases.count(highSourceLocalIdentity(S.Dst->Var)))
      return;
    if (VaStartStore(S))
      return;
    // A frame address stored to memory could come back through a load the
    // proof cannot follow. Check a single local buffer separately.
    const ExprPtr &Stored =
        S.Kind == StmtKind::Store ? S.StoreVal
        : S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind == ExprKind::Load
            ? S.Val
            : nullptr;
    if (Stored && FrameValue(*Stored, 0)) {
      if (BufferStore) {
        Valid = false;
        return;
      }
      BufferStore = &S;
    }
    forEachExpr(S, Check);
  });
  if (!Valid || !Budget)
    return;
  if (BufferStore &&
      (Passes.size() != 1 || !Junk.empty() ||
       !passesLocalBuffer(Func, *BufferStore, Passes.begin()->first,
                          TRI.PointerSize, Offset, Budget)))
    return;
  Func.VaStart = HighFunc::VaStartForwarder{VaList, SaveArea, Named,
                                            std::move(Passes), std::move(Junk)};
}

} // namespace neverd
