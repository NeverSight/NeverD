//===- MedSSA.cpp - SSA construction for MedIR -------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// SSA construction: live-in analysis, dominance computation
/// (Cooper-Harvey-Kennedy), dominance frontier calculation, phi insertion,
/// and iterative SSA renaming over the dominator tree.
///
//===----------------------------------------------------------------------===//

#include "../X86/RegistrationRoots.h"
#include "../X86/SEHFrame.h"
#include "../X86/SEHSourceRoots.h"
#include "../X86/X64LandingPadReads.h"
#include "MedHandlerResumes.h"

#include "neverd/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/SourceCallABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/SEHFrameProof.h"
#include "neverd/ir/low/SEHLocalUnwindProtocol.h"
#include "neverd/ir/low/X64ProbedAllocations.h"
#include "neverd/ir/med/AArch64/ARM64CxxFrame.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/LowToMedError.h"
#include "neverd/ir/med/MedCallLeftovers.h"
#include "neverd/ir/med/MedReturnValue.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/ir/med/X86/X64GuestEntry.h"
#include "neverd/ir/med/X86/X86LinuxCall.h"
#include "neverd/ir/med/X86/X86RegistrationDisplayJoins.h"
#include "neverd/lift/IntegerRegisters.h"
#include "neverd/lift/MIPS/MIPSRegs.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImageModel.h"
#include "neverd/loader/COFF/ARM64CxxCatch.h"
#include "neverd/loader/COFF/ARM64UnwindFrame.h"
#include "neverd/loader/ELF/LinkedGlobalPointer.h"
#include "neverd/loader/ExceptionInfo.h"
#include "neverd/support/ISAEncoding.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <queue>
#include <set>
#include <tuple>

#define DEBUG_TYPE "neverd-med-ssa"

namespace neverd {

using x86_seh::proveSEHEstablisherFrame;

// A fault on the last guarded LDP sees the old X29. After a successful
// load the next PC is already outside this scope. Require both the actual
// non-writeback instruction and its matching Windows epilogue record.
static bool
isClosingFrameRestore(const LowFunc &Low, const BinaryImage *Image,
                      const MedOp &Op, const TargetRegInfo &TRI,
                      llvm::ArrayRef<ExceptionAddressRange> Ranges) {
  if (!Image || Image->Arch != Arch::AArch64 || Op.Output.Kind != MedVar::Reg ||
      Op.Output.RegOff != TRI.FramePointer ||
      Op.Output.Size != TRI.PointerSize || Ranges.empty() ||
      !Low.ExceptionMetadata)
    return false;
  // If another scope covering the load continues past it, its handler
  // could also observe the new register value.
  for (const auto &Range : Ranges)
    if (Range.contains(Op.Addr) && Range.End - Op.Addr != aarch64::kInsnSize)
      return false;
  if (Image->functionHasBytePatch(Low.Entry))
    return false;
  const auto &EH = *Low.ExceptionMetadata;
  if (EH.CodeRange.Begin != Low.Entry || Op.Addr <= Low.Entry ||
      EH.Encoding != ExceptionEncoding::ARM64Unpacked)
    return false;
  const auto Frame = coff_loader::decodeARM64UnwindFrame(EH);
  if (!Frame || !Frame->FramePointerBytes ||
      *Frame->FramePointerBytes < 2 * sizeof(uint64_t))
    return false;
  const auto Offset = Frame->StackBytes - *Frame->FramePointerBytes;
  // LDP X29, X30, [SP, #imm7 * 8] with nonnegative displacement.
  if (Offset % sizeof(uint64_t) || Offset / sizeof(uint64_t) > 0x3f)
    return false;
  const auto *Bytes = Image->readVA(Op.Addr, aarch64::kInsnSize);
  if (!Bytes || llvm::support::endian::read32le(Bytes) !=
                    (0xa9407bfdU | ((Offset / sizeof(uint64_t)) << 15)))
    return false;
  return llvm::any_of(EH.Epilogs, [&](const UnwindEpilog &E) {
    if (E.StartOffset <= 0 ||
        static_cast<uint64_t>(E.StartOffset) != Op.Addr - Low.Entry ||
        E.Operations.empty())
      return false;
    const auto &Pair = E.Operations.front();
    return Pair.Kind == UnwindOperationKind::SaveRegisterPair &&
           Pair.RegisterClass == UnwindRegisterClass::GeneralPurpose &&
           Pair.RegisterMask == ((1U << 29) | (1U << 30)) &&
           Pair.StackOffset == Offset;
  });
}

void LowToMedConverter::buildSsa(MedFunc &Func, const LowFunc &Low) {
  if (Func.Blocks.empty())
    return;
  Func.CallClobbers.clear();

  int N = static_cast<int>(Func.Blocks.size());
  const TargetRegInfo &TRI = getTargetRegInfo(TargetArch);
  const bool UseItaniumExceptionalFlow =
      Func.ExceptionMetadata && Func.ExceptionMetadata->Itanium &&
      Func.ExceptionMetadata->Itanium->IsCallSiteAddressForm;

  // The machine exceptional edge carries the current frame state into a
  // landing pad just as surely as an ordinary branch carries SSA values.  Keep
  // that edge in the SSA-only graph while leaving MedBlock::Succs untouched:
  // the LLVM emitter will turn the protected call into an invoke later.
  // A real machine function may have several independently enterable code
  // roots which later converge.  Model those sources under one synthetic
  // entry for dominance only.  Treating each DFS tree as an unrelated
  // component loses an edge when an earlier source has already visited the
  // shared join, which in turn suppresses the PHI required at that join.
  const int VirtualRoot = N;
  const int GraphN = N + 1;
  std::vector<std::vector<int>> FlowSuccs(GraphN), FlowPreds(GraphN);
  std::vector<bool> IsExceptionalTarget(N, false);
  auto AddFlowEdge = [&](int From, int To) {
    if (From < 0 || From >= GraphN || To < 0 || To >= GraphN)
      return;
    auto &Succs = FlowSuccs[From];
    if (std::find(Succs.begin(), Succs.end(), To) == Succs.end())
      Succs.push_back(To);
  };
  for (int B = 0; B < N; ++B) {
    for (int S : Func.Blocks[B].Succs)
      AddFlowEdge(B, S);
    if (UseItaniumExceptionalFlow)
      for (const ExceptionalEdge &Edge : Func.Blocks[B].ExceptionalSuccs)
        if (Edge.BlockId >= 0 && Edge.BlockId < N) {
          AddFlowEdge(B, Edge.BlockId);
          IsExceptionalTarget[Edge.BlockId] = true;
        }
  }
  for (int B = 0; B < N; ++B)
    for (int S : FlowSuccs[B])
      FlowPreds[S].push_back(B);

  // Root one representative of every source SCC in the real CFG, plus the
  // architectural function entry even if malformed input gives it an incoming
  // edge.  Choosing the first merely-unreached block is order-dependent: a
  // downstream SCC can have a smaller block id than its true source and would
  // then acquire a fictitious independent-entry role.
  std::vector<int> FinishOrder;
  std::vector<bool> VisitedForSCC(N, false);
  for (int Start = 0; Start < N; ++Start) {
    if (VisitedForSCC[Start])
      continue;
    std::vector<std::pair<int, size_t>> Worklist;
    VisitedForSCC[Start] = true;
    Worklist.push_back({Start, 0});
    while (!Worklist.empty()) {
      const int B = Worklist.back().first;
      size_t &Next = Worklist.back().second;
      if (Next < FlowSuccs[B].size()) {
        const int S = FlowSuccs[B][Next++];
        if (S >= 0 && S < N && !VisitedForSCC[S]) {
          VisitedForSCC[S] = true;
          Worklist.push_back({S, 0});
        }
        continue;
      }
      FinishOrder.push_back(B);
      Worklist.pop_back();
    }
  }

  std::vector<int> SccOf(N, -1);
  std::vector<std::vector<int>> SccBlocks;
  for (auto It = FinishOrder.rbegin(); It != FinishOrder.rend(); ++It) {
    const int Start = *It;
    if (SccOf[Start] != -1)
      continue;
    const int Scc = static_cast<int>(SccBlocks.size());
    SccBlocks.emplace_back();
    std::vector<int> Worklist{Start};
    SccOf[Start] = Scc;
    while (!Worklist.empty()) {
      const int B = Worklist.back();
      Worklist.pop_back();
      SccBlocks[Scc].push_back(B);
      for (int P : FlowPreds[B])
        if (P >= 0 && P < N && SccOf[P] == -1) {
          SccOf[P] = Scc;
          Worklist.push_back(P);
        }
    }
  }

  std::vector<bool> SccHasIncoming(SccBlocks.size(), false);
  for (int B = 0; B < N; ++B)
    for (int S : FlowSuccs[B])
      if (S >= 0 && S < N && SccOf[B] != SccOf[S])
        SccHasIncoming[SccOf[S]] = true;

  std::vector<int> Roots;
  // Variables some root other than the entry reads on arrival.
  std::vector<std::set<int>> PhiLiveIn(N);
  std::set<int> NonEntryRootLiveIns;
  // How many leading ops of the function entry are its live-in copies.
  size_t EntrySeedPrefix = 0;
  struct SharedFrame {
    MedVar Output;
    MedVar IncomingSP;
    uint64_t Bytes;
  };
  std::map<int, llvm::SmallVector<SharedFrame, 2>> SharedStackFrames;
  std::vector<bool> IsRoot(N, false);
  auto AddRoot = [&](int Root) {
    if (Root < 0 || Root >= N || IsRoot[Root])
      return;
    IsRoot[Root] = true;
    Roots.push_back(Root);
  };
  AddRoot(0);
  for (size_t Scc = 0; Scc < SccBlocks.size(); ++Scc) {
    if (SccHasIncoming[Scc] || SccBlocks[Scc].empty())
      continue;
    AddRoot(*std::min_element(SccBlocks[Scc].begin(), SccBlocks[Scc].end()));
  }

  for (int Root : Roots)
    AddFlowEdge(VirtualRoot, Root);
  for (auto &Preds : FlowPreds)
    Preds.clear();
  for (int B = 0; B < GraphN; ++B)
    for (int S : FlowSuccs[B])
      FlowPreds[S].push_back(B);

  // Reverse post-order + immediate dominators (Cooper-Harvey-Kennedy), computed
  // up front because both the live-in analysis (Step 0) and the dominance
  // frontiers (Step 2) need them.
  std::vector<int> RPO;
  std::vector<int> RPONum(GraphN, -1);
  {
    std::vector<bool> Visited(GraphN, false);
    std::vector<std::pair<int, size_t>> Stk;
    Stk.reserve(GraphN);
    Visited[VirtualRoot] = true;
    Stk.push_back({VirtualRoot, 0});
    while (!Stk.empty()) {
      int B = Stk.back().first;
      size_t I = Stk.back().second;
      auto &Succs = FlowSuccs[B];
      if (I < Succs.size()) {
        Stk.back().second = I + 1;
        int S = Succs[I];
        if (S < 0 || S >= GraphN)
          continue;
        if (!Visited[S]) {
          Visited[S] = true;
          Stk.push_back({S, 0});
        }
      } else {
        RPO.push_back(B);
        Stk.pop_back();
      }
    }
    std::reverse(RPO.begin(), RPO.end());

    for (int I = 0; I < static_cast<int>(RPO.size()); ++I)
      RPONum[RPO[I]] = I;
  }

  std::vector<int> IDom(GraphN, -1);
  IDom[VirtualRoot] = VirtualRoot;

  auto Intersect = [&](int B1, int B2) -> int {
    int F1 = B1, F2 = B2;
    while (F1 != F2) {
      while (RPONum[F1] > RPONum[F2])
        F1 = IDom[F1];
      while (RPONum[F2] > RPONum[F1])
        F2 = IDom[F2];
    }
    return F1;
  };

  {
    bool Changed = true;
    while (Changed) {
      Changed = false;
      for (int B : RPO) {
        if (B == VirtualRoot)
          continue;
        int NewIDom = -1;
        for (int P : FlowPreds[B]) {
          if (P < 0 || P >= GraphN)
            continue;
          if (IDom[P] == -1)
            continue;
          if (NewIDom == -1)
            NewIDom = P;
          else
            NewIDom = Intersect(NewIDom, P);
        }
        if (NewIDom != -1 && IDom[B] != NewIDom) {
          IDom[B] = NewIDom;
          Changed = true;
        }
      }
    }
  }

  std::map<uint64_t, std::set<int>> RegOffToIds;
  std::map<int, MedVar> RegVarOfId;
  for (const MedBlock &Blk : Func.Blocks) {
    for (const MedOp &Op : Blk.Ops) {
      auto AddReg = [&](const MedVar &V) {
        if ((V.Kind != MedVar::Reg && V.Kind != MedVar::Flag) || V.Id < 0)
          return;
        // Keep the first view of each id. Repeated uses of the same view
        // have also populated the reverse index already.
        const auto [It, New] = RegVarOfId.try_emplace(V.Id, V);
        if (New || It->second.RegOff != V.RegOff)
          RegOffToIds[V.RegOff].insert(V.Id);
      };
      // Flags have no implicit source-call argument role. Retain only views
      // with an explicit reader, so dead arithmetic flags add no call work.
      if (Op.Output.Kind != MedVar::Flag)
        AddReg(Op.Output);
      for (uint8_t I = 0; I < Op.NumInputs; ++I)
        AddReg(Op.Inputs[I]);
    }
  }

  // An Itanium landing pad overwrites the target's landing-pad registers
  // (landingPadRegisters: the first two integer result registers, A0 and A1
  // on MIPS) with {exception object, selector}.  Define those values at
  // every exceptional target before liveness/SSA construction so they kill
  // the protected call's ordinary register values, while all preserved frame
  // registers continue to flow over the exceptional edge.
  const std::pair<uint64_t, uint64_t> PadRegisters = landingPadRegisters(TRI);
  const uint64_t EHExceptionReg = PadRegisters.first;
  const uint64_t EHSelectorReg = PadRegisters.second;
  // The selector is an int. The personality routine sets the whole register
  // from it (`_Unwind_SetGR` takes an `_Unwind_Word`), so a wider view of the
  // register holds it sign-extended, as GCC's comparison of all of RDX with
  // a catch's selector reads it.
  constexpr uint16_t SelectorBytes = 4;
  const auto SelectorOpcode = [&](const MedVar &View) {
    return View.Size > SelectorBytes ? NdOp::INT_SEXT : NdOp::COPY;
  };
  auto InsertEHDefs = [&](MedBlock &Block, uint64_t RegOff,
                          MedVar::VarKind Kind) {
    auto IdsIt = RegOffToIds.find(RegOff);
    if (IdsIt == RegOffToIds.end())
      return;
    std::vector<MedOp> Defs;
    for (int Id : IdsIt->second) {
      auto VarIt = RegVarOfId.find(Id);
      if (VarIt == RegVarOfId.end())
        continue;
      MedOp Def;
      Def.Opcode = NdOp::COPY;
      Def.Output = VarIt->second;
      MedVar Input = VarIt->second;
      Input.Kind = Kind;
      Input.Id = -1;
      Input.SSAVer = 0;
      // The Itanium landing-pad pair has ABI-defined widths independent of
      // whichever register alias the recovered body reads.  In particular,
      // an AArch64 W0 live-in is the low view of the pointer in X0, not a
      // 32-bit exception object.  Keeping the pseudo-value pointer-sized lets
      // call-ABI recovery pass the full object to __cxa_begin_catch while the
      // COPY into W0 still truncates naturally.
      Input.Size =
          Kind == MedVar::EHException ? TRI.PointerSize : SelectorBytes;
      if (Kind == MedVar::EHSelector)
        Def.Opcode = SelectorOpcode(Def.Output);
      Def.addInput(Input);
      Def.Addr = Block.StartAddr;
      Defs.push_back(Def);
    }
    Block.Ops.insert(Block.Ops.begin(), Defs.begin(), Defs.end());
  };
  // The unwinder enters an Itanium landing pad with the frame's preserved
  // registers, restored by its unwind rules, and the exception pair; it
  // leaves every other register as its own code did (the Itanium ABI's
  // landing-pad contract, which no interprocedural register allocation
  // crosses). Code reads one there only where the value does not matter, as
  // clang passes a destructor that ignores `this` whatever RDI holds: any
  // value is faithful, so 0 stands for it, and neither the protected call's
  // clobbers nor its operands flow in.
  const auto Overlaps = [](uint64_t Off, uint16_t Size, uint64_t Base) {
    return Off < Base + 8 && Base < Off + Size;
  };
  auto InsertUnspecifiedDefs = [&](MedBlock &Block) {
    std::vector<MedOp> Defs;
    for (const auto &[RegOff, Ids] : RegOffToIds) {
      if (TRI.isStackPointer(RegOff) || TRI.isFrameOrLinkReg(RegOff) ||
          (TRI.FlagDF && RegOff == TRI.FlagDF))
        continue;
      for (int Id : Ids) {
        auto VarIt = RegVarOfId.find(Id);
        if (VarIt == RegVarOfId.end())
          continue;
        const MedVar &Var = VarIt->second;
        if (Var.Size == 0 || Var.Size > 8 ||
            Overlaps(RegOff, Var.Size, EHExceptionReg) ||
            (EHSelectorReg != 0 && Overlaps(RegOff, Var.Size, EHSelectorReg)) ||
            TRI.callPreservedPrefixSize(RegOff, Var.Size, TargetFormat) != 0)
          continue;
        MedOp Def;
        Def.Opcode = NdOp::COPY;
        Def.Output = Var;
        Def.addInput(
            MedVar::makeConst(0, Var.Size, ConstantAddressProvenance::Scalar));
        Def.Addr = Block.StartAddr;
        Defs.push_back(Def);
      }
    }
    Block.Ops.insert(Block.Ops.begin(), Defs.begin(), Defs.end());
  };
  if (UseItaniumExceptionalFlow) {
    for (int B = 0; B < N; ++B) {
      if (!IsExceptionalTarget[B])
        continue;
      InsertUnspecifiedDefs(Func.Blocks[B]);
      // Insert selector first so the exception definition remains the first
      // recovered register copy; neither order is semantically significant.
      if (EHSelectorReg != 0)
        InsertEHDefs(Func.Blocks[B], EHSelectorReg, MedVar::EHSelector);
      InsertEHDefs(Func.Blocks[B], EHExceptionReg, MedVar::EHException);
    }
  }

  // Handler blocks that ordinary flow also enters, with their exception code.
  std::vector<std::pair<int, MedVar>> SharedHandlerCodes;
  // __C_specific_handler resumes a Windows x64, ARM64 or ARM __except
  // handler through RtlUnwindEx with the exception code as the return value,
  // zero-extended to a pointer: EAX holds the code and the upper half of RAX
  // is zero, as w0 and x0 on ARM64 and r0 on ARM.  Define those views at each
  // handler entry so the handler never reads an ordinary path's.
  if ((TargetArch == Arch::X64 || TargetArch == Arch::AArch64 ||
       TargetArch == Arch::ARM) &&
      Low.ExceptionMetadata && Low.ExceptionMetadata->SEH) {
    auto IdsIt = RegOffToIds.find(TRI.IntReturnReg);
    // Each handler entry receives its own code.  One shared value would let a
    // later handler's code stand in for an earlier one that is still live.
    std::vector<int> Handlers;
    for (int B = 0; B < N && IdsIt != RegOffToIds.end(); ++B) {
      const auto &Preds = Func.Blocks[B].ExceptionalPreds;
      if (std::any_of(Preds.begin(), Preds.end(), [](const ExceptionalEdge &E) {
            return E.Kind == ExceptionalEdgeKind::SEHHandler;
          }))
        Handlers.push_back(B);
    }
    std::stable_sort(Handlers.begin(), Handlers.end(), [&](int L, int R) {
      return Func.Blocks[L].StartAddr < Func.Blocks[R].StartAddr;
    });
    int Ordinal = 0;
    for (int B : Handlers) {
      MedVar Code;
      Code.Kind = MedVar::SEHExceptionCode;
      Code.TheArch = TargetArch;
      Code.Id = MedVar::SEHExceptionCodeId;
      Code.SSAVer = ++Ordinal;
      Code.Size = 4;
      Code.ConstVal = Func.Blocks[B].StartAddr;
      // A handler that ordinary flow also reaches keeps that flow's RAX: its
      // RAX views merge the two entries in PHIs instead (Step 3b).
      if (std::any_of(FlowPreds[B].begin(), FlowPreds[B].end(),
                      [&](int P) { return P != VirtualRoot; })) {
        SharedHandlerCodes.emplace_back(B, Code);
        continue;
      }
      std::vector<MedOp> Defs;
      for (int Id : IdsIt->second) {
        MedOp Def;
        Def.Output = RegVarOfId.at(Id);
        // A narrower view keeps the low bytes of the code, as COPY does.
        Def.Opcode = Def.Output.Size > Code.Size ? NdOp::INT_ZEXT : NdOp::COPY;
        Def.addInput(Code);
        Def.Addr = Func.Blocks[B].StartAddr;
        Defs.push_back(Def);
      }
      Func.Blocks[B].Ops.insert(Func.Blocks[B].Ops.begin(), Defs.begin(),
                                Defs.end());
    }
  }

  auto fullyPreserved = [&](uint64_t RegOff, uint16_t Size) {
    if (Size == 0)
      return false;
    if (TRI.callPreservedPrefixSize(RegOff, Size) >= Size)
      return true;
    // SysV callee-saves omit Win64 RSI/RDI and XMM6-15. Those live in
    // callPreservedRanges(COFF). A partial prefix (ZMM low 16) stays a clobber.
    for (const auto &Range : TRI.callPreservedRanges(TargetFormat)) {
      if (RegOff < Range.Offset || Size > Range.Bytes)
        continue;
      if (RegOff + static_cast<uint64_t>(Size) <=
          Range.Offset + static_cast<uint64_t>(Range.Bytes))
        return true;
    }
    return false;
  };

  // Lowering assigns each call a distinct occurrence ID. Entry seeding may
  // move operations and SSA renames their values, but neither changes a
  // call's preservation contract or the register views collected above.
  // Reuse its complete clobber set across liveness, PHI placement and rename.
  const bool PPC64 =
      Image && Image->Arch == TargetArch && isPowerPC64(TargetArch);
  const bool ELFv2 = PPC64 && isPowerPC64ELFv2(TargetArch);
  const auto PPCContextAt =
      [&](va_t Entry) -> const BinaryImage::PPC64EntryContext * {
    if (PPC64) {
      const auto It = Image->PPC64EntryContexts.find(Entry);
      if (It != Image->PPC64EntryContexts.end())
        return &It->second;
    }
    return nullptr;
  };
  const va_t Global = ELFv2 ? Image->ppc64GlobalEntry(Func.Entry) : Func.Entry;
  const bool LocalEntry = Global != Func.Entry;
  const auto *EntryContext = PPCContextAt(Global);
  constexpr auto TOCRegister = integerreg::gpr(ppc_elf::TOCRegister);
  llvm::DenseMap<uint32_t, llvm::SmallVector<int, 8>> CallClobbers;
  auto CallClobberedIds = [&](const MedOp &Op) -> llvm::ArrayRef<int> {
    if ((Op.Opcode != NdOp::CALL && Op.Opcode != NdOp::INDIR_CALL) ||
        Op.PreservesCallerSaved)
      return {};
    auto [Cached, Inserted] = CallClobbers.try_emplace(Op.CallSiteId);
    if (!Inserted)
      return Cached->second;
    auto &Result = Cached->second;
    // The range check in putuser.S uses a normally nonvolatile register.
    // Match the bound machine signature, not merely a call to that address.
    bool ScratchBX = false;
    if (LinuxCalls && Op.Opcode == NdOp::CALL &&
        Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == x86reg::RCX &&
        Op.IntegerCallSignature && !Op.SourceCallHint && Op.NumInputs &&
        Op.Inputs[0].isConst()) {
      const auto It = LinuxCalls->Direct.find(Op.Inputs[0].ConstVal);
      ScratchBX = It != LinuxCalls->Direct.end() &&
                  It->second.UserStore == X86LinuxCall::Store::Checked &&
                  It->second.Arguments == *Op.IntegerCallSignature;
    }
    // The i386 Xen inline wrapper declares all payload registers clobbered,
    // including unused ones. BX, SI and DI normally survive an i386 C call.
    const bool ScratchXen = TargetArch == Arch::X86 && LinuxCalls &&
                            LinuxCalls->XenTrampoline &&
                            LinuxCalls->i386XenCall(Op);
    bool SharesTOC = false;
    if (PPC64 && Op.Opcode == NdOp::CALL && Op.NumInputs &&
        Op.Inputs[0].isConst()) {
      const va_t Target = Op.Inputs[0].ConstVal;
      const va_t CalleeEntry = Image->ppc64GlobalEntry(Target);
      auto Stub = Image->PPC64LinkageStubs.find(Target);
      if (ELFv2 && Stub != Image->PPC64LinkageStubs.end())
        SharesTOC = Stub->second.PreservesTOC;
      else if (const auto *Callee = PPCContextAt(CalleeEntry)) {
        if (ELFv2)
          SharesTOC = Callee->PreservesTOC || CalleeEntry != Target;
        else
          SharesTOC = EntryContext && EntryContext->TOC &&
                      EntryContext->TOC == Callee->TOC;
      }
    }
    for (const auto &[RegOff, Ids] : RegOffToIds)
      for (int Id : Ids)
        if (const auto It = RegVarOfId.find(Id);
            It != RegVarOfId.end() && !(SharesTOC && RegOff == TOCRegister) &&
            ((ScratchBX && RegOff / 8 == x86reg::RBX / 8) ||
             (ScratchXen &&
              (RegOff / 8 == x86reg::RBX / 8 || RegOff / 8 == x86reg::RSI / 8 ||
               RegOff / 8 == x86reg::RDI / 8)) ||
             callClobbersRegister(Op, RegOff, It->second.Size, TRI,
                                  TargetFormat)))
          Result.push_back(Id);
    llvm::sort(Result);
    Result.erase(std::unique(Result.begin(), Result.end()), Result.end());
    return Result;
  };

  // A Windows x64, ARM or AArch64 SEH handler is entered by the unwinder with
  // the protected frame's nonvolatile registers as they were when the
  // exception was raised. Where no protected block writes one, that is the
  // value live throughout the protected range, not the value the function was
  // entered with.
  std::map<int, std::vector<int>> SEHProtected;
  // The guarded addresses of a root's blocks, where the scope table gives them.
  std::map<int, std::vector<ExceptionAddressRange>> SEHProtectedRanges;
  std::map<int, std::map<int, std::set<va_t>>> CxxProtectedCalls;
  std::set<int> SEHTrackedIds;
  std::set<int> SEHHandlerRoots;
  // Handler roots of a frame-register function that moves SP after its
  // prologue: they resume with the SP live throughout the protected range.
  std::set<int> SEHProtectedSPRoots;
  std::set<int> SharedSourceSPRoots;
  // The address at which the runtime enters block \p B.
  auto RuntimeEntryOf = [&](int B) {
    const MedBlock &Block = Func.Blocks[B];
    return Block.Role == MedBlockRole::HandlerResume
               ? Func.Blocks[Block.Succs.front()].StartAddr
               : Block.StartAddr;
  };
  // The calling convention's callee-saved registers, which the unwinder
  // restores as well. The stack pointer has its own frame proof.
  auto IsNonvolatile = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.Size != 0 &&
           !TRI.isStackPointer(V.RegOff) && fullyPreserved(V.RegOff, V.Size);
  };
  // x86 EH3/EH4 restores the registration frame's EBP before entering a
  // handler; it does not restore arbitrary callee-saved GPRs from the fault.
  const x86_registration::RegistrationRoots RegistrationRoots(Low, TargetArch,
                                                              TargetFormat);
  const bool HasX86SEHFrame = RegistrationRoots.hasSEHFrame();
  const bool HasX86RegistrationFrame = RegistrationRoots.hasFrame();
  // The unwinder enters an SEH handler with its own values in the flags and
  // in the registers the calling convention does not preserve.
  auto UnwinderSets = [&](const MedVar &V) {
    return (V.Kind == MedVar::Reg && !TRI.isStackPointer(V.RegOff) &&
            !TRI.isFrameOrLinkReg(V.RegOff) &&
            (HasX86RegistrationFrame || !IsNonvolatile(V))) ||
           V.Kind == MedVar::Flag;
  };
  // The x86 calling conventions keep the direction flag clear at every call
  // and return. So the function starts with it clear, and so does a handler:
  // the unwinder that enters it runs under them itself.
  auto StartsClear = [&](const MedVar &V) {
    return (TargetArch == Arch::X86 || TargetArch == Arch::X64) &&
           (V.Kind == MedVar::Reg || V.Kind == MedVar::Flag) &&
           V.RegOff == x86reg::DF;
  };
  // What it leaves in such a view where it enters block \p Root: nothing the
  // function can rely on, but for that flag and the return register of a
  // local unwind.
  auto UnwinderValue = [&](int Root, const MedVar &V) {
    if (StartsClear(V))
      return MedVar::makeConst(0, V.Size, ConstantAddressProvenance::Scalar);
    if (Func.Blocks[Root].Role == MedBlockRole::HandlerResume &&
        Func.SEHResumeReturnValue && V.Kind == MedVar::Reg && V.Size &&
        V.RegOff >= TRI.IntReturnReg &&
        V.RegOff + V.Size <= TRI.IntReturnReg + TRI.PointerSize)
      return MedVar::makeConst(
          (*Func.SEHResumeReturnValue >> (8 * (V.RegOff - TRI.IntReturnReg))) &
              llvm::maskTrailingOnes<uint64_t>(8 * V.Size),
          V.Size, ConstantAddressProvenance::Scalar);
    return MedVar::makeUnspecified(V.Size, TargetArch);
  };
  auto IsSEHRestored = [&](const MedVar &V) {
    if (TargetArch == Arch::X86)
      return HasX86RegistrationFrame && V.Kind == MedVar::Reg &&
             V.RegOff == TRI.FramePointer && V.Size == TRI.PointerSize;
    return IsNonvolatile(V);
  };
  auto IsFullStackPointer = [&](const MedVar &V) {
    return V.Kind == MedVar::Reg && V.RegOff == TRI.StackPointer &&
           V.Size == TRI.PointerSize;
  };

  // ARM and AArch64 termination handlers are separate functions that read
  // this one's callee-saved registers, which the unwinder restores to their
  // values where the exception struck, and so are filter callbacks, for which
  // `__C_specific_handler` restores them from the dispatcher's context. Track
  // each full-width callee-saved register through the blocks of every finally
  // and filter scope; a callback of several scopes needs one value for all of
  // them.
  const bool ARMTableSEH =
      (TargetArch == Arch::ARM || TargetArch == Arch::AArch64) &&
      Low.ExceptionMetadata && Low.ExceptionMetadata->SEH;
  // A guarded range's part of one block.
  struct ProtectedPart {
    int Block = -1;
    ExceptionAddressRange Range;
    bool Filter = false;
  };
  std::map<va_t, std::vector<ProtectedPart>> SEHFuncletProtected;
  std::set<int> SEHFuncletTrackedIds;
  std::optional<int64_t> SEHFuncletFrame;
  if (ARMTableSEH) {
    const ExceptionFunction &EH = *Low.ExceptionMetadata;
    std::set<va_t> Refused;
    std::map<va_t, SEHScopeKind> Roles;
    for (const SEHScopeRecord &Scope : EH.SEH->Scopes) {
      if ((Scope.Kind != SEHScopeKind::Finally &&
           Scope.Kind != SEHScopeKind::Filter) ||
          !Scope.FilterOrFinallyVA || EH.ownsCode(Scope.FilterOrFinallyVA))
        continue;
      const va_t Funclet = Scope.FilterOrFinallyVA;
      // One callback of both kinds is no contract the runtime keeps.
      if (const auto [Role, New] = Roles.emplace(Funclet, Scope.Kind);
          !New && Role->second != Scope.Kind) {
        Refused.insert(Funclet);
        continue;
      }
      const auto Range = getSemanticSEHGuardedRange(Scope, TargetArch, EH);
      if (Scope.ParseStatus != ExceptionParseStatus::Complete || !Range) {
        Refused.insert(Funclet);
        continue;
      }
      auto &Parts = SEHFuncletProtected[Funclet];
      const size_t Before = Parts.size();
      for (int B = 0; B < N; ++B)
        if (Func.Blocks[B].StartAddr < Range->End &&
            Func.Blocks[B].EndAddr > Range->Begin)
          Parts.push_back({B, *Range, Scope.Kind == SEHScopeKind::Filter});
      if (Parts.size() == Before)
        Refused.insert(Funclet);
    }
    for (va_t Funclet : Refused)
      SEHFuncletProtected.erase(Funclet);
    // AArch64 also passes the handler the establisher frame, the stack
    // pointer the prologue leaves for the body. Where the protected ranges
    // run on exactly that stack pointer, it is their stack pointer.
    if (TargetArch == Arch::AArch64 && !SEHFuncletProtected.empty())
      if (const auto Frame = coff_loader::decodeARM64UnwindFrame(EH))
        SEHFuncletFrame = -static_cast<int64_t>(Frame->StackBytes);
    if (!SEHFuncletProtected.empty())
      for (const auto &[Id, V] : RegVarOfId)
        if (V.Size == TRI.PointerSize &&
            (TRI.isStackPointer(V.RegOff)
                 ? SEHFuncletFrame && IsFullStackPointer(V)
                 : TRI.isCalleeSaveReg(V.RegOff) ||
                       V.RegOff == TRI.FramePointer))
          SEHFuncletTrackedIds.insert(Id);
  }

  X64LandingPadReads PadReads;
  if (UseItaniumExceptionalFlow && TargetArch == Arch::X64)
    PadReads.collect(Func, TRI, TargetFormat);

  // Step 0: Insert implicit definitions for live-in variables in the entry
  // block.  A variable is live-in to the function when some path from entry
  // uses it before any definition — exactly the values the caller supplies.
  // This is a standard backward liveness fixpoint: a plain "defined earlier in
  // reverse post-order" test is unsound, since a definition in a sibling or
  // return block reaches no use here yet would mask a genuine live-in (e.g. a
  // pointer parameter first read in a loop preheader while a `n==0` exit block
  // also clears that register).
  {
    // Per-block upward-exposed uses (read before any local definition) and
    // kills (definitions, alias-expanded), plus a representative MedVar per Id
    // for materialising the self-copy.
    std::vector<std::set<int>> UEVar(N), VarKill(N);
    std::map<int, MedVar> VarOfId;
    const auto Regparm = i386LinuxRegparmRegisters();
    for (int B = 0; B < N; ++B) {
      std::set<int> &Kill = VarKill[B];
      for (auto &Op : Func.Blocks[B].Ops) {
        for (uint8_t I = 0; I < Op.NumInputs; ++I) {
          const auto &Inp = Op.Inputs[I];
          if (Inp.Id >= 0 && !Kill.count(Inp.Id)) {
            UEVar[B].insert(Inp.Id);
            VarOfId.try_emplace(Inp.Id, Inp);
          }
        }
        // A physical x86 CALL reads SP to write its return slot, even when
        // none of its source arguments mention SP. Keep that use live across
        // handler roots before a later explicit restore overwrites SP. The
        // existing SEH frame proof then supplies the handler's frame value.
        if (TRI.CallPushesReturnAddress &&
            (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)) {
          const auto Bias =
              sourceCallReturnAddressBias(Image, TargetArch, Op.Addr);
          if (!Bias || *Bias != 0)
            if (auto It = RegOffToIds.find(TRI.StackPointer);
                It != RegOffToIds.end())
              for (int Id : It->second) {
                const auto &View = RegVarOfId.at(Id);
                if (IsFullStackPointer(View) && !Kill.count(Id)) {
                  UEVar[B].insert(Id);
                  VarOfId.try_emplace(Id, View);
                }
              }
        }
        // A partial call clobber reads the pre-call value to retain its ABI-
        // preserved low prefix.  Account for that hidden use before applying
        // the call's kill, otherwise a first-use v8-v15 Q view would lack its
        // live-in definition.
        for (int Id : CallClobberedIds(Op)) {
          auto It = RegVarOfId.find(Id);
          if (It == RegVarOfId.end())
            continue;
          uint16_t Prefix =
              goCallKeptBytes(Op, TRI, It->second.RegOff, It->second.Size)
                  .value_or(TRI.callPreservedPrefixSize(
                      It->second.RegOff, It->second.Size, TargetFormat));
          if (Prefix > 0 && Prefix < It->second.Size && !Kill.count(Id)) {
            UEVar[B].insert(Id);
            VarOfId.try_emplace(Id, It->second);
          }
        }
        if (Op.Output.Id >= 0 && Op.Output.Size > 0) {
          Kill.insert(Op.Output.Id);
          if (Op.Output.Kind == MedVar::Reg) {
            auto It = RegOffToIds.find(Op.Output.RegOff);
            if (It != RegOffToIds.end())
              for (int Id : It->second) {
                // A partial write (`mov r9w, ...`) leaves the upper bytes of
                // a wider view live: a later full read still takes them from
                // the caller. On i386 only preserve those incoming bytes
                // in the kernel's argument registers. An ordinary cdecl
                // caller supplies no such word.
                auto View = RegVarOfId.find(Id);
                if (View == RegVarOfId.end() ||
                    View->second.Size <= Op.Output.Size ||
                    (TargetArch != Arch::X64 &&
                     !llvm::is_contained(Regparm, Op.Output.RegOff)))
                  Kill.insert(Id);
              }
          }
        }
        for (const MedVar &Aux : Op.IntrinsicOutputs)
          if (Aux.Id >= 0 && Aux.Size > 0)
            Kill.insert(Aux.Id);
        llvm::ArrayRef<int> Clobbered = CallClobberedIds(Op);
        Kill.insert(Clobbered.begin(), Clobbered.end());
      }
    }

    // An ARM64 filter can read the parent's X29 even when there is no
    // instruction reading it after an earlier except arm rejoins. Keep
    // that use live through the join so the normal and unwound versions
    // both reach the frame proof. A local write still needs its own proof.
    if (TargetArch == Arch::AArch64 && !SEHFuncletProtected.empty())
      for (int Id : SEHFuncletTrackedIds) {
        const MedVar &V = RegVarOfId.at(Id);
        if (V.RegOff != TRI.FramePointer)
          continue;
        for (const auto &[Funclet, Parts] : SEHFuncletProtected)
          for (const ProtectedPart &Part : Parts)
            if (Part.Filter && !VarKill[Part.Block].count(Id)) {
              UEVar[Part.Block].insert(Id);
              VarOfId.try_emplace(Id, V);
            }
      }

    // Each live-in fact crosses a predecessor edge only once. The transfer
    // UEVar[B] union (LiveOut[B] - VarKill[B]) distributes over individual
    // variables, so propagating only new facts reaches the same least fixpoint
    // without rebuilding successor unions or revisiting unchanged facts.
    auto LiveIn = std::move(UEVar);
    // Self-edges cannot add another block's uses to a single-block function.
    if (N > 1) {
      std::queue<std::pair<int, int>> Pending;
      for (auto It = RPO.rbegin(); It != RPO.rend(); ++It) {
        const int B = *It;
        if (B == VirtualRoot)
          continue;
        for (int Id : LiveIn[B])
          Pending.emplace(B, Id);
      }
      while (!Pending.empty()) {
        const auto [B, Id] = Pending.front();
        Pending.pop();
        for (int P : FlowPreds[B]) {
          // The synthetic root joins dominance, not machine-entry values.
          if (P == VirtualRoot)
            continue;
          // A write after the first fault kills only the ordinary live-in.
          if (VarKill[P].count(Id)) {
            if (PadReads.empty() || !IsExceptionalTarget[B])
              continue;
            const auto *Read = PadReads.read(P, B, Id);
            if (!Read || Read->DefinedBefore || Read->Ambiguous)
              continue;
          }
          if (LiveIn[P].insert(Id).second)
            Pending.emplace(P, Id);
        }
      }
    }

    std::map<int, uint64_t> SEHFrameOffsets;
    std::set<int> CxxContinuationRoots;
    std::set<int> LocalUnwindRoots;
    for (int B = 0; B < N; ++B)
      if (Func.Blocks[B].Role == MedBlockRole::HandlerResume)
        LocalUnwindRoots.insert(B);
    // Whether a local unwind enters block \p B through one of those.
    const auto Resumed = [&](int B) {
      return llvm::any_of(Func.Blocks[B].Preds, [&](int Pred) {
        return Func.Blocks[Pred].Role == MedBlockRole::HandlerResume;
      });
    };
    // Go's runtime resumes a frame that deferred at its `deferreturn` call on
    // the frame's own stack pointer (runtime.recovery), the one its pcsp table
    // reaches (GoFunctionEH::FrameSize), where no branch or exceptional edge
    // gives the block a frame: open-coded defers register no call site.
    if (Low.ExceptionMetadata && Low.ExceptionMetadata->Go &&
        Low.ExceptionMetadata->Go->DeferReturnOffset &&
        Low.ExceptionMetadata->Go->FrameSize &&
        *Low.ExceptionMetadata->Go->FrameSize > 0) {
      const va_t Resume = Low.ExceptionMetadata->CodeRange.Begin +
                          *Low.ExceptionMetadata->Go->DeferReturnOffset;
      for (int B = 1; B < N; ++B)
        if (IsRoot[B] && Func.Blocks[B].StartAddr == Resume)
          SEHFrameOffsets[B] =
              static_cast<uint64_t>(*Low.ExceptionMetadata->Go->FrameSize);
    }
    // The ARM64 catch-all may resume at the same result load as the
    // ordinary cleanup. X29 on both edges names the incoming SP minus
    // the fixed offset, even when a direct resume bypasses the PHI copies.
    if (TargetArch == Arch::AArch64 && Image && Low.ExceptionMetadata &&
        !Low.CxxContinuationEntries.empty()) {
      auto Plan = coff_loader::arm64NestedCatch(*Image, *Low.ExceptionMetadata);
      if (Plan && Plan->Parent == Low.Entry &&
          llvm::any_of(Low.CxxContinuationEntries, [&](const auto &E) {
            return E.Target == Plan->SharedReturn;
          })) {
        const auto SP = llvm::find_if(RegVarOfId, [&](const auto &V) {
          return IsFullStackPointer(V.second);
        });
        if (SP != RegVarOfId.end())
          for (int B = 1; B < N; ++B) {
            if (IsRoot[B] || Func.Blocks[B].StartAddr != Plan->SharedReturn)
              continue;
            for (int Id : LiveIn[B]) {
              const auto V = VarOfId.find(Id);
              if (V != VarOfId.end() && V->second.Kind == MedVar::Reg &&
                  V->second.RegOff == TRI.FramePointer &&
                  V->second.Size == TRI.PointerSize) {
                SharedStackFrames.try_emplace(
                    B, 1, SharedFrame{V->second, SP->second, Plan->FPBelowSP});
                break;
              }
            }
          }
      } else if (SEHFrameUse == LowSEHFrameUse::SourceProjection) {
        if (!Plan && Low.ExceptionMetadata->Cxx &&
            Low.ExceptionMetadata->Cxx->IsCatchFunclet) {
          const auto Resume = Low.CxxContinuationEntries.front().Target;
          const auto Parent = TRI.integerParamRegs(BinaryFormat::COFF)[1];
          for (int B = 1; B < N; ++B) {
            if (Func.Blocks[B].StartAddr != Resume)
              continue;
            for (int Id : LiveIn[B]) {
              const auto It = VarOfId.find(Id);
              if (It != VarOfId.end() && It->second.Kind == MedVar::Reg &&
                  It->second.RegOff != TRI.StackPointer &&
                  It->second.RegOff != TRI.FramePointer &&
                  !(IsRoot[B] && It->second.RegOff == Parent))
                throw LowToMedConversionError(
                    "a volatile input reaches an ARM64 C++ catch continuation");
            }
          }
        }
        if (const auto Frame = sharedARM64CxxFrame(Low, *Image)) {
          const auto SP = llvm::find_if(RegVarOfId, [&](const auto &V) {
            return IsFullStackPointer(V.second);
          });
          const auto FP = llvm::find_if(RegVarOfId, [&](const auto &V) {
            return V.second.Kind == MedVar::Reg &&
                   V.second.RegOff == TRI.FramePointer &&
                   V.second.Size == TRI.PointerSize;
          });
          if (SP == RegVarOfId.end() || FP == RegVarOfId.end())
            throw LowToMedConversionError(
                "missing ARM64 C++ shared parent frame registers");
          std::set<va_t> Resumes;
          for (const auto &E : Low.CxxContinuationEntries)
            Resumes.insert(E.Target);
          for (int B = 1; B < N; ++B) {
            if (!Resumes.erase(Func.Blocks[B].StartAddr))
              continue;
            // No predecessor executes its PHI copies on a direct resume.
            // Each loop arm may reload a stack slot, but none inherits
            // temporaries, status flags or registers besides SP and X29.
            for (int Id : LiveIn[B]) {
              const auto V = VarOfId.find(Id);
              if (V == VarOfId.end() || (V->second.Kind != MedVar::Stack &&
                                         Id != SP->first && Id != FP->first))
                throw LowToMedConversionError(
                    "unproved input to a shared ARM64 C++ continuation");
            }
            if (Func.Blocks[B].Preds.empty())
              continue; // already seeded at its separate entry
            auto &Bases = SharedStackFrames[B];
            Bases.push_back({SP->second, SP->second, Frame->StackBytes});
            Bases.push_back(
                {FP->second, SP->second, *Frame->FramePointerBytes});
          }
          if (!Resumes.empty())
            throw LowToMedConversionError(
                "missing ARM64 C++ shared continuation");
        }
      }
    }
    if (TargetArch == Arch::X64 && Low.ExceptionMetadata &&
        Low.ExceptionMetadata->Cxx && !Low.CxxContinuationEntries.empty()) {
      for (int B = 1; B < N; ++B) {
        if (!llvm::any_of(Low.CxxContinuationEntries, [&](const auto &Entry) {
              return Entry.Target == Func.Blocks[B].StartAddr;
            }))
          continue;
        std::vector<int> Protected;
        std::map<int, std::set<va_t>> Calls;
        auto FrameBytes = proveSEHEstablisherFrame(
            Low, Func, Func.Blocks[B].StartAddr, TRI, !IsRoot[B],
            /*LocalUnwindDigest=*/{}, /*CxxContinuation=*/true, &Protected,
            &Calls,
            // The runtime resumes on the frame of the invocation, in C too.
            SEHFrameUse == LowSEHFrameUse::SourceProjection
                ? LowSEHFrameUse::SourceIdentity
                : SEHFrameUse);
        if (!IsRoot[B]) {
          // A catch can resume at a block that ordinary jumps reach too.
          // Both paths have the same certified SP. Reconstruct it at the
          // join, which the catch enters without executing a predecessor's
          // PHI copies.
          if (FrameBytes)
            for (int Id : LiveIn[B]) {
              const auto V = VarOfId.find(Id);
              if (V == VarOfId.end() || !IsFullStackPointer(V->second))
                continue;
              SharedStackFrames.try_emplace(
                  B, 1, SharedFrame{V->second, V->second, *FrameBytes});
              break;
            }
          continue;
        }
        CxxContinuationRoots.insert(B);
        SEHProtected[B] = std::move(Protected);
        if (!Calls.empty())
          CxxProtectedCalls[B] = std::move(Calls);
        if (FrameBytes)
          SEHFrameOffsets[B] = *FrameBytes;
        else
          SEHProtectedSPRoots.insert(B);
        for (int Id : LiveIn[B])
          if (auto V = VarOfId.find(Id); V != VarOfId.end()) {
            if (TRI.isStackPointer(V->second.RegOff) &&
                V->second.Kind == MedVar::Reg && !IsFullStackPointer(V->second))
              throw LowToMedConversionError(
                  "Windows C++ continuation has a partial stack pointer");
            if (IsSEHRestored(V->second) ||
                (SEHProtectedSPRoots.count(B) && IsFullStackPointer(V->second)))
              SEHTrackedIds.insert(Id);
          }
      }
    }
    if (TargetArch == Arch::X64 && Low.ExceptionMetadata &&
        Low.ExceptionMetadata->SEH) {
      // LowIR is immutable throughout this conversion. Hash all predecessors
      // once, even when many handlers consume the same local-unwind receipts.
      const std::string LocalUnwindDigest =
          Low.SEHLocalUnwindContinuations.empty()
              ? std::string{}
              : lowSEHFrameDependencyDigest(
                    Low,
                    Low.SEHLocalUnwindContinuations.front().CalleeDependencies,
                    SEHFrameCallees,
                    Low.SEHLocalUnwindContinuations.front().UsesRuntimeMemory
                        ? SEHRuntimeMemory
                        : nullptr);
      for (const auto &Evidence : Low.SEHLocalUnwindContinuations)
        if (LocalUnwindDigest.empty() ||
            (Evidence.UsesRuntimeMemory && !SEHRuntimeMemory) ||
            Evidence.UsesRuntimeMemory !=
                Low.SEHLocalUnwindContinuations.front().UsesRuntimeMemory ||
            Evidence.CalleeDependencies !=
                Low.SEHLocalUnwindContinuations.front().CalleeDependencies)
          throw LowToMedConversionError(
              "Windows SEH establisher frame: stale local-unwind callee proof");
      std::optional<std::set<LowOpSite>> ProbedAllocations;
      for (int B = 0; B < N; ++B) {
        const va_t Address = RuntimeEntryOf(B);
        const bool IsSEHHandler =
            std::any_of(Func.Blocks[B].ExceptionalPreds.begin(),
                        Func.Blocks[B].ExceptionalPreds.end(),
                        [](const ExceptionalEdge &E) {
                          return E.Kind == ExceptionalEdgeKind::SEHHandler;
                        });
        const bool IsLocalUnwindTarget =
            Func.SEHHandlerUnwindTargets.count(Address) ||
            llvm::any_of(
                Low.SEHLocalUnwindContinuations,
                [&](const auto &Call) { return Call.Target == Address; });
        if (!IsSEHHandler && !IsLocalUnwindTarget)
          continue;
        bool NeedsFrame = IsLocalUnwindTarget;
        const MedVar *LiveSP = nullptr;
        for (int Id : LiveIn[B]) {
          auto V = VarOfId.find(Id);
          if (V == VarOfId.end() || V->second.Kind != MedVar::Reg ||
              V->second.RegOff != TRI.StackPointer)
            continue;
          if (V->second.Size != TRI.PointerSize)
            throw LowToMedConversionError(
                "Windows SEH establisher frame: handler is not an isolated "
                "full-width SP root");
          NeedsFrame = true;
          LiveSP = &V->second;
        }
        if (!NeedsFrame)
          continue;
        // Ordinary flow and runtime resumption must agree on the same frame.
        // A runtime-only continuation is a real root: its SP is the proved
        // target frame, not a second ordinary function-entry SP.  The decoded
        // edge from code after a replaced local unwind still has to agree.
        const bool DecodedEntry =
            llvm::any_of(Low.Blocks, [&](const LowBlock &L) {
              return L.StartAddr == Address && !L.Preds.empty();
            });
        bool UnresolvedEntries = false;
        // The allocations a page probe checked, found where the first
        // handler needs them.
        if (!ProbedAllocations) {
          size_t Work = limits::kMaxSEHEstablisherFrameWork;
          ProbedAllocations =
              Image ? x64_stack_probe::probedAllocationSites(Low, *Image, Work)
                    : std::set<LowOpSite>{};
        }
        const auto FrameBytes = proveSEHEstablisherFrame(
            Low, Func, Address, TRI,
            /*OrdinaryEntry=*/!IsRoot[B] || DecodedEntry, LocalUnwindDigest,
            /*CxxContinuation=*/false, nullptr, nullptr, SEHFrameUse,
            &UnresolvedEntries, &*ProbedAllocations);
        Func.HasUnresolvedSEHFrame |= UnresolvedEntries;
        if (!IsRoot[B]) {
          // The dispatcher enters without a predecessor's PHI copies, so the
          // block computes the SP that both ways in bring.  A local unwind
          // enters through a block of its own.
          if (UnresolvedEntries && (IsSEHHandler || !Resumed(B)))
            SharedSourceSPRoots.insert(B);
          else if (FrameBytes && LiveSP)
            SharedStackFrames.try_emplace(
                B, 1, SharedFrame{*LiveSP, *LiveSP, *FrameBytes});
          continue;
        }
        if (FrameBytes)
          SEHFrameOffsets[B] = *FrameBytes;
        else
          SEHProtectedSPRoots.insert(B);
        if (IsLocalUnwindTarget)
          LocalUnwindRoots.insert(B);
      }
    }

    if (Func.HasUnresolvedSEHFrame)
      x86_seh::seedSourceEntries(Func, Low, LiveIn, VarOfId, TargetArch);

    // ARM and AArch64 have no decoded-frame proof here. Their unwinder
    // resumes an except handler with the protected frame's SP as well: the SP
    // live throughout the protected range, where no protected operation
    // moves it.
    if (ARMTableSEH)
      for (int Root : Roots)
        // A termination handler's local unwind resumes the function the same
        // way, on the frame of the ranges such handlers end.
        if (LocalUnwindRoots.count(Root) ||
            (Root != 0 && llvm::any_of(Func.Blocks[Root].ExceptionalPreds,
                                       [](const ExceptionalEdge &E) {
                                         return E.Kind ==
                                                ExceptionalEdgeKind::SEHHandler;
                                       })))
          SEHProtectedSPRoots.insert(Root);

    const auto EntryGP = Image && Image->Arch == TargetArch && Image->MIPS
                             ? Image->MIPS->EntryGP
                             : std::nullopt;
    // The full result register where a return is reached from the start of
    // block \p Entry with what it holds there, and no instruction reads that.
    const auto ResultReturnedFrom = [&](int Entry) -> const MedVar * {
      const auto Ids = RegOffToIds.find(TRI.IntReturnReg);
      const MedVar *Result = nullptr;
      if (Ids != RegOffToIds.end())
        for (int Id : Ids->second)
          if (const MedVar &View = RegVarOfId.at(Id);
              View.Size == TRI.PointerSize && !LiveIn[Entry].count(Id))
            Result = &View;
      if (!Result)
        return nullptr;
      std::vector<int> Work{Entry};
      std::set<int> Seen{Entry};
      while (!Work.empty()) {
        const int B = Work.back();
        Work.pop_back();
        if (VarKill[B].count(Result->Id))
          continue;
        if (llvm::any_of(Func.Blocks[B].Ops, [](const MedOp &Op) {
              return Op.Opcode == NdOp::RETURN;
            }))
          return Result;
        for (int S : FlowSuccs[B])
          if (Seen.insert(S).second)
            Work.push_back(S);
      }
      return nullptr;
    };
    // Where in the function the unwinder may leave it for block \p Entry, and
    // the restored registers live into that block.
    const auto ProtectRuntimeEntry = [&](int Entry) {
      if (!(TargetArch == Arch::X64 || ARMTableSEH || HasX86SEHFrame) ||
          !Low.ExceptionMetadata ||
          !(Low.ExceptionMetadata->SEH || HasX86SEHFrame))
        return;
      const ExceptionFunction &EH = *Low.ExceptionMetadata;
      std::vector<int> Protected;
      bool Complete = true;
      // CFGBuilder owns registration try-level interpretation. Reuse its
      // exceptional predecessor set rather than inventing x86 scope ranges.
      // The personality calls a filter and a finally block with the frame's
      // EBP as well, and resumes at an except handler with it.
      if (HasX86SEHFrame) {
        for (const ExceptionalEdge &Edge : Func.Blocks[Entry].ExceptionalPreds)
          if (Edge.Kind == ExceptionalEdgeKind::SEHHandler ||
              Edge.Kind == ExceptionalEdgeKind::SEHFilter ||
              Edge.Kind == ExceptionalEdgeKind::SEHFinally) {
            if (Edge.BlockId < 0 || Edge.BlockId >= N) {
              Complete = false;
              break;
            }
            Protected.push_back(Edge.BlockId);
          }
      }
      std::vector<ExceptionAddressRange> Ranges;
      const auto Protect = [&](const ExceptionAddressRange &Range) {
        Ranges.push_back(Range);
        for (int B = 0; B < N; ++B)
          if (Func.Blocks[B].StartAddr < Range.End &&
              Func.Blocks[B].EndAddr > Range.Begin)
            Protected.push_back(B);
      };
      if (!HasX86SEHFrame && EH.SEH) {
        const va_t Address = RuntimeEntryOf(Entry);
        // A termination handler that unwinds to this block runs for the scopes
        // that name it, and one that is no scope's own, such as one nested in
        // a handler, for any of them.
        const auto Named = Func.SEHUnwindingHandlers.find(Address);
        const std::set<va_t> Unwinding =
            Named == Func.SEHUnwindingHandlers.end() ? std::set<va_t>{}
                                                     : Named->second;
        const auto EndsIn = [&](const SEHScopeRecord &Scope) {
          return Scope.Kind == SEHScopeKind::Finally &&
                 EH.codeChunkContaining(Scope.GuardedRange);
        };
        const bool AnyScope = llvm::any_of(Unwinding, [&](va_t Handler) {
          return llvm::none_of(EH.SEH->Scopes, [&](const auto &Scope) {
            return EndsIn(Scope) && Scope.FilterOrFinallyVA == Handler;
          });
        });
        for (const SEHScopeRecord &Scope : EH.SEH->Scopes) {
          if (Scope.HandlerVA != Address &&
              !(EndsIn(Scope) && !Unwinding.empty() &&
                (AnyScope || Unwinding.count(Scope.FilterOrFinallyVA))))
            continue;
          auto Range = getSemanticSEHGuardedRange(Scope, TargetArch, EH);
          if (Scope.ParseStatus != ExceptionParseStatus::Complete || !Range) {
            Complete = false;
            break;
          }
          Protect(*Range);
        }
        // The function runs such a handler itself where a scope ends in
        // order, and the unwind then finds the registers as at that call.
        for (const MedBlock &Block : Func.Blocks)
          for (const MedOp &Op : Block.Ops)
            if (Op.Opcode == NdOp::CALL && Op.NumInputs &&
                Op.Inputs[0].isConst() &&
                Unwinding.count(Op.Inputs[0].ConstVal))
              Protect({Op.Addr, Op.Addr + 1});
      }
      if (!Complete || Protected.empty())
        return;
      SEHProtected[Entry] = std::move(Protected);
      if (!Ranges.empty())
        SEHProtectedRanges[Entry] = std::move(Ranges);
      for (int Id : LiveIn[Entry])
        if (auto V = VarOfId.find(Id);
            V != VarOfId.end() &&
            (IsSEHRestored(V->second) || (SEHProtectedSPRoots.count(Entry) &&
                                          IsFullStackPointer(V->second))))
          SEHTrackedIds.insert(Id);
    };
    for (int Root : Roots) {
      if (Root != 0) {
        NonEntryRootLiveIns.insert(LiveIn[Root].begin(), LiveIn[Root].end());
        ProtectRuntimeEntry(Root);
      }
      std::vector<MedOp> InitOps;
      // An x86 filter or finally block is entered by the personality too, with
      // no callee-saved register of the faulting code.
      const bool IsCxxHandlerRoot =
          Root != 0 && RegistrationRoots.isCxxHandler(Func.Blocks[Root]);
      const auto RestoredCxxSP =
          Root == 0 ? std::nullopt
                    : RegistrationRoots.restoredStack(Func.Blocks[Root]);
      const auto SEHEntry = Root == 0
                                ? std::nullopt
                                : RegistrationRoots.sehEntry(Func.Blocks[Root]);
      const bool IsWindowsRuntimeRoot =
          SEHEntry.has_value() || CxxContinuationRoots.count(Root) ||
          LocalUnwindRoots.count(Root) ||
          (Root != 0 &&
           (IsCxxHandlerRoot || RestoredCxxSP ||
            std::any_of(Func.Blocks[Root].ExceptionalPreds.begin(),
                        Func.Blocks[Root].ExceptionalPreds.end(),
                        [&](const ExceptionalEdge &E) {
                          return E.Kind == ExceptionalEdgeKind::SEHHandler ||
                                 (HasX86SEHFrame &&
                                  (E.Kind == ExceptionalEdgeKind::SEHFilter ||
                                   E.Kind == ExceptionalEdgeKind::SEHFinally));
                        })));
      if (IsWindowsRuntimeRoot)
        SEHHandlerRoots.insert(Root);
      const bool IsItaniumEHRoot =
          !Func.Blocks[Root].ExceptionalPreds.empty() &&
          Func.ExceptionMetadata && Func.ExceptionMetadata->Itanium &&
          Func.ExceptionMetadata->Itanium->IsCallSiteAddressForm;
      for (int Id : LiveIn[Root]) {
        auto VIt = VarOfId.find(Id);
        if (VIt == VarOfId.end())
          continue;
        MedOp Init;
        Init.Opcode = NdOp::COPY;
        Init.Output = VIt->second;
        MedVar Input = VIt->second;
        if (EntryGP && Root == 0 &&
            Func.Blocks[Root].ExceptionalPreds.empty() &&
            Input.Kind == MedVar::Reg && Input.RegOff == mipsreg::GP &&
            Input.Size == TRI.FullRegWidth)
          Input = MedVar::makeConst(*EntryGP, Input.Size,
                                    ConstantAddressProvenance::Address);
        if (ELFv2 && Root == 0 && EntryContext &&
            EntryContext->LocalEntryOffset && !LocalEntry &&
            Input.Kind == MedVar::Reg && Input.Size == ppc_elf::WordSize &&
            Input.RegOff == integerreg::gpr(ppc_elf::GlobalEntryRegister))
          Input = MedVar::makeConst(Func.Entry, Input.Size,
                                    ConstantAddressProvenance::AddressFragment);
        if ((isPowerPC64ELFv1(TargetArch) || LocalEntry) &&
            Input.Kind == MedVar::Reg && Input.RegOff == TOCRegister &&
            Input.Size == ppc_elf::WordSize) {
          if (Root != 0 || !EntryContext || !EntryContext->TOC)
            throw LowToMedConversionError("PPC64 entry TOC is unresolved");
          // TOCs commonly sit 32 KiB beyond the GOT, outside any mapped byte.
          // The signed displacement in the code identifies the final object.
          const va_t TOC = *EntryContext->TOC;
          const auto Anchor = linkedGlobalPointerAnchor(*Image, TOC);
          Input = MedVar::makeConst(
              TOC, Input.Size,
              Anchor || Image->isDataAddress(TOC)
                  ? ConstantAddressProvenance::DataAddress
                  : ConstantAddressProvenance::AddressFragment,
              Anchor.value_or(InvalidVA));
        }
        if (isPowerPC64ELFv1(TargetArch) && Input.Kind == MedVar::Reg &&
            Input.RegOff == integerreg::gpr(ppc_elf::EnvironmentRegister) &&
            Input.Size == ppc_elf::WordSize) {
          if (Root != 0 || !EntryContext || !EntryContext->Environment ||
              (*EntryContext->Environment &&
               !Image->isDataAddress(*EntryContext->Environment)))
            throw LowToMedConversionError(
                "PPC64 ELFv1 entry environment is unresolved");
          const va_t Environment = *EntryContext->Environment;
          Input = MedVar::makeConst(Environment, Input.Size,
                                    Environment
                                        ? ConstantAddressProvenance::DataAddress
                                        : ConstantAddressProvenance::Scalar);
        }
        const bool Callback =
            SEHEntry.value_or(false) || IsCxxHandlerRoot ||
            std::any_of(Func.Blocks[Root].ExceptionalPreds.begin(),
                        Func.Blocks[Root].ExceptionalPreds.end(),
                        [](const ExceptionalEdge &Edge) {
                          return Edge.Kind == ExceptionalEdgeKind::SEHFilter ||
                                 Edge.Kind == ExceptionalEdgeKind::SEHFinally;
                        });
        RegistrationRoots.initialize(Init, Func.Blocks[Root],
                                     IsWindowsRuntimeRoot, Callback,
                                     RestoredCxxSP);
        if (IsItaniumEHRoot && Input.Kind == MedVar::Reg &&
            Input.RegOff == EHExceptionReg) {
          Input.Kind = MedVar::EHException;
          Input.Id = -1;
          Input.SSAVer = 0;
          Input.Size = TRI.PointerSize;
        } else if (IsItaniumEHRoot && EHSelectorReg != 0 &&
                   Input.Kind == MedVar::Reg && Input.RegOff == EHSelectorReg) {
          Input.Kind = MedVar::EHSelector;
          Input.Id = -1;
          Input.SSAVer = 0;
          Input.Size = SelectorBytes;
        }
        // Known rather than a parameter.
        if (StartsClear(Input) && Root == 0 &&
            Func.Blocks[Root].ExceptionalPreds.empty())
          Input = MedVar::makeConst(0, Input.Size,
                                    ConstantAddressProvenance::Scalar);
        // EAX, the exception code, is defined separately.
        if (IsWindowsRuntimeRoot && UnwinderSets(Input))
          Input = UnwinderValue(Root, Input);
        Init.addInput(Input);
        if (Input.Kind == MedVar::EHSelector)
          Init.Opcode = SelectorOpcode(Init.Output);
        if (Input.Kind == MedVar::Reg && Input.RegOff == TRI.StackPointer) {
          auto Offset = SEHFrameOffsets.find(Root);
          if (Offset != SEHFrameOffsets.end()) {
            Init.Opcode = NdOp::INT_SUB;
            Init.addInput(MedVar::makeConst(Offset->second, TRI.PointerSize));
          }
        }
        Init.Addr = Func.Blocks[Root].StartAddr;
        InitOps.push_back(Init);
        LLVM_DEBUG(llvm::dbgs() << "  live-in: " << VIt->second.display()
                                << " (id=" << Id << ")\n");
      }
      // An ARM or AArch64 return reads the link register: that it hands back
      // the result register too shows in no operand.
      if (Func.Blocks[Root].Role == MedBlockRole::HandlerResume &&
          !TRI.ReturnOperandIsValue)
        if (const MedVar *Result = ResultReturnedFrom(Root)) {
          MedOp Init;
          Init.Opcode = NdOp::COPY;
          Init.Output = *Result;
          Init.addInput(UnwinderValue(Root, *Result));
          Init.Addr = Func.Blocks[Root].StartAddr;
          InitOps.push_back(Init);
        }
      auto &RootOps = Func.Blocks[Root].Ops;
      // The function entry's live-in copies are this prefix. Rename records
      // each identity copy's version from it; a later copy is a real write.
      if (Root == 0) {
        const auto &Entry = Func.Blocks.front();
        if ((TargetArch == Arch::X86 || TargetArch == Arch::X64) &&
            Entry.isFunctionEntry(Func.Entry) && Entry.Preds.empty() &&
            Entry.ExceptionalPreds.empty())
          bindX86EntryHighBytes(InitOps, [&](uint64_t Reg) {
            return ndVarToMedVar(NdVar::reg(Reg, 2));
          });
        EntrySeedPrefix = InitOps.size();
      }
      RootOps.insert(RootOps.begin(), InitOps.begin(), InitOps.end());
    }
    PhiLiveIn = std::move(LiveIn);
  }

  for (const auto &[BlockId, Frames] : SharedStackFrames) {
    MedBlock &Block = Func.Blocks[BlockId];
    for (const auto &[Output, IncomingSP, FrameBytes] : Frames) {
      MedOp Restore;
      Restore.Opcode = NdOp::INT_SUB;
      Restore.Output = Output;
      Restore.addInput(IncomingSP);
      Restore.addInput(MedVar::makeConst(FrameBytes, TRI.PointerSize));
      Restore.Addr = Block.StartAddr;
      Block.Ops.insert(Block.Ops.begin(), Restore);
    }
  }
  RegistrationRoots.seedSEHParentFrames(Func);

  // Step 2: Compute dominance frontiers
  std::vector<std::set<int>> DF(GraphN);
  bool HasFrontier = false;
  for (int B = 0; B < N; ++B) {
    // A root's implicit machine-entry edge has no MedBlock predecessor from
    // which a PHI argument could be emitted.  Preserve the existing entry
    // semantics for a root SCC with a real backedge instead of constructing a
    // PHI that silently omits its initial value.  Ordinary multi-root joins are
    // not roots and therefore still receive their complete frontier PHIs.
    if (IsRoot[B])
      continue;
    if (FlowPreds[B].size() < 2)
      continue;
    for (int P : FlowPreds[B]) {
      if (P < 0 || P >= GraphN)
        continue;
      int Runner = P;
      while (Runner != IDom[B] && Runner != -1) {
        DF[Runner].insert(B);
        HasFrontier = true;
        Runner = IDom[Runner];
      }
    }
  }

  // Step 3: Collect all variable definitions per block
  struct Definitions {
    llvm::SmallVector<int, 2> Blocks;
    const MedVar *FirstOutput = nullptr;
  };
  std::map<int, Definitions> VarDefs;
  auto recordDef = [&](int B, int Id, const MedVar *Output = nullptr) {
    auto &Defs = VarDefs[Id];
    if (Output && !Defs.FirstOutput)
      Defs.FirstOutput = Output;
    if (Defs.Blocks.empty() || Defs.Blocks.back() != B)
      Defs.Blocks.push_back(B);
  };
  // Ordinary definitions place PHIs only through the dominance
  // frontier. With no frontier, even a large block needs no index of
  // those definitions. Handler PHIs below still get their runtime input.
  if (HasFrontier) {
    for (int B = 0; B < N; ++B) {
      for (const auto &Op : Func.Blocks[B].Ops) {
        if (Op.Output.Id >= 0 && Op.Output.Size > 0)
          recordDef(B, Op.Output.Id, &Op.Output);
        for (const MedVar &Aux : Op.IntrinsicOutputs)
          if (Aux.Id >= 0 && Aux.Size > 0)
            recordDef(B, Aux.Id, &Aux);
        for (int Id : CallClobberedIds(Op))
          recordDef(B, Id);
      }
    }
  }

  // Even a single predecessor has two outgoing values when the fault
  // precedes a write. Give the pad its own definition so ordinary users
  // continue to see the last write of the block.
  if (!PadReads.empty())
    for (int B = 0; B < N; ++B) {
      if (!IsExceptionalTarget[B])
        continue;
      for (int Id : PhiLiveIn[B]) {
        if (!llvm::any_of(FlowPreds[B],
                          [&](int P) { return PadReads.read(P, B, Id); }))
          continue;
        PhiNode Phi;
        Phi.Output = RegVarOfId.at(Id);
        for (int P : FlowPreds[B])
          if (P != VirtualRoot)
            Phi.Args.emplace_back(P, Phi.Output);
        Func.Blocks[B].Phis.push_back(std::move(Phi));
        recordDef(B, Id);
      }
    }

  // Step 3b: at a handler block ordinary flow also enters, each RAX view is
  // a PHI of the ordinary predecessors' values that takes the exception code
  // on the dispatcher's entry. It defines the view there, so the iterated
  // frontier below places the PHIs that merge it further on.
  if (auto IdsIt = RegOffToIds.find(TRI.IntReturnReg);
      IdsIt != RegOffToIds.end())
    for (const auto &[B, Code] : SharedHandlerCodes)
      for (int Id : IdsIt->second) {
        const MedVar &View = RegVarOfId.at(Id);
        // A view above the low byte would need a shifted code.
        if (View.RegOff != TRI.IntReturnReg)
          continue;
        PhiNode Phi;
        Phi.Output = View;
        for (int P : FlowPreds[B])
          if (P != VirtualRoot)
            Phi.Args.push_back({P, View});
        Phi.ExceptionalEntry = Code;
        Func.Blocks[B].Phis.push_back(std::move(Phi));
        recordDef(B, Id);
      }

  // The runtime SP of a shared source handler is a separate incoming value.
  // Its ordinary predecessors retain their actual SP; neither side grants a
  // constant offset from the function entry.
  for (int B : SharedSourceSPRoots)
    if (auto It = RegOffToIds.find(TRI.StackPointer); It != RegOffToIds.end())
      for (int Id : It->second) {
        x86_seh::mergeSourceHandlerStack(Func.Blocks[B], RegVarOfId.at(Id),
                                         FlowPreds[B], VirtualRoot, TargetArch);
        recordDef(B, Id);
      }

  // Step 4: Insert phi nodes
  std::vector<llvm::DenseSet<int>> PreplacedPhis(N);
  for (int B = 0; B < N; ++B)
    for (const auto &Phi : Func.Blocks[B].Phis)
      PreplacedPhis[B].insert(Phi.Output.Id);
  // Each variable walks its iterated frontier once, including handler PHIs
  // already present above. Keep the original FIFO order of definition blocks.
  std::vector<int> LastVisitedVariable(N, -1);
  llvm::SmallVector<int, 16> Worklist;
  const bool HasHandlerDefs = !SharedHandlerCodes.empty() ||
                              !SharedSourceSPRoots.empty() || !PadReads.empty();
  for (const auto &[VarId, Defs] : VarDefs) {
    const auto Reg = RegVarOfId.find(VarId);
    const MedVar *Var =
        Reg == RegVarOfId.end() ? Defs.FirstOutput : &Reg->second;
    // Only temporaries have complete explicit uses here. ABI recovery may
    // still discover implicit uses of machine registers and stack carriers.
    const bool Temporary = Var && Var->Kind == MedVar::Temp;

    Worklist.assign(Defs.Blocks.begin(), Defs.Blocks.end());
    // Ordinary definitions arrived in block order. A handler can add an
    // earlier block, including one already recorded for this variable.
    if (HasHandlerDefs && !llvm::is_sorted(Worklist)) {
      llvm::sort(Worklist);
      Worklist.erase(std::unique(Worklist.begin(), Worklist.end()),
                     Worklist.end());
    }
    for (size_t I = 0; I < Worklist.size(); ++I) {
      int B = Worklist[I];
      for (int D : DF[B]) {
        if (D < 0 || D >= N)
          continue;
        if (Temporary && !PhiLiveIn[D].contains(VarId))
          continue;
        if (LastVisitedVariable[D] != VarId) {
          LastVisitedVariable[D] = VarId;
          Worklist.push_back(D);
          // Step 3b already placed this variable's PHI at a shared handler.
          if (PreplacedPhis[D].contains(VarId))
            continue;
          const MedVar PhiVar = Var ? *Var : MedVar{};

          PhiNode Phi;
          Phi.Output = PhiVar;
          for (int P : FlowPreds[D])
            if (P != VirtualRoot)
              Phi.Args.push_back({P, PhiVar});
          Func.Blocks[D].Phis.push_back(std::move(Phi));
        }
      }
    }
  }

  // Step 5: SSA renaming (assign version numbers)
  // Sibling subtrees see the same reaching versions, but each definition
  // needs its own number. Save the replaced versions in traversal order
  // so leaving a block restores its inputs without a stack per variable.
  struct Versions {
    int Next = 0;
    int Current = -1;
  };
  llvm::DenseMap<int, Versions> ById;
  llvm::SmallVector<std::pair<int, int>> Saved;
  // Output version of the function entry's identity copy of this id. A root
  // other than the entry can make that version nonzero. An id with no entry
  // here has no seed: its first write, even version 0, belongs to one path.
  llvm::DenseMap<int, int> EntrySeedVersion;
  // Version 0 is the value a variable holds when a root is entered.  A root
  // other than the entry reads it after the entry's subtree has been
  // renamed, so its definitions start at 1 instead of taking version 0 and
  // becoming what that root reads.
  for (int Id : NonEntryRootLiveIns)
    ById[Id].Next = 1;

  const auto CurrentVersion = [&](int Id) {
    const auto It = ById.find(Id);
    return It == ById.end() ? -1 : It->second.Current;
  };
  const auto GetVersion = [&](int Id) {
    return std::max(0, CurrentVersion(Id));
  };
  const auto NewVersion = [&](int Id) {
    Versions &State = ById[Id];
    Saved.emplace_back(Id, State.Current);
    State.Current = State.Next++;
    return State.Current;
  };

  std::vector<std::vector<int>> DomChildren(GraphN);
  // The root that dominates each block, from which its ways start.
  std::vector<int> RootOf(GraphN, VirtualRoot);
  for (int C = 0; C < GraphN; ++C) {
    if (C != VirtualRoot && IDom[C] != -1 && IDom[C] != C)
      DomChildren[IDom[C]].push_back(C);
  }
  for (int Top : DomChildren[VirtualRoot]) {
    std::vector<int> Work{Top};
    while (!Work.empty()) {
      const int B = Work.back();
      Work.pop_back();
      RootOf[B] = Top;
      Work.insert(Work.end(), DomChildren[B].begin(), DomChildren[B].end());
    }
  }

  std::set<int> SEHFuncletBlocks;
  for (const auto &[Funclet, Parts] : SEHFuncletProtected)
    for (const ProtectedPart &Part : Parts)
      SEHFuncletBlocks.insert(Part.Block);
  std::map<int, std::map<int, int>> SEHFuncletEntryVersions;

  std::set<int> SEHProtectedBlocks;
  for (const auto &[Root, Blocks] : SEHProtected)
    SEHProtectedBlocks.insert(Blocks.begin(), Blocks.end());
  std::map<int, std::map<int, int>> SEHEntryVersions;
  // What a block guarded in part writes to a tracked register, in order: where
  // a range starts inside the block, these say what it holds from there on.
  struct TrackedWrite {
    va_t Addr = InvalidVA;
    int Id = -1;
    int Version = 0;
    /// A handler root's seed, which runs before the block's first instruction.
    bool Seed = false;
  };
  std::map<int, std::vector<TrackedWrite>> SEHTrackedWrites;
  // A root's seed names the value the runtime restores and writes nothing.
  auto IsRootSeed = [&](int B, const MedOp &Op) {
    return Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
           Op.Addr == Func.Blocks[B].StartAddr && IsRoot[B] &&
           Op.Inputs[0].Kind == MedVar::Reg && Op.Inputs[0].Id == Op.Output.Id;
  };
  auto NoteTrackedWrite = [&](int B, const MedOp &Op, int Id, int Version) {
    if ((SEHProtectedBlocks.count(B) && SEHTrackedIds.count(Id)) ||
        (SEHFuncletBlocks.count(B) && SEHFuncletTrackedIds.count(Id)))
      SEHTrackedWrites[B].push_back({Op.Addr, Id, Version, IsRootSeed(B, Op)});
  };
  std::map<std::pair<int, va_t>, std::map<int, int>> CxxCallVersions;
  std::set<std::pair<int, va_t>> CxxThrowingCalls;
  for (const auto &[Root, Blocks] : CxxProtectedCalls)
    for (const auto &[B, Sites] : Blocks)
      for (va_t Site : Sites)
        CxxThrowingCalls.emplace(B, Site);

  struct Frame {
    int B;
    size_t ChildIdx;
    size_t SavedOnEntry;
  };
  std::vector<Frame> Stk;
  Stk.reserve(N);

  // The arguments each block's PHIs take on an edge from each predecessor:
  // (predecessor, PHI, argument) in PHI and argument order.  Renaming does
  // not change a PHI's arguments' predecessors.
  struct PhiEdgeArg {
    int Pred;
    uint32_t Phi;
    uint32_t Arg;
  };
  std::vector<std::vector<PhiEdgeArg>> PhiEdgeArgs(N);
  for (int B = 0; B < N; ++B) {
    const auto &Phis = Func.Blocks[B].Phis;
    for (size_t P = 0; P < Phis.size(); ++P)
      for (size_t A = 0; A < Phis[P].Args.size(); ++A)
        PhiEdgeArgs[B].push_back({Phis[P].Args[A].first,
                                  static_cast<uint32_t>(P),
                                  static_cast<uint32_t>(A)});
    std::stable_sort(PhiEdgeArgs[B].begin(), PhiEdgeArgs[B].end(),
                     [](const PhiEdgeArg &L, const PhiEdgeArg &R) {
                       return L.Pred < R.Pred;
                     });
  }

  auto ProcessBlock = [&](Frame &F) {
    if (F.B == VirtualRoot)
      return;
    if (F.B < 0 || F.B >= N)
      return;
    auto &Blk = Func.Blocks[F.B];
    for (auto &Phi : Blk.Phis) {
      Phi.Output.SSAVer = NewVersion(Phi.Output.Id);
    }
    if (SEHProtectedBlocks.count(F.B))
      for (int Id : SEHTrackedIds)
        SEHEntryVersions[F.B][Id] = GetVersion(Id);
    // -1 when no definition reaches here: version 0 is a register's first
    // definition unless it is live into the function.
    if (SEHFuncletBlocks.count(F.B))
      for (int Id : SEHFuncletTrackedIds)
        SEHFuncletEntryVersions[F.B][Id] = CurrentVersion(Id);
    auto *Fault = PadReads.empty() ? nullptr : PadReads.source(F.B);
    const auto Restores = SharedStackFrames.find(F.B);
    const size_t RestoreCount =
        Restores == SharedStackFrames.end() ? 0 : Restores->second.size();
    for (size_t OpIndex = 0; OpIndex < Blk.Ops.size(); ++OpIndex) {
      auto &Op = Blk.Ops[OpIndex];
      // The entry prefix is only the live-in copies inserted above. An
      // identity copy later in the block forwards some other value.
      const bool EntryIdentity =
          F.B == 0 && OpIndex < EntrySeedPrefix && Op.Opcode == NdOp::COPY &&
          Op.NumInputs == 1 && Op.Output.Kind == MedVar::Reg &&
          Op.Inputs[0].Kind == MedVar::Reg && Op.Inputs[0].Id == Op.Output.Id &&
          Op.Inputs[0].RegOff == Op.Output.RegOff;
      if (Fault && !EntryIdentity && Op.Addr == Fault->First) {
        for (auto &[Id, Read] : Fault->Reads)
          if (const int Current = CurrentVersion(Id);
              !Read.Ambiguous && Current >= 0)
            Read.Version = Current;
        Fault = nullptr;
      }
      if ((Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) &&
          CxxThrowingCalls.count({F.B, Op.Addr}))
        for (int Id : SEHTrackedIds)
          CxxCallVersions[{F.B, Op.Addr}][Id] = GetVersion(Id);
      const bool RuntimeCoordinate =
          hasValidRegistrationRootShape(Op) || OpIndex < RestoreCount;
      for (uint8_t I = 0; I < Op.NumInputs; ++I) {
        // A runtime coordinate defines a new frame value independently of an
        // incoming machine register, including at a resumed parent block.
        auto &In = Op.Inputs[I];
        if (In.Id < 0 || RuntimeCoordinate)
          continue;
        // A preserving i386 write reads its old upper bytes without declaring
        // a register argument. A first full write on a sibling path can
        // already own version zero.
        if (TargetArch == Arch::X86 && I == 0 && Op.Opcode == NdOp::SUBBYTES &&
            Op.NumInputs == 2 && Op.Inputs[1].isConst() &&
            Op.Inputs[1].ConstVal && In.Kind == MedVar::Reg &&
            TRI.isGeneralReg(In.RegOff) && CurrentVersion(In.Id) < 0)
          In = MedVar::makeUnspecified(In.Size, TargetArch);
        else
          In.SSAVer = GetVersion(In.Id);
      }
      if (Op.Output.Id >= 0 && Op.Output.Size > 0) {
        Op.Output.SSAVer = NewVersion(Op.Output.Id);
        if (EntryIdentity)
          EntrySeedVersion[Op.Output.Id] = Op.Output.SSAVer;
        if (Func.HasUnresolvedSEHFrame && Op.Addr == InvalidVA &&
            SEHProtectedBlocks.count(F.B) && SEHTrackedIds.count(Op.Output.Id))
          SEHEntryVersions[F.B][Op.Output.Id] = Op.Output.SSAVer;
        NoteTrackedWrite(F.B, Op, Op.Output.Id, Op.Output.SSAVer);
      }
      for (MedVar &Aux : Op.IntrinsicOutputs) {
        if (Aux.Id < 0 || Aux.Size == 0)
          continue;
        Aux.SSAVer = NewVersion(Aux.Id);
        NoteTrackedWrite(F.B, Op, Aux.Id, Aux.SSAVer);
      }
      for (int Id : CallClobberedIds(Op)) {
        auto It = RegVarOfId.find(Id);
        MedVar PreservedInput;
        uint16_t PreservedPrefixSize = 0;
        if (It != RegVarOfId.end()) {
          PreservedPrefixSize =
              goCallKeptBytes(Op, TRI, It->second.RegOff, It->second.Size)
                  .value_or(TRI.callPreservedPrefixSize(
                      It->second.RegOff, It->second.Size, TargetFormat));
          if (PreservedPrefixSize > 0 &&
              PreservedPrefixSize < It->second.Size) {
            PreservedInput = It->second;
            PreservedInput.SSAVer = GetVersion(Id);
          } else {
            PreservedPrefixSize = 0;
          }
        }
        int Version = NewVersion(Id);
        NoteTrackedWrite(F.B, Op, Id, Version);
        if (It != RegVarOfId.end()) {
          MedVar Clobber = It->second;
          Clobber.SSAVer = Version;
          Func.CallClobbers.push_back(
              {Clobber, Op.CallSiteId, PreservedInput, PreservedPrefixSize});
        }
      }
    }
    for (int S : FlowSuccs[F.B]) {
      if (S < 0 || S >= N)
        continue;
      const auto &EdgeArgs = PhiEdgeArgs[S];
      auto First = std::lower_bound(
          EdgeArgs.begin(), EdgeArgs.end(), F.B,
          [](const PhiEdgeArg &E, int Pred) { return E.Pred < Pred; });
      for (auto It = First; It != EdgeArgs.end() && It->Pred == F.B; ++It) {
        MedVar &Arg = Func.Blocks[S].Phis[It->Phi].Args[It->Arg].second;
        if (!PadReads.empty() && IsExceptionalTarget[S])
          if (const auto *Read = PadReads.read(F.B, S, Arg.Id)) {
            if (Read->Version)
              Arg.SSAVer = *Read->Version;
            else
              Arg = MedVar::makeUnspecified(Arg.Size, TargetArch);
            continue;
          }
        // A PHI can be placed for a register that no instruction reads on
        // this edge. With no reaching definition, version zero may name a
        // sibling's first write; publishing it would let propagation borrow
        // that sibling's constant for this path. The same rejection applies
        // when another width at this register already has a dominating write.
        // Otherwise the edge still holds the bits the function was entered
        // with, on a way from its entry. SSA version -1 names that fact and is
        // not version 0. A way from a handler the table-based unwinder of x64,
        // ARM or ARM64 enters holds what the unwinder left (UnwinderSets), as
        // that root's live-ins do.  An x86 registration frame keeps the entry
        // value: its finally blocks are tails the function's own code also
        // calls with an argument in a register, which no root certifies.
        // Nothing the function reads leaves its own local unwind's block
        // without a definition there.
        const int Current = CurrentVersion(Arg.Id);
        if (Current < 0 && TargetArch != Arch::X86 &&
            SEHHandlerRoots.count(RootOf[F.B]) &&
            (UnwinderSets(Arg) || Blk.Role == MedBlockRole::HandlerResume)) {
          Arg = UnwinderValue(RootOf[F.B], Arg);
        } else if (Current < 0) {
          auto HoldsEntry = [&](int Id) {
            const int Alias = CurrentVersion(Id);
            if (Alias < 0)
              return true;
            const auto Seed = EntrySeedVersion.find(Id);
            return Seed != EntrySeedVersion.end() && Alias == Seed->second;
          };
          bool AliasWritten = Arg.Kind != MedVar::Reg;
          if (!AliasWritten)
            if (const auto Ids = RegOffToIds.find(Arg.RegOff);
                Ids != RegOffToIds.end())
              for (int Id : Ids->second)
                if (!HoldsEntry(Id)) {
                  AliasWritten = true;
                  break;
                }
          if (AliasWritten)
            Arg = MedVar::makeUnspecified(Arg.Size, TargetArch);
          else
            Arg.SSAVer = -1;
        } else
          Arg.SSAVer = Current;
      }
    }
  };

  Stk.push_back({VirtualRoot, 0, 0});
  ProcessBlock(Stk.back());
  while (!Stk.empty()) {
    auto &F = Stk.back();
    auto &Children = DomChildren[F.B];
    if (F.ChildIdx < Children.size()) {
      int C = Children[F.ChildIdx++];
      Stk.push_back({C, 0, Saved.size()});
      ProcessBlock(Stk.back());
    } else {
      while (Saved.size() > F.SavedOnEntry) {
        const auto [Id, Previous] = Saved.pop_back_val();
        ById[Id].Current = Previous;
      }
      Stk.pop_back();
    }
  }

  // Every definition by SSA name, once something asks: version 0 with none is
  // the entry value.  A PHI or an auxiliary output maps to no operation.
  std::map<std::pair<int, int>, const MedOp *> Defs;
  std::map<std::pair<int, int>, const PhiNode *> PhiDefs;
  auto IndexDefinitions = [&] {
    if (!Defs.empty())
      return;
    for (const MedBlock &Blk : Func.Blocks) {
      for (const PhiNode &Phi : Blk.Phis)
        if (Phi.Output.Id >= 0) {
          Defs.emplace(std::make_pair(Phi.Output.Id, Phi.Output.SSAVer),
                       nullptr);
          PhiDefs.emplace(std::make_pair(Phi.Output.Id, Phi.Output.SSAVer),
                          &Phi);
        }
      for (const MedOp &Op : Blk.Ops) {
        if (Op.Output.Id >= 0 && Op.Output.Size > 0)
          Defs.emplace(std::make_pair(Op.Output.Id, Op.Output.SSAVer), &Op);
        for (const MedVar &Aux : Op.IntrinsicOutputs)
          if (Aux.Id >= 0)
            Defs.emplace(std::make_pair(Aux.Id, Aux.SSAVer), nullptr);
      }
    }
  };
  // What a tracked register holds as the instructions from \p From on run in
  // block \p B, whose entry versions are \p Entry.  Nullopt when it holds
  // nothing known on entry and nothing writes it first.
  auto VersionFrom = [&](int B, int Id, va_t From,
                         const std::map<int, int> &Entry) {
    std::optional<int> Version;
    if (const auto It = Entry.find(Id); It != Entry.end())
      Version = It->second;
    if (const auto Writes = SEHTrackedWrites.find(B);
        Writes != SEHTrackedWrites.end())
      for (const TrackedWrite &Write : Writes->second)
        if (Write.Id == Id && Write.Addr != InvalidVA &&
            (Write.Seed || Write.Addr < From))
          Version = Write.Version;
    return Version;
  };
  // A root's seed whose protected blocks hold the register under several
  // names: joins of an `__except` arm back into the range.
  struct JoinedSeed {
    MedOp *Seed = nullptr;
    std::set<int> Versions;
  };
  std::vector<JoinedSeed> JoinedSeeds;
  for (const auto &[Root, Blocks] : SEHProtected) {
    const auto RangesAt = SEHProtectedRanges.find(Root);
    const std::vector<ExceptionAddressRange> *Ranges =
        RangesAt == SEHProtectedRanges.end() ? nullptr : &RangesAt->second;
    // Register bytes some protected operation writes.
    std::vector<std::pair<uint64_t, uint64_t>> Written;
    auto NoteWrite = [&](const MedVar &V) {
      if (V.Kind == MedVar::Reg && V.Size != 0)
        Written.emplace_back(V.RegOff, V.RegOff + V.Size);
    };
    auto Guarded = [&](va_t Addr) {
      return !Ranges ||
             llvm::any_of(*Ranges, [&](const ExceptionAddressRange &Range) {
               return Range.contains(Addr);
             });
    };
    for (int B : Blocks)
      for (const MedOp &Op : Func.Blocks[B].Ops) {
        if (!Guarded(Op.Addr) || IsRootSeed(B, Op))
          continue;
        if (!Ranges || !isClosingFrameRestore(Low, Image, Op, TRI, *Ranges))
          NoteWrite(Op.Output);
        for (const MedVar &Aux : Op.IntrinsicOutputs)
          NoteWrite(Aux);
      }
    auto WrittenInRange = [&](const MedVar &V) {
      return std::any_of(Written.begin(), Written.end(), [&](const auto &W) {
        return W.first < V.RegOff + V.Size && V.RegOff < W.second;
      });
    };
    for (MedOp &Seed : Func.Blocks[Root].Ops) {
      // The root's seeds come first, all at its address.
      if (Seed.Addr != Func.Blocks[Root].StartAddr)
        break;
      if (Seed.Opcode != NdOp::COPY || Seed.NumInputs != 1)
        continue;
      if (Seed.RegistrationRoot != MedOp::RegistrationRootKind::None)
        continue;
      MedVar &In = Seed.Inputs[0];
      const bool ProtectedSP =
          SEHProtectedSPRoots.count(Root) && IsFullStackPointer(In);
      if ((!IsSEHRestored(In) && !ProtectedSP) || In.Id != Seed.Output.Id ||
          In.SSAVer != 0)
        continue;
      const auto Calls = CxxProtectedCalls.find(Root);
      const bool AtCalls = Calls != CxxProtectedCalls.end();
      // Full-width SSA definitions identify the value at a synchronous call.
      // A write through another register view still invalidates this proof.
      bool AliasedWrite = false;
      if (AtCalls)
        for (int B : Blocks)
          for (const MedOp &Op : Func.Blocks[B].Ops) {
            auto CheckAlias = [&](const MedVar &V) {
              AliasedWrite |= V.Kind == MedVar::Reg && V.Size &&
                              V.RegOff < In.RegOff + In.Size &&
                              In.RegOff < V.RegOff + V.Size && V.Id != In.Id;
            };
            CheckAlias(Op.Output);
            for (const MedVar &Aux : Op.IntrinsicOutputs)
              CheckAlias(Aux);
          }
      if ((!AtCalls && WrittenInRange(In)) || AliasedWrite) {
        In = MedVar::makeUnspecified(In.Size, TargetArch);
        continue;
      }
      std::set<int> Versions;
      bool Known = true;
      auto AddLive = [&](const std::map<int, int> &Entry) {
        const auto It = Entry.find(In.Id);
        if (It == Entry.end())
          Known = false;
        else
          Versions.insert(It->second);
      };
      if (AtCalls) {
        for (const auto &[B, Sites] : Calls->second)
          for (va_t Site : Sites)
            AddLive(CxxCallVersions[{B, Site}]);
      } else if (Ranges) {
        for (int B : Blocks)
          for (const ExceptionAddressRange &Range : *Ranges) {
            if (Func.Blocks[B].StartAddr >= Range.End ||
                Func.Blocks[B].EndAddr <= Range.Begin)
              continue;
            const std::optional<int> Version =
                VersionFrom(B, In.Id, Range.Begin, SEHEntryVersions[B]);
            if (Version)
              Versions.insert(*Version);
            else
              Known = false;
          }
      } else {
        for (int B : Blocks)
          AddLive(SEHEntryVersions[B]);
      }
      if (!Known || Versions.empty())
        In = MedVar::makeUnspecified(In.Size, TargetArch);
      else if (Versions.size() > 1)
        JoinedSeeds.push_back({&Seed, std::move(Versions)});
      else if (*Versions.begin() > 0)
        In.SSAVer = *Versions.begin();
    }
  }
  // Several names still hold one value where every join only renames it.  A
  // seed still open is a join of the names its own range holds the register
  // under: execution enters any such seed first from a range that holds the
  // one value.
  if (!JoinedSeeds.empty()) {
    IndexDefinitions();
    std::map<const MedOp *, const JoinedSeed *> Open;
    for (const JoinedSeed &Joined : JoinedSeeds)
      Open.emplace(Joined.Seed, &Joined);
    size_t Work = limits::ir::kMedSSASEHRestoredJoinWork;
    using Source = std::tuple<int, int, uint64_t>;
    auto SourceOf = [&](const MedVar &Start) -> std::optional<Source> {
      std::optional<Source> Found;
      std::vector<MedVar> Walk{Start};
      std::set<std::pair<int, int>> Seen;
      while (!Walk.empty()) {
        if (!Work)
          return std::nullopt;
        --Work;
        const MedVar V = Walk.back();
        Walk.pop_back();
        std::optional<Source> End;
        if (V.Kind == MedVar::Const) {
          End = Source{-1, 0, V.ConstVal};
        } else {
          if (V.Id < 0)
            return std::nullopt;
          if (!Seen.insert({V.Id, V.SSAVer}).second)
            continue;
          const auto Def = Defs.find({V.Id, V.SSAVer});
          if (Def == Defs.end()) {
            End = Source{V.Id, V.SSAVer, 0};
          } else if (!Def->second) {
            const auto Phi = PhiDefs.find({V.Id, V.SSAVer});
            if (Phi == PhiDefs.end())
              return std::nullopt;
            for (const auto &Arm : Phi->second->Args)
              Walk.push_back(Arm.second);
            continue;
          } else if (const auto Seed = Open.find(Def->second);
                     Seed != Open.end()) {
            MedVar At = V;
            for (int Version : Seed->second->Versions) {
              At.SSAVer = Version;
              Walk.push_back(At);
            }
            continue;
          } else if (Def->second->Opcode == NdOp::COPY &&
                     Def->second->NumInputs == 1 &&
                     !(Def->second->Inputs[0].Id == V.Id &&
                       Def->second->Inputs[0].SSAVer == 0)) {
            Walk.push_back(Def->second->Inputs[0]);
            continue;
          } else {
            End = Source{V.Id, V.SSAVer, 0};
          }
        }
        if (Found && *Found != *End)
          return std::nullopt;
        Found = End;
      }
      return Found;
    };
    // The verdict of every seed first: an open seed reads through to its names.
    std::vector<bool> Settles;
    for (const JoinedSeed &Joined : JoinedSeeds) {
      MedVar At = Joined.Seed->Inputs[0];
      At.SSAVer = *Joined.Versions.begin();
      std::optional<Source> One;
      bool Same = true;
      for (int Version : Joined.Versions) {
        At.SSAVer = Version;
        const std::optional<Source> Value = SourceOf(At);
        Same = Value && (!One || *One == *Value);
        if (!Same)
          break;
        One = Value;
      }
      Settles.push_back(Same);
    }
    for (size_t K = 0; K < JoinedSeeds.size(); ++K) {
      MedVar &In = JoinedSeeds[K].Seed->Inputs[0];
      if (Settles[K])
        In.SSAVer = *JoinedSeeds[K].Versions.begin();
      else
        In = MedVar::makeUnspecified(In.Size, TargetArch);
    }
  }
  // Without a proven protected range, a callee-saved register's value at
  // the fault is not known either.
  for (int Root : SEHHandlerRoots) {
    for (MedOp &Seed : Func.Blocks[Root].Ops) {
      if (Seed.Addr != Func.Blocks[Root].StartAddr)
        break;
      if (Seed.Opcode != NdOp::COPY || Seed.NumInputs != 1)
        continue;
      if (Seed.RegistrationRoot != MedOp::RegistrationRootKind::None)
        continue;
      MedVar &In = Seed.Inputs[0];
      if (IsNonvolatile(In) && In.Id == Seed.Output.Id && In.SSAVer == 0 &&
          (!SEHProtected.count(Root) || !IsSEHRestored(In)))
        In = MedVar::makeUnspecified(In.Size, TargetArch);
    }
  }
  // Publish each termination handler's callee-saved register values. Each is
  // resolved here to a form later passes neither rename nor delete, through a
  // bounded walk of COPY, constant INT_ADD/INT_SUB and PHI definitions; each
  // SSA value is resolved once.  A register an `__except` arm restores is a
  // PHI where the arm rejoins, of arms that all hold the one value.
  if (!SEHFuncletProtected.empty()) {
    IndexDefinitions();
    const IntegerArgumentLayout Arguments =
        TRI.integerArgumentLayout(TargetFormat);
    std::map<std::pair<int, int>, std::optional<SEHFuncletRegisterValue>>
        Resolved;
    auto Trace =
        [&](const MedVar &Start) -> std::optional<SEHFuncletRegisterValue> {
      using Kind = SEHFuncletRegisterValue::Kind;
      std::optional<SEHFuncletRegisterValue> Found;
      // Every definition the walk reaches ends in that one value, the same
      // distance from it each time it comes by there.
      auto Ends = [&](const SEHFuncletRegisterValue &Value) {
        if (Found && *Found != Value)
          return false;
        Found = Value;
        return true;
      };
      std::vector<std::pair<MedVar, int64_t>> Walk{{Start, 0}};
      std::map<std::pair<int, int>, int64_t> Seen;
      for (unsigned Hop = 0; !Walk.empty(); ++Hop) {
        if (Hop >= limits::ir::kMedSSASEHFuncletRegisterWalkLimit)
          return std::nullopt;
        const auto [V, Acc] = Walk.back();
        Walk.pop_back();
        SEHFuncletRegisterValue Value;
        if (V.Kind == MedVar::Const) {
          // An offset from an address constant names no address by itself.
          const bool Scalar =
              V.Provenance == ConstantAddressProvenance::Unknown ||
              V.Provenance == ConstantAddressProvenance::Scalar;
          if (Acc && !Scalar)
            return std::nullopt;
          Value.ValueKind = Kind::Constant;
          Value.Value = V.ConstVal + static_cast<uint64_t>(Acc);
          if (TRI.PointerSize < 8)
            Value.Value &= (uint64_t(1) << (TRI.PointerSize * 8)) - 1;
          if (!Acc) {
            Value.Provenance = V.Provenance;
            Value.AddressOwnerVA = V.AddressOwnerVA;
          }
          if (!Ends(Value))
            return std::nullopt;
          continue;
        }
        if (const auto [At, New] =
                Seen.try_emplace(std::make_pair(V.Id, V.SSAVer), Acc);
            !New) {
          if (At->second != Acc)
            return std::nullopt;
          continue;
        }
        // A register's value on entry is its version 0 where it is live in,
        // defined by the entry block's self-copy; elsewhere version 0 is its
        // first definition, which is followed like any other.
        const auto Def = Defs.find({V.Id, V.SSAVer});
        auto SelfCopy = [&](const MedOp &Op) {
          return Op.Opcode == NdOp::COPY && Op.NumInputs == 1 &&
                 Op.Inputs[0].Kind == MedVar::Reg && Op.Inputs[0].Id == V.Id &&
                 Op.Inputs[0].SSAVer == 0;
        };
        if (V.Kind == MedVar::Reg && V.SSAVer == 0 &&
            (Def == Defs.end() || (Def->second && SelfCopy(*Def->second)))) {
          if (V.Size != TRI.PointerSize)
            return std::nullopt;
          if (TRI.isStackPointer(V.RegOff)) {
            Value.ValueKind = Kind::EntryStackOffset;
            Value.Offset = Acc;
          } else if (TRI.ZeroRegister && V.RegOff == *TRI.ZeroRegister) {
            Value.ValueKind = Kind::Constant;
            Value.Value = static_cast<uint64_t>(Acc);
            Value.Provenance = ConstantAddressProvenance::Scalar;
          } else {
            if (Acc ||
                (Arguments.registerIndex(V.RegOff) < 0 && !IsNonvolatile(V)))
              return std::nullopt;
            Value.ValueKind = Arguments.registerIndex(V.RegOff) < 0
                                  ? Kind::EntryRegister
                                  : Kind::EntryArgument;
            Value.RegOff = V.RegOff;
          }
          if (!Ends(Value))
            return std::nullopt;
          continue;
        }
        if (Def == Defs.end())
          return std::nullopt;
        if (!Def->second) {
          const auto Phi = PhiDefs.find({V.Id, V.SSAVer});
          if (Phi == PhiDefs.end())
            return std::nullopt;
          for (const auto &Arm : Phi->second->Args)
            Walk.emplace_back(Arm.second, Acc);
          continue;
        }
        const MedOp &Op = *Def->second;
        if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1) {
          Walk.emplace_back(Op.Inputs[0], Acc);
          continue;
        }
        if ((Op.Opcode != NdOp::INT_ADD && Op.Opcode != NdOp::INT_SUB) ||
            Op.NumInputs != 2 || Op.Output.Size != TRI.PointerSize)
          return std::nullopt;
        const bool ConstantRight = Op.Inputs[1].isConst();
        if (!ConstantRight &&
            (Op.Opcode != NdOp::INT_ADD || !Op.Inputs[0].isConst()))
          return std::nullopt;
        const MedVar &Step = ConstantRight ? Op.Inputs[1] : Op.Inputs[0];
        if (!Step.Size || Step.Size > 8)
          return std::nullopt;
        int64_t Delta = llvm::SignExtend64(Step.ConstVal, Step.Size * 8);
        if (Op.Opcode == NdOp::INT_SUB &&
            Delta == std::numeric_limits<int64_t>::min())
          return std::nullopt;
        if (Op.Opcode == NdOp::INT_SUB)
          Delta = -Delta;
        int64_t Next;
        if (llvm::AddOverflow(Acc, Delta, Next))
          return std::nullopt;
        Walk.emplace_back(ConstantRight ? Op.Inputs[0] : Op.Inputs[1], Next);
      }
      return Found;
    };
    auto Resolve = [&](const MedVar &V) {
      auto [It, Inserted] =
          Resolved.try_emplace(std::make_pair(V.Id, V.SSAVer));
      if (Inserted)
        It->second = Trace(V);
      return It->second;
    };
    // Whether \p Part can raise.  An access that stays in the frame does not.
    const auto MayRaise = [&](const ProtectedPart &Part) {
      return llvm::any_of(Func.Blocks[Part.Block].Ops, [&](const MedOp &Op) {
        if (!Part.Range.contains(Op.Addr) || Op.Dead ||
            !opcodeMayRaise(Op.Opcode))
          return false;
        const uint16_t Bytes = Op.Opcode == NdOp::LOAD    ? Op.Output.Size
                               : Op.Opcode == NdOp::STORE ? Op.Inputs[1].Size
                                                          : 0;
        if (!Bytes || !SEHFuncletFrame)
          return true;
        const auto At = Resolve(Op.Inputs[0]);
        return !At ||
               At->ValueKind !=
                   SEHFuncletRegisterValue::Kind::EntryStackOffset ||
               At->Offset < *SEHFuncletFrame || At->Offset > -int64_t(Bytes);
      });
    };
    for (const auto &[Funclet, Protected] : SEHFuncletProtected) {
      // The callback sees the registers of a fault, so a part that raises
      // nothing gives it none: clang-cl's ARM64 ranges end one instruction
      // past a call, which can be the epilogue another path joins.  Where none
      // raises the callback never runs, and the source still says what it does
      // with the values its range has.
      std::vector<ProtectedPart> Parts;
      llvm::copy_if(Protected, std::back_inserter(Parts), MayRaise);
      if (Parts.empty())
        Parts = Protected;
      // A PHI in a protected block is not among its operations, but it is
      // renamed before the block's entry versions are recorded, so blocks
      // that join different values record different versions.
      std::vector<std::pair<uint64_t, uint64_t>> Written;
      auto NoteWrite = [&](const MedVar &V) {
        if (V.Kind == MedVar::Reg && V.Size != 0)
          Written.emplace_back(V.RegOff, V.RegOff + V.Size);
      };
      for (const ProtectedPart &Part : Parts)
        for (const MedOp &Op : Func.Blocks[Part.Block].Ops) {
          if (!Part.Range.contains(Op.Addr) || IsRootSeed(Part.Block, Op))
            continue;
          if (!isClosingFrameRestore(Low, Image, Op, TRI, Part.Range))
            NoteWrite(Op.Output);
          for (const MedVar &Aux : Op.IntrinsicOutputs)
            NoteWrite(Aux);
        }
      for (int Id : SEHFuncletTrackedIds) {
        const MedVar &V = RegVarOfId.at(Id);
        if (llvm::any_of(Written, [&](const auto &W) {
              return W.first < V.RegOff + V.Size && V.RegOff < W.second;
            }))
          continue;
        // One SSA name, or names of the one value (Resolve walks a join).
        std::set<int> Live;
        bool Known = true;
        for (const ProtectedPart &Part : Parts) {
          const std::optional<int> Version =
              VersionFrom(Part.Block, Id, Part.Range.Begin,
                          SEHFuncletEntryVersions[Part.Block]);
          if (!Version || *Version < 0)
            Known = false;
          else
            Live.insert(*Version);
        }
        if (!Known || Live.empty())
          continue;
        std::optional<SEHFuncletRegisterValue> Value;
        bool Same = true;
        for (int Version : Live) {
          MedVar At = V;
          At.SSAVer = Version;
          const auto One = Resolve(At);
          Same = One && (!Value || *Value == *One);
          if (!Same)
            break;
          Value = One;
        }
        if (!Same)
          continue;
        // The stack pointer is published only as the establisher frame.
        if (TRI.isStackPointer(V.RegOff) &&
            (Value->ValueKind !=
                 SEHFuncletRegisterValue::Kind::EntryStackOffset ||
             Value->Offset != *SEHFuncletFrame))
          continue;
        Func.SEHFuncletRegisters[Funclet][V.RegOff] = *Value;
      }
      // By one reading the establisher frame is the body's stack pointer, by
      // another the frame pointer: clang-cl's handlers reach a parent slot at
      // `x29 - 8` as `x1 - 8`. Keep it only where the ranges run with the
      // frame pointer at that same frame, so both readings agree.
      if (auto Registers = Func.SEHFuncletRegisters.find(Funclet);
          Registers != Func.SEHFuncletRegisters.end()) {
        auto &Values = Registers->second;
        const auto SP = Values.find(TRI.StackPointer);
        const auto FP = Values.find(TRI.FramePointer);
        if (SP != Values.end() &&
            (FP == Values.end() || FP->second != SP->second))
          Values.erase(SP);
        if (Values.empty())
          Func.SEHFuncletRegisters.erase(Registers);
      }
    }
  }
  if (Func.AnalysisOnly && Low.RegistrationStates &&
      Low.RegistrationStates->Display)
    settleRegistrationDisplayJoins(Func);
  foldSEHHandlerResumeJoins(Func);
  if (!PadReads.empty())
    PadReads.lowerSingleInputs(Func);
}

} // namespace neverd
