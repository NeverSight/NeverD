//===- RegistrationProcessEffects.cpp - Original PE32 import effects ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Check the application stores, physical external arguments and format bytes
/// on which an already bound import depends. No callee result is inferred.
//===----------------------------------------------------------------------===//
#include "RegistrationProcessEffects.h"

#include "RegistrationABIPrivate.h"
#include "RegistrationCRTFrame.h"
#include "RegistrationJumpCapture.h"
#include "RegistrationJumpRuntime.h"
#include "RegistrationProcessFrames.h"
#include "RegistrationProcessStorage.h"

#include "neverd/Limits.h"
#include "neverd/loader/COFF/COFFRegistrationEH.h"
#include "neverd/loader/COFF/PEProcessEntry.h"
#include "neverd/loader/COFF/RuntimeProviders.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/ReadOnlyBytes.h"
#include "neverd/loader/ReadOnlyBytesScope.h"
#include "neverd/loader/RegistrationScopeGraph.h"
#include "neverd/support/BinaryEncoding.h"

namespace neverd::registration_state {
namespace {
using FrameCell = std::pair<va_t, int64_t>;
bool overlap(int64_t A, unsigned W, int64_t B, unsigned V) {
  return A < B + V && B < A + W;
}
class ProcessWrites {
  const BinaryImage &Image;
  const PE32ProcessGraph &Graph;
  const PE32ProcessFrames &Frames;
  const StdioProcessStart &Start;
  const StdioInvocation &First;
  va_t Wrapper;
  size_t &Work;
  ProcessPointerOrigins Origins;
  std::map<va_t, unsigned> ImageWrites;
  std::set<std::pair<va_t, va_t>> ThrowTypes;
  std::set<std::tuple<va_t, int64_t, unsigned>> Direct, Indirect;
  struct CaptureSites {
    std::set<va_t> Inputs;
    std::set<va_t> Calls;
  };
  std::map<FrameCell, CaptureSites> Buffers;
  std::set<FrameCell> Resumed;
  std::map<va_t, int32_t> LocalUnwinds;
  std::map<va_t, int32_t> HighestCall;
  bool charge(size_t N) { return registration_abi::chargeCalleeWork(Work, N); }
  std::optional<ProcessPointer> arg(va_t PC, int Offset) {
    const auto P = Origins.argumentAt(PC, Offset);
    return P && P->size() == 1 ? std::optional<ProcessPointer>{*P->begin()}
                               : std::nullopt;
  }
  bool number(va_t PC, int Offset, uint32_t V) {
    return arg(PC, Offset) == ProcessPointer{ProcessPointer::Scalar, 0, V};
  }
  const PE32ProcessInstruction *prev(va_t &PC) const {
    const auto &N = Graph.Code.at(PC);
    const auto Entries = Graph.Callbacks.find(N.Owner);
    if (PC == N.Owner || N.Predecessors.size() != 1 ||
        (Entries != Graph.Callbacks.end() && Entries->second.contains(PC)))
      return nullptr;
    const auto P = N.Predecessors.front();
    const auto &Node = Graph.Code.at(P);
    if (P + Node.Size != PC || Node.Successors.size() != 1)
      return nullptr;
    PC = P;
    return &Node;
  }
  bool localObject(const ProcessPointer &P, unsigned Width) const {
    const auto Top = HighestCall.find(P.Owner);
    return P.Storage == ProcessPointer::Frame &&
           Frames.privateObject(P.Owner, P.Offset, Width) &&
           (Top == HighestCall.end() || P.Offset >= Top->second);
  }
  bool record(va_t PC, const PE32ProcessInstruction &N, const cs_x86_op &Op) {
    if (Op.mem.segment || Op.mem.base == X86_REG_ESP)
      return true; // Control and temporary stack stores are checked by Frames.
    if (Op.mem.base == X86_REG_EBP) {
      Direct.emplace(N.Owner, Op.mem.disp, Op.size);
      return true;
    }
    auto Values = Origins.address(PC, Op);
    if (!Values || !Op.size)
      return false;
    for (const auto &P : *Values) {
      if (!charge(1))
        return false;
      switch (P.Storage) {
      case ProcessPointer::Scalar:
        if (P.Offset != 0)
          return false;
        break;
      case ProcessPointer::CRTThreadWord:
        if (P.Offset != 0 || Op.size != 4)
          return false;
        break;
      case ProcessPointer::Image:
        if (!registration_abi::hasSEHCallbackImageMemory(Image, P.Offset,
                                                         Op.size, true, Work))
          return false;
        ImageWrites[P.Offset] =
            std::max<unsigned>(ImageWrites[P.Offset], Op.size);
        break;
      case ProcessPointer::Frame:
        if (!localObject(P, Op.size))
          return false;
        Indirect.emplace(P.Owner, P.Offset, Op.size);
        break;
      }
    }
    return true;
  }
  bool unchanged(va_t A, unsigned Width, bool SinceEntry) {
    if (!Width || A > UINT32_MAX - (Width - 1))
      return false;
    if (SinceEntry) {
      auto It = Start.WrittenBytes.lower_bound(A);
      if (It != Start.WrittenBytes.end() && *It < A + Width)
        return false;
    }
    for (const auto &[B, V] : ImageWrites)
      if (!charge(1) || overlap(A, Width, B, V))
        return false;
    return true;
  }
  struct Format {
    unsigned Size = 0, Words = 0;
  };
  bool inspectFormat(Format &F, llvm::ArrayRef<uint8_t> Bytes) {
    if (Bytes.size() != F.Size || !F.Size || Bytes.back() != 0 ||
        !charge(F.Size))
      return false;
    for (size_t I = 0; I + 1 < Bytes.size(); ++I) {
      if (!Bytes[I] || Bytes[I] >= 0x80)
        return false;
      if (Bytes[I] == '%') {
        if (I + 1 >= Bytes.size() - 1 || Bytes[++I] != 'd')
          return false;
        ++F.Words;
      }
    }
    return true;
  }
  bool formats() {
    const auto It = Graph.Callers.find(Wrapper);
    if (It == Graph.Callers.end() || It->second.empty() ||
        !unchanged(First.Forwarding.Options, 8, false))
      return false;
    auto Entry = coff_loader::PE32ProcessEntryData::open(
        Image, Work, limits::kMaxRegistrationEHStateWork);
    if (!Entry)
      return false;
    // MSVC commonly places adjacent format literals at DWORD alignment. A
    // single checked range shares their loader mapping and fixup inventory.
    std::map<va_t, Format> Strings;
    std::vector<std::pair<va_t, va_t>> Arguments;
    for (va_t Site : It->second) {
      auto PC = Site;
      const auto *Push = prev(PC);
      if (Graph.Code.at(Site).Id != X86_INS_CALL || !Push ||
          Push->Id != X86_INS_PUSH || Push->Operands.size() != 1 ||
          !Push->RelocatedImmediate || Push->Operands[0].type != X86_OP_IMM ||
          Push->Operands[0].size != 4)
        return false;
      const va_t A = uint32_t(Push->Operands[0].imm);
      Arguments.emplace_back(PC, A);
      auto [F, New] = Strings.try_emplace(A);
      if (!New)
        continue;
      unsigned Len = 0;
      for (; Len < limits::kMaxStringScanLen && A <= UINT32_MAX - Len; ++Len) {
        if (!charge(1))
          return false;
        const auto *Byte = Image.readVA(A + Len, 1);
        if (!Byte)
          return false;
        if (!*Byte)
          break;
      }
      if (Len == limits::kMaxStringScanLen || !unchanged(A, Len + 1, true))
        return false;
      F->second.Size = Len + 1;
    }
    for (auto Begin = Strings.begin(); Begin != Strings.end();) {
      auto End = std::next(Begin);
      va_t Limit = Begin->first + Begin->second.Size;
      while (End != Strings.end() && End->first <= (Limit + 3) / 4 * 4 &&
             End->first + End->second.Size - Begin->first <=
                 limits::loader::kMaxImageReadBytes) {
        Limit = std::max(Limit, End->first + End->second.Size);
        ++End;
      }
      const auto Group =
          Entry->read(Begin->first, uint32_t(Limit - Begin->first), Work,
                      limits::kMaxRegistrationEHStateWork);
      for (auto F = Begin; F != End; ++F) {
        if (Group) {
          if (!inspectFormat(F->second,
                             llvm::ArrayRef(*Group).slice(
                                 F->first - Begin->first, F->second.Size)))
            return false;
        } else {
          // Padding between separately valid objects may have its own fixup.
          const auto One = Entry->read(F->first, F->second.Size, Work,
                                       limits::kMaxRegistrationEHStateWork);
          if (!One || !inspectFormat(F->second, *One))
            return false;
        }
      }
      Begin = End;
    }
    for (auto [PC, A] : Arguments)
      for (unsigned J = 0; J < Strings.at(A).Words; ++J) {
        const auto *Value = prev(PC);
        if (!Value || Value->Id != X86_INS_PUSH ||
            Value->Operands.size() != 1 || Value->Operands[0].size != 4)
          return false;
      }
    return true;
  }

  bool unwind(va_t PC, const PE32ProcessInstruction &N, const Import &I) {
    auto *EH = Image.ExceptionMetadata.findFunction(N.Owner);
    if (!EH || !EH->Registration || EH->CodeRange.Begin != N.Owner)
      return false;
    if (I.Name == "_local_unwind2") {
      if (EH->Cxx || EH->Personality != ExceptionPersonality::ExceptHandler3 ||
          arg(PC, 0) != ProcessPointer{ProcessPointer::Frame, N.Owner, -16})
        return false;
      const auto Level = arg(PC, 4);
      if (!Level || Level->Storage != ProcessPointer::Scalar ||
          !isValidRegistrationScopeLevel(
              int32_t(Level->Offset), EH->Registration->Scopes.size(), false) ||
          !llvm::all_of(Frames.Points.at(PC),
                        [](const auto &At) { return At.Installed; }))
        return false;
      LocalUnwinds.emplace(PC, int32_t(Level->Offset));
      return true;
    }
    auto Buffer = arg(PC, 0);
    const auto Routine = arg(PC, 8);
    if (!Buffer ||
        !localObject(*Buffer, RegistrationSEHJumpCapture::BufferBytes) ||
        Buffer->Owner != N.Owner || !Routine ||
        Routine->Storage != ProcessPointer::Image)
      return false;
    // All incoming words, including the source try level, must be actual
    // pushes and must end before the private 64-byte jump buffer.
    for (const auto &Point : Frames.Points.at(PC))
      if (Point.Callback || !Point.Installed ||
          int64_t(Point.SP) + (EH->Cxx ? 20 : 16) > Buffer->Offset)
        return false;
    if (EH->Cxx) {
      const auto *V = Image.findImportStubAt(Routine->Offset);
      if (!V || V->IsDelayImport || V->Name != "__CxxLongjmpUnwind" ||
          !llvm::StringRef(V->Module).equals_insensitive("vcruntime140.dll") ||
          !number(PC, 4, 3) ||
          arg(PC, 16) != ProcessPointer{ProcessPointer::Image, 0,
                                        int64_t(EH->Cxx->NativeFuncInfoVA)})
        return false;
      const auto Raw = readImmutablePE32CodeBytes(Image, Routine->Offset, 6,
                                                  {va_t(Routine->Offset) + 2});
      if (!Raw || (*Raw)[0] != 0xff || (*Raw)[1] != 0x25 ||
          readLE<uint32_t>(Raw->data() + 2) != V->IATAddr ||
          !isFileBackedPEImportSlot(Image, V->IATAddr))
        return false;
    } else {
      const auto Binding = checkedJumpRuntime(Image, Routine->Offset, false);
      if (!Binding || Binding->Routine != JumpRuntimeBinding::Kind::EH3Unwind ||
          !number(PC, 4, 2))
        return false;
    }
    va_t Cursor = PC;
    const PE32ProcessInstruction *Push = nullptr;
    for (unsigned J = 0; J != 4; ++J) {
      Push = prev(Cursor);
      if (!Push || Push->Id != X86_INS_PUSH || Push->Operands.size() != 1 ||
          Push->Operands[0].size != 4)
        return false;
    }
    const auto *Load = prev(Cursor);
    if (!Load || Load->Id != X86_INS_MOV || Load->Operands.size() != 2 ||
        Push->Operands[0].type != X86_OP_REG ||
        Load->Operands[0].type != X86_OP_REG ||
        Load->Operands[0].reg != Push->Operands[0].reg)
      return false;
    const auto &State = Load->Operands[1];
    if (State.type != X86_OP_MEM || State.size != 4 ||
        State.mem.base != X86_REG_EBP || State.mem.index || State.mem.segment ||
        State.mem.disp != *EH->Registration->TryLevelOffset)
      return false;
    // Bind the only address materialization that may precede this capture
    // to its first argument. Between the LEA and that PUSH the other operands
    // must use distinct registers or immediates.
    va_t Top = PC;
    const auto *BufferPush = prev(Top);
    if (!BufferPush || BufferPush->Operands[0].type != X86_OP_REG ||
        BufferPush->Operands[0].reg == Load->Operands[0].reg)
      return false;
    const auto BufferReg = BufferPush->Operands[0].reg;
    if (EH->Cxx) {
      const auto *Info = prev(Cursor);
      if (!Info || Info->Id != X86_INS_PUSH || Info->Operands.size() != 1 ||
          Info->Operands[0].type != X86_OP_IMM)
        return false;
    }
    const auto *Address = prev(Cursor);
    if (!Address || Address->Id != X86_INS_LEA ||
        Address->Operands.size() != 2 ||
        Address->Operands[0].type != X86_OP_REG ||
        Address->Operands[0].reg != BufferReg)
      return false;
    const auto &Base = Address->Operands[1];
    if (Base.type != X86_OP_MEM || Base.mem.base != X86_REG_EBP ||
        Base.mem.index || Base.mem.segment || Base.mem.disp != Buffer->Offset)
      return false;
    auto &Sites = Buffers[{Buffer->Owner, Buffer->Offset}];
    Sites.Inputs.insert(Cursor);
    Sites.Calls.insert(PC);
    return true;
  }

  bool external(va_t PC, const PE32ProcessInstruction &N, va_t Slot) {
    const auto *I = Image.findImportAt(Slot);
    if (!I || I->IsDelayImport)
      return false;
    const auto &Name = I->Name;
    if (registration_abi::isCheckedRegistrationRaiseSlot(Image, Slot))
      return number(PC, 4, 0) && number(PC, 8, 0) && number(PC, 12, 0);
    if (coff_loader::isUCRTStdioProvider(I->Module)) {
      const auto &F = First.Forwarding;
      if (Name == "__acrt_iob_func")
        return Slot == F.Stream.GetterSlot && N.Owner == Wrapper &&
               number(PC, 0, 1) && F.Stream.Index == 1;
      if (Name != "__stdio_common_vfprintf" || Slot != F.FormatterSlot ||
          PC != F.Call)
        return false;
      const auto Callers = Graph.Callers.find(N.Owner);
      return Callers != Graph.Callers.end() && !Callers->second.empty() &&
             llvm::all_of(Callers->second, [&](va_t Site) {
               return Graph.Code.at(Site).Owner == Wrapper;
             });
    }
    if (isCheckedControlFPSlot(Image, Slot)) {
      const auto Out = arg(PC, 0);
      const auto Mask = arg(PC, 8);
      if (!Out || !localObject(*Out, 4) || !Mask ||
          Mask->Storage != ProcessPointer::Scalar ||
          (Mask->Offset &
           ~int64_t(0x8001f))) // The x86 CRT exception mask (_MCW_EM).
        return false;
      Indirect.emplace(Out->Owner, Out->Offset, 4);
      return true;
    }
    if (coff_loader::isUCRTMathProvider(I->Module) &&
        (Name == "log" || Name == "exp")) {
      auto Cursor = PC;
      const auto *Store = prev(Cursor);
      if (!Store || Store->Id != X86_INS_MOVSD || Store->Operands.size() != 2)
        return false;
      const auto &Double = Store->Operands[0];
      return Double.type == X86_OP_MEM && Double.size == 8 &&
             Double.mem.base == X86_REG_ESP && !Double.mem.index &&
             !Double.mem.segment && !Double.mem.disp;
    }
    if (coff_loader::isUCRTRuntimeProvider(I->Module) && Name == "terminate")
      return true;
    if (!llvm::StringRef(I->Module).equals_insensitive("vcruntime140.dll"))
      return false;
    if (Name == "__current_exception" || Name == "__current_exception_context")
      return true;
    if (Name == "_setjmp3" || Name == "_local_unwind2")
      return unwind(PC, N, *I);
    if (Name == "_longjmpex") {
      const auto Values = Origins.argumentAt(PC, 0);
      if (!Values || !number(PC, 4, 1))
        return false;
      for (const auto &P : *Values) {
        if (!localObject(P, RegistrationSEHJumpCapture::BufferBytes))
          return false;
        Resumed.emplace(P.Owner, P.Offset);
      }
      return true;
    }
    if (Name != "_CxxThrowException")
      return false;
    const auto Object = arg(PC, 0), Type = arg(PC, 4);
    if (!Object || !Type || Type->Storage != ProcessPointer::Image)
      return false;
    const auto Info =
        coff_loader::getCheckedX86SimpleCxxThrowInfo(Image, Type->Offset);
    if (!Info || !localObject(*Object, Info->ObjectSize))
      return false;
    ThrowTypes.emplace(Info->TypeDescriptorRange.Begin,
                       Info->TypeDescriptorRange.End);
    return true;
  }

  // A reachable _setjmp3 elsewhere in the function does not initialize a
  // buffer on the current path. Follow each fresh activation until it first
  // captures this buffer, also entering filters and cleanup funclets at the
  // levels actually reached before the call.
  bool capturedBeforeUse(FrameCell Buffer, const CaptureSites &Sites) {
    const auto [Owner, Offset] = Buffer;
    const auto *EH = Image.ExceptionMetadata.findFunction(Owner);
    if (!EH || !EH->Registration ||
        (EH->Cxx &&
         (!EH->Cxx->TryBlocks.empty() || !EH->Cxx->hasValidStateGraph())))
      return false;
    const auto &Chain = *EH->Registration;
    using Point = std::pair<va_t, int32_t>;
    std::vector<Point> Pending{{Owner, -1}};
    std::set<Point> Seen;
    std::set<int32_t> Expanded;
    while (!Pending.empty()) {
      auto [PC, Level] = Pending.back();
      Pending.pop_back();
      if (!charge(1))
        return false;
      if (!Seen.emplace(PC, Level).second)
        continue;
      const auto &N = Graph.Code.at(PC);
      if (N.Owner != Owner)
        return false;
      // The dispatcher may run while any of the following instructions is
      // active, including the capture itself. A nested filter sees the live
      // registration level; an unwind body sees its enclosing level.
      if (Expanded.insert(Level).second)
        for (int32_t L = Level; L >= 0;) {
          if (!charge(1))
            return false;
          if (EH->Cxx) {
            if (size_t(L) >= EH->Cxx->UnwindMap.size())
              return false;
            const auto &U = EH->Cxx->UnwindMap[L];
            L = U.ToState;
            if (U.ActionVA)
              Pending.emplace_back(U.ActionVA, L);
          } else {
            if (size_t(L) >= Chain.Scopes.size())
              return false;
            const auto &Scope = Chain.Scopes[L];
            if (Scope.FilterVA)
              Pending.emplace_back(Scope.FilterVA, Level);
            L = Scope.EnclosingLevel;
            Pending.emplace_back(Scope.HandlerVA, L);
          }
        }
      if (Sites.Calls.contains(PC))
        continue;
      if (N.Id == X86_INS_LEA && N.Operands.size() == 2) {
        const auto &A = N.Operands[1];
        if (A.type == X86_OP_MEM && A.mem.base == X86_REG_EBP &&
            A.mem.disp == Offset && !Sites.Inputs.contains(PC))
          return false;
      }
      if (N.Id == X86_INS_MOV && N.Operands.size() == 2) {
        const auto &D = N.Operands[0], &V = N.Operands[1];
        if (D.type == X86_OP_MEM && D.mem.base == X86_REG_EBP &&
            D.mem.disp == Chain.TryLevelOffset && V.type == X86_OP_IMM)
          Level = int32_t(V.imm);
      }
      if (const auto U = LocalUnwinds.find(PC); U != LocalUnwinds.end()) {
        // The runtime stops at the frame sentinel if the requested level is
        // outside the live chain.
        while (Level >= 0 && Level != U->second) {
          if (!charge(1) || size_t(Level) >= Chain.Scopes.size())
            return false;
          Level = Chain.Scopes[Level].EnclosingLevel;
        }
      }
      if (N.Callee != InvalidVA && Graph.Code.at(N.Callee).Owner == Owner &&
          N.Callee != Owner)
        Pending.emplace_back(N.Callee, Level);
      for (va_t Next : N.Successors)
        Pending.emplace_back(Next, Level);
    }
    return true;
  }

  bool disjoint() {
    for (const auto &[Begin, End] : ThrowTypes)
      if (End <= Begin || End - Begin > UINT32_MAX ||
          !unchanged(Begin, End - Begin, true))
        return false;
    for (const auto &[Owner, Offset] : Origins.pointerCells())
      for (const auto &[F, B, W] : Indirect)
        if (!charge(1) || (Owner == F && overlap(Offset, 4, B, W)))
          return false;
    for (const auto &P : Resumed) {
      const auto It = Buffers.find(P);
      if (It == Buffers.end() || !capturedBeforeUse(P, It->second))
        return false;
    }
    for (auto It = Buffers.begin(); It != Buffers.end(); ++It) {
      const auto [Owner, Offset] = It->first;
      const auto Next = std::next(It);
      if (Next != Buffers.end() && Next->first.first == Owner &&
          Next->first.second < Offset + RegistrationSEHJumpCapture::BufferBytes)
        return false;
      for (const auto *Writes : {&Direct, &Indirect})
        for (const auto &[F, B, W] : *Writes)
          if (!charge(1) ||
              (Owner == F &&
               overlap(Offset, RegistrationSEHJumpCapture::BufferBytes, B, W)))
            return false;
      for (const auto &[F, B] : Origins.pointerCells())
        if (!charge(1) ||
            (Owner == F &&
             overlap(Offset, RegistrationSEHJumpCapture::BufferBytes, B, 4)))
          return false;
    }
    return true;
  }

public:
  ProcessWrites(const BinaryImage &I, const PE32ProcessGraph &G,
                const PE32ProcessFrames &F, const StdioProcessStart &S,
                va_t Wrapper, const StdioInvocation &First, size_t &W)
      : Image(I), Graph(G), Frames(F), Start(S), First(First), Wrapper(Wrapper),
        Work(W), Origins(I, G, W) {}
  std::optional<ProcessImportEffects> run() {
    if (!Graph.Code.contains(Wrapper) ||
        Graph.Code.at(Wrapper).Owner != Wrapper)
      return std::nullopt;
    for (const auto &[PC, N] : Graph.Code) {
      if (!charge(1))
        return std::nullopt;
      if (N.Id == X86_INS_CALL)
        for (const auto &Point : Frames.Points.at(PC))
          if (!Point.Callback) {
            auto [It, _] = HighestCall.emplace(N.Owner, Point.SP);
            It->second = std::max(It->second, Point.SP);
          }
    }
    ProcessImportEffects Result;
    for (const auto &[PC, N] : Graph.Code) {
      if (!charge(1 + N.Operands.size()))
        return std::nullopt;
      for (const auto &Op : N.Operands)
        if (Op.type == X86_OP_MEM && (Op.access & CS_AC_WRITE) &&
            !record(PC, N, Op))
          return std::nullopt;
      if (N.Id == X86_INS_JMP && N.ImportSlot != InvalidVA) {
        const auto Sites = Graph.Callers.find(PC);
        if (PC != N.Owner || Graph.ExternalEntries.contains(PC) ||
            !N.Predecessors.empty() || Sites == Graph.Callers.end() ||
            !llvm::all_of(Sites->second, [&](va_t Site) {
              return Graph.Code.at(Site).Id == X86_INS_CALL;
            }))
          return std::nullopt;
      }
      if (N.Id != X86_INS_CALL)
        continue;
      auto Slot = N.ImportSlot;
      if (N.Callee != InvalidVA) {
        const auto &To = Graph.Code.at(N.Callee);
        if (To.Id == X86_INS_JMP)
          Slot = To.ImportSlot;
        if (N.Owner == Start.Parent)
          Result.Calls.emplace(PC, N.Callee);
      }
      if (Slot != InvalidVA && !external(PC, N, Slot))
        return std::nullopt;
    }
    if ((Start.SecurityCookie && !unchanged(Start.SecurityCookie, 4, false)) ||
        !formats() || !disjoint())
      return std::nullopt;
    return Result;
  }
};
} // namespace
std::optional<ProcessImportEffects>
checkPE32ProcessImportEffects(const BinaryImage &Image,
                              const StdioProcessStart &Start, va_t Wrapper,
                              const StdioInvocation &First, size_t &Work) {
  ReadOnlyBytesScope Bytes(Image);
  std::vector<va_t> Roots{Start.Parent};
  if (Start.UnhandledFilter)
    Roots.push_back(Start.UnhandledFilter);
  const auto Graph = buildPE32ProcessGraph(Image, Roots, Work);
  if (!Graph)
    return std::nullopt;
  const auto Frames = checkPE32ProcessFrames(Image, *Graph, Work);
  if (!Frames)
    return std::nullopt;
  return ProcessWrites(Image, *Graph, *Frames, Start, Wrapper, First, Work)
      .run();
}
} // namespace neverd::registration_state
