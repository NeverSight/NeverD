//===- MedCallingConvX86.cpp - x86 calling convention detection ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// i386 CDECL and register calling-convention parameter recovery, and the
/// System V x86-64 vector parameters only a variadic call reads.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Endian.h"

#include <algorithm>
#include <initializer_list>
#include <map>
#include <optional>
#include <set>
#include <tuple>

namespace neverd {

//===----------------------------------------------------------------------===//
// i386 CDECL stack-passed parameter detection
//===----------------------------------------------------------------------===//

void med_calling_conv_detail::detectCdeclStackParams(MedFunc &Func,
                                                     Arch TargetArch,
                                                     BinaryFormat Format,
                                                     const BinaryImage *Image,
                                                     unsigned BoundStackWords) {
  // i386 passes stack arguments at [esp_entry + 4 + 4*i] (the return address
  // occupies [esp_entry + 0]).  Recover those incoming-stack loads as function
  // parameters AND rewrite each load to read its parameter, so the lifted
  // function gains a real signature instead of dereferencing a bogus absolute
  // address (the raw displacement, e.g. `inttoptr 4`).  Self-guarding so the
  // generic detector can call it unconditionally: only 32-bit x86.
  //
  // Register arguments already recovered by detectRegisterParams (clang's
  // fastcall-style ECX/EDX for internal functions) occupy the leading parameter
  // slots, so stack arguments are numbered from there; a pure cdecl callee has
  // none and the first stack argument is arg0.
  if (TargetArch != Arch::X86 || Func.Blocks.empty())
    return;
  const int BaseIdx = static_cast<int>(Func.Params.size());

  const uint64_t SpOff = getTargetRegInfo(TargetArch).StackPointer;

  // traceOff follows each link of an esp chain to its SSA definition. Index the
  // definitions once instead of scanning every operation for each link: on a
  // 10k-block i386 body the scan made the walk cubic in the function size.
  // Each key keeps its first definition in block order, as the scan did. The
  // index points into Func's operations, so inserting operations resets it.
  using SSAKey = std::tuple<int, int, int>;
  auto keyOf = [](const MedVar &V) {
    return SSAKey{static_cast<int>(V.Kind), V.Id, V.SSAVer};
  };
  llvm::DenseMap<SSAKey, const MedOp *> DefIndex;
  llvm::DenseMap<SSAKey, const PhiNode *> PhiIndex;
  bool Indexed = false;
  auto indexDefinitions = [&] {
    if (Indexed)
      return;
    DefIndex.clear();
    PhiIndex.clear();
    for (const auto &Blk : Func.Blocks) {
      for (const auto &Op : Blk.Ops)
        DefIndex.try_emplace(keyOf(Op.Output), &Op);
      for (const auto &Phi : Blk.Phis)
        PhiIndex.try_emplace(keyOf(Phi.Output), &Phi);
    }
    Indexed = true;
  };

  auto findDef = [&](const MedVar &V) -> const MedOp * {
    indexDefinitions();
    const auto It = DefIndex.find(keyOf(V));
    return It == DefIndex.end() ? nullptr : It->second;
  };

  auto findPhi = [&](const MedVar &V) -> const PhiNode * {
    indexDefinitions();
    const auto It = PhiIndex.find(keyOf(V));
    return It == PhiIndex.end() ? nullptr : It->second;
  };

  // Offset of \p V relative to the *entry* stack pointer, or std::nullopt when
  // V is not esp-derived.  detectCc runs before copy propagation, and i386
  // routes esp through COPY identity, INT_ZEXT/SUBBYTES (32<->64-bit) and
  // push/pop INT_SUB/INT_ADD adjustments, so the raw displacement on a load is
  // not the incoming-stack offset.  Folding the whole chain (e.g. a `push`
  // before `mov 8(%esp),..` yields +4, the true first argument) is what
  // distinguishes an argument from a spilled local. i386 models every esp
  // adjustment as a 32<->64 round-trip (INT_SUB -> INT_ZEXT RSP -> SUBBYTES
  // ESP), so each callee-saved push costs ~3 chain links; with up to 4 pushes
  // plus the frame sub and the get-PC call/pop the esp chain to a stack
  // argument can run past 20 links — a shallow cap silently drops the recovery
  // and the arg is read as 0.
  std::set<std::tuple<int, int, uint64_t>> VisitedPhi;
  // Every def visited on the current esp-chain walk, keyed by SSA identity.  A
  // value cycle through COPY/ADD/SUB/extend defs (not only PHIs) would
  // otherwise recurse until the depth cap — but 4096 levels of this
  // std::function recursion overflow even the enlarged main stack (SIGBUS).
  // Cutting a re-entry of any already-seen def bounds the walk to the (small)
  // number of distinct SSA vars, so the depth cap only guards genuinely long
  // acyclic chains.
  using TraceKey = std::tuple<int, int, int, uint64_t>;
  auto traceKeyOf = [](const MedVar &V) {
    return TraceKey{static_cast<int>(V.Kind), V.Id, V.SSAVer, V.RegOff};
  };
  llvm::SmallDenseSet<TraceKey, 8> VisitedDef;
  auto traceOff = [&](auto &&Self, const MedVar &V,
                      int Depth) -> std::optional<int64_t> {
    if (Depth == 0) {
      VisitedPhi.clear();
      VisitedDef.clear();
    }
    if (!VisitedDef.insert(traceKeyOf(V)).second)
      return std::nullopt;
    // The esp chain to a stack access can be long: each i386 stack adjustment
    // is a 32<->64 round-trip (~3 links) and a call that pushes many arguments
    // adds one push per 4-byte slot before the last argument's read (a re-read
    // of the function's own incoming parameter, pushed last, threads the whole
    // push chain).  A `f(10 long long)` call pushes 20 slots, so the cap must
    // comfort- ably exceed ~3 * (slots + saves); the walk is acyclic (PHI
    // cycles are cut by VisitedPhi), so a generous bound only guards against
    // runaway recursion.
    if (Depth > ::neverd::limits::ir::
                    kMedCallingConvX86DetectCdeclStackParamsTraceOffDepthLimit)
      return std::nullopt;
    const MedOp *Def = findDef(V);
    if (!Def) {
      // A stack pointer with no straight-line def is a loop-carried PHI:
      // detectCc runs post-SSA, so a `push`/`[esp+k]` inside a loop body reads
      // through the esp PHI.  The stack pointer is loop-invariant, so any PHI
      // argument yields the same entry-relative offset — resolve it instead of
      // mistaking the frame-adjusted esp for the entry esp (which would read an
      // outgoing-arg spill as a bogus incoming parameter).
      if (const PhiNode *Phi = findPhi(V)) {
        if (!VisitedPhi.insert({V.Id, V.SSAVer, V.RegOff}).second)
          return std::nullopt;
        for (const auto &[Pred, AV] : Phi->Args)
          if (auto O = Self(Self, AV, Depth + 1))
            return O;
        return std::nullopt;
      }
      return (V.Kind == MedVar::Reg && V.RegOff == SpOff)
                 ? std::optional<int64_t>(0)
                 : std::nullopt;
    }
    auto constOf = [](const MedVar &X) -> std::optional<int64_t> {
      return X.Kind == MedVar::Const
                 ? std::optional<int64_t>(static_cast<int64_t>(X.ConstVal))
                 : std::nullopt;
    };
    switch (Def->Opcode) {
    case NdOp::COPY:
      // The decompile view prints a handler in its function's frame, so what a
      // handler alone reads of the incoming arguments is a parameter too.
      if (Func.AnalysisOnly &&
          Def->RegistrationRoot != MedOp::RegistrationRootKind::None)
        return registrationRootEntryStackOffset(*Def);
      if (Def->NumInputs == 1) {
        const MedVar &In = Def->Inputs[0];
        if (In.Kind == MedVar::Reg && In.RegOff == SpOff && In.Id == V.Id &&
            In.SSAVer == V.SSAVer)
          return 0; // identity self-copy of the entry stack pointer
        return Self(Self, In, Depth + 1);
      }
      return std::nullopt;
    case NdOp::INT_ZEXT:
    case NdOp::INT_SEXT:
      return Def->NumInputs == 1 ? Self(Self, Def->Inputs[0], Depth + 1)
                                 : std::nullopt;
    case NdOp::SUBBYTES:
      if (Def->NumInputs >= 2 && Def->Inputs[1].Kind == MedVar::Const &&
          Def->Inputs[1].ConstVal == 0)
        return Self(Self, Def->Inputs[0], Depth + 1);
      return std::nullopt;
    case NdOp::INT_ADD:
      if (Def->NumInputs >= 2) {
        if (auto C = constOf(Def->Inputs[1]))
          if (auto B = Self(Self, Def->Inputs[0], Depth + 1))
            return *B + *C;
        if (auto C = constOf(Def->Inputs[0]))
          if (auto B = Self(Self, Def->Inputs[1], Depth + 1))
            return *B + *C;
      }
      return std::nullopt;
    case NdOp::INT_SUB:
      if (Def->NumInputs >= 2)
        if (auto C = constOf(Def->Inputs[1]))
          if (auto B = Self(Self, Def->Inputs[0], Depth + 1))
            return *B - *C;
      return std::nullopt;
    default:
      return std::nullopt;
    }
  };

  // Escape checks repeatedly query the same roots without changing definitions.
  // Reuse only complete queries: recursive results depend on their depth and
  // visited PHI/definition sets. Enable this after finding stack parameters and
  // discard it before rewriting operations.
  using OffsetCache = llvm::DenseMap<TraceKey, std::optional<int64_t>>;
  std::optional<OffsetCache> ReadOnlyOffsets;
  auto traceRoot = [&](const MedVar &V) -> std::optional<int64_t> {
    if (!ReadOnlyOffsets)
      return traceOff(traceOff, V, 0);
    auto [It, Inserted] = ReadOnlyOffsets->try_emplace(traceKeyOf(V));
    if (Inserted)
      It->second = traceOff(traceOff, V, 0);
    return It->second;
  };

  // Byte offset of an incoming stack argument loaded through \p AddrVar (the
  // address relative to the entry esp must land at +4 or above, since +0 is the
  // return address); std::nullopt otherwise.
  auto isVariadicOverflowOffset = [&](int64_t Off) {
    return Func.IsVariadic && Func.VariadicOverflowBase > 0 &&
           Off >= Func.VariadicOverflowBase;
  };
  auto stackArgOffset = [&](const MedVar &AddrVar) -> std::optional<int64_t> {
    if (AddrVar.Kind != MedVar::Temp)
      return std::nullopt;
    auto Off = traceRoot(AddrVar);
    if (!Off || *Off < 4 || *Off > 0x400 || (*Off % 4) != 0)
      return std::nullopt;
    // A detected variadic callee recovers only its named prefix here.  Values
    // at and above the va_list overflow base are walked dynamically and are
    // finalized from call sites; rewriting one loop iteration to a fixed
    // parameter (notably the high word of an i386 long long) corrupts every
    // later va_arg and also duplicates overflow homes in the emitter.
    if (isVariadicOverflowOffset(*Off))
      return std::nullopt;
    return *Off;
  };

  // As stackArgOffset but without the 4-byte alignment requirement: a sub-slot
  // field access of a by-value aggregate argument (e.g. a `short` at [esp+6],
  // the high half of the first stack slot) lands at a non-aligned entry-esp
  // offset.  Used only to fold such reads into a SUBBYTES of the slot
  // parameter.
  auto rawStackArgOffset =
      [&](const MedVar &AddrVar) -> std::optional<int64_t> {
    if (AddrVar.Kind != MedVar::Temp)
      return std::nullopt;
    auto Off = traceRoot(AddrVar);
    if (!Off || *Off < 4 || *Off > 0x400)
      return std::nullopt;
    if (isVariadicOverflowOffset(*Off))
      return std::nullopt;
    return *Off;
  };

  // A contiguous parameter list 0..MaxIdx keeps every later argument at its
  // true stack offset even when an intermediate slot is unused (idx = (off - 4)
  // / 4). A wide load (an 8-byte double, or a vectorized multi-argument copy)
  // spans several 4-byte slots, so it extends MaxIdx by its width — otherwise
  // the high slots of a wide argument read at the last offset are never
  // created.
  int MaxIdx = static_cast<int>(BoundStackWords) - 1;
  if (!BoundStackWords) {
    for (const auto &Blk : Func.Blocks)
      for (const auto &Op : Blk.Ops)
        if (auto Read = med_calling_conv_detail::stackMemoryRead(Op))
          if (auto Off = rawStackArgOffset(Op.Inputs[Read->AddressInput])) {
            int LastSlot = static_cast<int>((*Off - 4 + Read->Bytes - 1) / 4);
            MaxIdx = std::max(MaxIdx, LastSlot);
          }

    // A tail jump at the entry stack pointer hands its callee this function's
    // incoming arguments: the slots of the positions the callee is known to
    // read (MedOp::CalleeStackArgs) are parameters passed through, though the
    // body never loads them, as in a thunk `jmp [__imp__calloc]`.
    for (const auto &Blk : Func.Blocks)
      for (size_t I = 0; I + 1 < Blk.Ops.size(); ++I) {
        const MedOp &Call = Blk.Ops[I];
        if ((Call.Opcode != NdOp::CALL && Call.Opcode != NdOp::INDIR_CALL) ||
            Call.CalleeStackArgs <= 0 ||
            Blk.Ops[I + 1].Opcode != NdOp::RETURN ||
            Blk.Ops[I + 1].Addr != Call.Addr)
          continue;
        // The stack pointer at the call: the block's last write before it, else
        // the entry block's incoming one.
        std::optional<int64_t> CallOff;
        bool Written = false;
        for (size_t J = I; J-- > 0 && !Written;)
          if (const MedVar &Out = Blk.Ops[J].Output;
              Out.Kind == MedVar::Reg && Out.RegOff == SpOff && Out.Size > 0) {
            CallOff = traceOff(traceOff, Out, 0);
            Written = true;
          }
        if (!Written && Blk.Preds.empty())
          CallOff = 0;
        if (CallOff != 0)
          continue;
        MaxIdx = std::max(MaxIdx, Call.CalleeStackArgs - 1);
      }
  }
  if (MaxIdx < 0)
    return;
  Func.CC = CallingConv::CDECL;
  for (int I = 0; I <= MaxIdx; ++I) {
    MedVar Param;
    Param.Kind = MedVar::Param;
    Param.Id = BaseIdx + I;
    Param.Size = 4;
    // A stack parameter has no backing register; RegOff aliases StackOff in the
    // MedVar union, so leaving a stack displacement here would masquerade as a
    // register offset and overwrite a real register parameter in the emitter's
    // register->arg map (a stack slot at +8 collides with EDX, etc.).
    Param.RegOff = kNoParamReg;
    Param.TheArch = TargetArch;
    Func.Params.push_back(Param);
  }

  // An incoming-argument slot whose home is a mutable local — the function
  // WRITES it directly (a parameter updated in a loop), or its ADDRESS ESCAPES
  // (passed to a call / stored), so a callee may write it through the escaped
  // pointer — must keep its loads as memory reads.  Folding them to the
  // original incoming value would drop the update; the home slot already holds
  // the argument under cdecl and is writable.  Read-only, non-escaping slots
  // keep the COPY rewrite.
  ReadOnlyOffsets.emplace();
  std::set<int64_t> MutableArgOffsets;
  for (const auto &Blk : Func.Blocks)
    for (const auto &Op : Blk.Ops) {
      // The stack address can thread through these value-preserving operations
      // before reaching its real use.  They are not escapes themselves; keep
      // this list in sync with traceOff above.  In particular, i386 address
      // arithmetic now carries explicit 32-bit ZEXT views, and treating their
      // input as an escape turns ordinary read-only arguments into mutable
      // homes.
      switch (Op.Opcode) {
      case NdOp::COPY:
      case NdOp::INT_ADD:
      case NdOp::INT_SUB:
      case NdOp::SUBBYTES:
      case NdOp::INT_ZEXT:
      case NdOp::INT_SEXT:
        if (Op.Output.Kind == MedVar::Temp && stackArgOffset(Op.Output))
          continue;
        break;
      default:
        break;
      }
      // The home address used as anything but a load/store address (a call
      // argument, a stored value, ...) escapes and may be written through.
      for (uint8_t K = 0; K < Op.NumInputs; ++K) {
        if (((Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) && K == 0) ||
            (med_calling_conv_detail::stackMemoryRead(Op) &&
             K == med_calling_conv_detail::stackMemoryRead(Op)->AddressInput))
          continue;
        if (auto Off = stackArgOffset(Op.Inputs[K]))
          MutableArgOffsets.insert(*Off);
      }
    }

  med_calling_conv_detail::preserveCallStackHomes(
      Func, TargetArch, Format, Image, 4, 4, rawStackArgOffset,
      MutableArgOffsets);
  med_calling_conv_detail::preserveStackReadHomes(Func, 4, 4, rawStackArgOffset,
                                                  MutableArgOffsets);

  // The home slot of each mutable parameter is [frame_end + Off] (the entry-SP
  // offset equals the frame_end offset).  Record it so the emitter seeds that
  // headroom slot with the parameter at entry; the memory loads/stores left
  // below then read the argument and observe later writes.
  for (int64_t Off : MutableArgOffsets) {
    int Idx = BaseIdx + static_cast<int>((Off - 4) / 4);
    if (Idx <= BaseIdx + MaxIdx)
      Func.MutableStackParamHomes.push_back({Idx, Off});
  }

  ReadOnlyOffsets.reset();

  // A load of more than two slots composes in temporaries numbered above
  // every value.
  int NextTemp = med_calling_conv_detail::nextValueId(Func);
  // The compositions to insert before an op, by its block and index.
  std::map<std::pair<size_t, size_t>, std::vector<MedOp>> Compositions;
  for (size_t BI = 0; BI < Func.Blocks.size(); ++BI)
    for (size_t OI = 0; OI < Func.Blocks[BI].Ops.size(); ++OI) {
      MedOp &Op = Func.Blocks[BI].Ops[OI];
      if (Op.Opcode != NdOp::LOAD || Op.NumInputs < 1)
        continue;
      if (Op.MemoryOrdering != NdMemoryOrdering::None)
        continue;
      if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
        continue;
      auto Off = stackArgOffset(Op.Inputs[0]);
      if (Off) {
        const uint16_t Bytes = Op.Output.Size > 0 ? Op.Output.Size : 4;
        // A load wider than a slot reads every slot it covers, the last one
        // perhaps in part.
        const unsigned Slots = Bytes > 4 ? (Bytes + 3u) / 4u : 1;
        if (BoundStackWords && (*Off - 4) / 4 + Slots > BoundStackWords)
          continue;
        bool Mutable = false;
        for (unsigned K = 0; K < Slots; ++K)
          Mutable |= MutableArgOffsets.count(*Off + 4 * K) != 0;
        if (Mutable)
          continue; // mutable parameter home: keep as a memory load
        MedVar Param;
        Param.Kind = MedVar::Param;
        Param.Id = BaseIdx + static_cast<int>((*Off - 4) / 4);
        Param.Size = Bytes;
        Param.RegOff = kNoParamReg;
        Param.TheArch = TargetArch;
        if (Slots > 1) {
          // A load of several slots, an eight-byte double, a ten-byte long
          // double or a vectorized copy of four arguments, spans as many
          // four-byte ABI parameters.
          // Encode that composition in MedIR, each slot above the ones below
          // it, so both source routes keep every slot and agree about which
          // incoming slots are actually used.
          std::vector<MedOp> Prefix;
          med_calling_conv_detail::composeStackSlots(Op, Param, 4, Bytes,
                                                     NextTemp, Prefix);
          if (!Prefix.empty())
            Compositions[{BI, OI}] = std::move(Prefix);
          continue;
        }
        Op.Opcode = NdOp::COPY;
        Op.Inputs[0] = Param;
        Op.NumInputs = 1;
        continue;
      }
      // Sub-slot field of a by-value aggregate argument: a read whose entry-esp
      // offset falls strictly inside a recovered 4-byte parameter slot (e.g. a
      // `short` at [esp+6] = the high half of the first stack argument).  Fold
      // it to a SUBBYTES of that slot parameter so the field resolves to the
      // argument instead of a bare absolute address (the lost esp base would
      // otherwise leave `inttoptr 6` -> READ_UNMAPPED).
      auto Raw = rawStackArgOffset(Op.Inputs[0]);
      if (!Raw)
        continue;
      int64_t ByteOff = (*Raw - 4) % 4;
      int Slot = static_cast<int>((*Raw - 4) / 4);
      if (ByteOff == 0 || Slot > MaxIdx)
        continue; // aligned reads handled above; the slot must be a parameter
      int64_t SlotBase = *Raw - ByteOff;
      if (MutableArgOffsets.count(SlotBase))
        continue; // mutable parameter home: keep as a memory load
      uint16_t ReadSz = Op.Output.Size > 0 ? Op.Output.Size : 1;
      if (ByteOff + static_cast<int64_t>(ReadSz) > 4)
        continue; // straddles the slot end: not a clean field of this slot
      MedVar Param;
      Param.Kind = MedVar::Param;
      Param.Id = BaseIdx + Slot;
      Param.Size = 4;
      Param.RegOff = kNoParamReg;
      Param.TheArch = TargetArch;
      Op.Opcode = NdOp::SUBBYTES;
      Op.Inputs[0] = Param;
      Op.Inputs[1] = MedVar::makeConst(static_cast<uint64_t>(ByteOff), 4);
      Op.NumInputs = 2;
    }
  // Insert each composition before its load, latest first so earlier
  // indices stay valid.
  for (auto It = Compositions.rbegin(); It != Compositions.rend(); ++It) {
    auto &Ops = Func.Blocks[It->first.first].Ops;
    Ops.insert(Ops.begin() + static_cast<std::ptrdiff_t>(It->first.second),
               It->second.begin(), It->second.end());
    Indexed = false;
  }
  med_calling_conv_detail::recoverFPStackReads(
      Func, TargetArch, 4, 4, BaseIdx, rawStackArgOffset, MutableArgOffsets);
}

//===----------------------------------------------------------------------===//
// System V x86-64 vector parameters only a variadic call reads
//===----------------------------------------------------------------------===//

void detectSummaryVectorParams(MedFunc &Func, const TargetRegInfo &TRI,
                               const GPRReadWidths &Summary, Arch TargetArch,
                               BinaryFormat Fmt) {
  // Every caller passes the vector argument registers this function's
  // entry-read summary lists (LowToMed).  One the body reads, if only as an
  // operand of a call it passes the register to, has an entry copy that
  // detectFPParams follows.  A call to a variadic function that saves the
  // vector registers for va_arg has no such operand: it passes the doubles
  // its AL counts, which the summary reads (RegisterStep::VectorCount), a
  // register this function only passes on included.  `long gd(double x)
  // {return logv("y", x);}` is `lea rdi; mov al, 1; jmp logv`.  Such a
  // register is the double parameter it carries, as a register the summary
  // lists that the body never reads still holds its integer parameter's
  // position (detectRegisterParams).
  if (Func.Blocks.empty())
    return;
  auto CopiedAtEntry = [&](uint64_t Register) {
    for (const MedOp &Op : Func.Blocks.front().Ops) {
      if (Op.Opcode != NdOp::COPY)
        return false;
      if (med_calling_conv_detail::isEntryLiveInCopy(Op, Register))
        return true;
    }
    return false;
  };
  const auto VectorRegs = TRI.floatingParamRegs(Fmt);
  for (size_t K = 0; K < VectorRegs.size() && K < kX64VectorArgumentFamilies;
       ++K) {
    const uint64_t Register = VectorRegs[K];
    const uint8_t Width = Summary[kX64VectorFamilyBase + K];
    if (!Width || CopiedAtEntry(Register) ||
        llvm::any_of(Func.Params,
                     [&](const MedVar &P) { return P.RegOff == Register; }))
      continue;
    MedVar Param;
    Param.Kind = MedVar::Param;
    Param.Id = -1;
    Param.Size = TRI.FPABIRegWidth;
    Param.RegOff = Register;
    Param.TheArch = TargetArch;
    // The floating parameters follow the integer ones in register order.
    auto At = llvm::find_if(Func.Params, [&](const MedVar &P) {
      return TRI.isFPArgReg(P.RegOff, Fmt) && P.RegOff > Register;
    });
    Func.Params.insert(At, Param);
    if (Width == sizeof(float) || Width == sizeof(double))
      Func.FPParamScalarBytes[Register] = Width;
  }
}

namespace med_calling_conv_detail {

std::optional<StackMemoryRead> stackMemoryRead(const MedOp &Op) {
  if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return std::nullopt;
  if (Op.Opcode == NdOp::LOAD && Op.NumInputs == 1 && Op.Output.Size)
    return StackMemoryRead{0, Op.Output.Size};
  if (Op.MemoryOrdering != NdMemoryOrdering::None)
    return std::nullopt;
  if (Op.Opcode != NdOp::INTRINSIC || !Op.NumInputs || !Op.Inputs[0].isConst())
    return std::nullopt;
  const auto Id = static_cast<Intrinsic>(Op.Inputs[0].ConstVal);
  if (Op.Inputs[0].ConstVal != unsigned(Id) || !isX86FPStateMemoryIntrinsic(Id))
    return std::nullopt;
  const auto Shape = x86FPStateMedShape(Op);
  if (!x86FPStateShapeIsValid(Id, Shape))
    return std::nullopt;
  if (Id == Intrinsic::X86F16CStoreState)
    return std::nullopt;
  const unsigned Bytes =
      x86FPStateMemoryBytes(Id, Shape.OutputSize, Shape.Control);
  if (Id == Intrinsic::X86F16CReadState ||
      Id == Intrinsic::X86FPPackedConvertMemoryState)
    return StackMemoryRead{1, Bytes, false};
  if (Id == Intrinsic::X86FPMaskCompareMemoryState)
    return StackMemoryRead{1, Bytes, x86FPMaskCompareIsScalar(Shape.Control)};
  if (Id == Intrinsic::X86FPComiMemoryState)
    return StackMemoryRead{1, Bytes, true};
  if (Id == Intrinsic::X86FPScalarConvertMemoryState)
    // This denotes an eligible scalar completion source, including raw integer
    // bits. Its own conversion contract retains the source's numerical type.
    return StackMemoryRead{1, Bytes, true};
  const bool Scalar = Id == Intrinsic::X86FPApprox12MemoryState
                          ? x86FPApprox12IsScalar(Shape.Control)
                      : Id == Intrinsic::X86FPRoundMemoryState
                          ? x86FPRoundStateIsScalar(Shape.Control)
                          : x86FPArithStateIsScalar(Shape.Control);
  return StackMemoryRead{1, Bytes, Scalar};
}

void preserveStackReadHomes(
    const MedFunc &Func, int64_t Base, unsigned Slot,
    llvm::function_ref<std::optional<int64_t>(const MedVar &)> Trace,
    std::set<int64_t> &MutableSlots) {
  // Packed and straddling reads require physical homes regardless of prior
  // writes. Other multi-slot reads propagate mutability between their homes.
  // Resolve each immutable entry-SP query once instead of rescanning the
  // whole function for every step through a chain of overlapping reads.
  llvm::SmallVector<std::pair<int64_t, int64_t>, 8> DependentRanges;
  for (const auto &Block : Func.Blocks)
    for (const auto &Op : Block.Ops) {
      if (Op.Opcode == NdOp::STORE && Op.NumInputs >= 2 &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::Default)
        if (const auto Offset = Trace(Op.Inputs[0])) {
          const int64_t First = Base + ((*Offset - Base) / Slot) * Slot;
          const int64_t Last =
              Base + ((*Offset - Base + Op.Inputs[1].Size - 1) / Slot) * Slot;
          for (int64_t Home = First; Home <= Last; Home += Slot)
            MutableSlots.insert(Home);
        }
      const auto Read = stackMemoryRead(Op);
      if (!Read)
        continue;
      const auto Offset = Trace(Op.Inputs[Read->AddressInput]);
      if (!Offset)
        continue;
      const int64_t First = Base + ((*Offset - Base) / Slot) * Slot;
      const int64_t Last =
          Base + ((*Offset - Base + Read->Bytes - 1) / Slot) * Slot;
      const unsigned ByteOffset = *Offset - First;
      const bool Pair = ByteOffset == 0 && Slot == 4 && Read->Bytes == 8;
      const bool Keep =
          Op.MemoryOrdering != NdMemoryOrdering::None ||
          (Read->AddressInput == 1
               ? !Read->ScalarFP || (!Pair && ByteOffset + Read->Bytes > Slot)
               : ByteOffset != 0 && ByteOffset + Read->Bytes > Slot);
      if (Keep) {
        for (int64_t Home = First; Home <= Last; Home += Slot)
          MutableSlots.insert(Home);
      } else if (First < Last) {
        DependentRanges.emplace_back(First, Last);
      }
      // A read contained in one slot cannot add a new mutable home.
    }

  if (DependentRanges.empty() || MutableSlots.empty())
    return;
  llvm::sort(DependentRanges);
  for (size_t I = 0; I < DependentRanges.size();) {
    const int64_t First = DependentRanges[I].first;
    int64_t Last = DependentRanges[I++].second;
    // Overlap connects homes; merely adjacent ranges remain independent.
    while (I < DependentRanges.size() && DependentRanges[I].first <= Last)
      Last = std::max(Last, DependentRanges[I++].second);
    bool Keep = false;
    for (int64_t Home = First; Home <= Last && !Keep; Home += Slot)
      Keep = MutableSlots.count(Home) != 0;
    if (Keep)
      for (int64_t Home = First; Home <= Last; Home += Slot)
        MutableSlots.insert(Home);
  }
}

void recoverFPStackReads(
    MedFunc &Func, Arch Architecture, int64_t Base, unsigned Slot,
    unsigned ParameterBase,
    llvm::function_ref<std::optional<int64_t>(const MedVar &)> Trace,
    const std::set<int64_t> &MutableSlots) {
  if (Architecture != Arch::X86 && Architecture != Arch::X64)
    return;
  int NextTemp = nextValueId(Func);
  struct Rewrite {
    MedOp Value;
    std::vector<MedOp> Prefix;
  };
  std::map<std::pair<size_t, size_t>, Rewrite> Rewrites;
  // Compute every trace before inserting operations: the ABI owner holds
  // pointers to the original unique definitions across all blocks.
  for (size_t B = 0; B < Func.Blocks.size(); ++B)
    for (size_t I = 0; I < Func.Blocks[B].Ops.size(); ++I) {
      const auto &Op = Func.Blocks[B].Ops[I];
      const auto Read = stackMemoryRead(Op);
      if (!Read || !Read->ScalarFP)
        continue;
      const auto Offset = Trace(Op.Inputs[Read->AddressInput]);
      if (!Offset)
        continue;
      const int64_t Home = Base + ((*Offset - Base) / Slot) * Slot;
      const unsigned ByteOffset = *Offset - Home;
      const bool Pair = ByteOffset == 0 && Slot == 4 && Read->Bytes == 8;
      if ((!Pair && ByteOffset + Read->Bytes > Slot) ||
          MutableSlots.count(Home) || (Pair && MutableSlots.count(Home + Slot)))
        continue;
      Rewrite R{Op, {}};
      MedVar Source;
      Source.Kind = MedVar::Param;
      Source.Id = ParameterBase + (Home - Base) / Slot;
      Source.RegOff = kNoParamReg;
      Source.Size = Read->Bytes;
      Source.TheArch = Architecture;
      if (Pair || ByteOffset) {
        MedOp Compose;
        Compose.Opcode = Pair ? NdOp::CONCAT : NdOp::SUBBYTES;
        Compose.Addr = Op.Addr;
        Compose.OriginSeq = Op.OriginSeq;
        Compose.Output = Source;
        Compose.Output.Kind = MedVar::Temp;
        Compose.Output.Id = NextTemp++;
        Source.Size = Slot;
        if (Pair) {
          auto High = Source;
          ++High.Id;
          Compose.addInput(High);
          Compose.addInput(Source);
        } else {
          Compose.addInput(Source);
          Compose.addInput(MedVar::makeConst(ByteOffset, 4));
        }
        R.Prefix.push_back(Compose);
        Source = Compose.Output;
      }
      const auto Id = static_cast<Intrinsic>(Op.Inputs[0].ConstVal);
      if (Id == Intrinsic::X86FPScalarConvertMemoryState) {
        R.Value.Inputs[0] =
            MedVar::makeConst(unsigned(Intrinsic::X86FPScalarConvertState), 2);
        R.Value.Inputs[1] = Source;
      } else if (Id == Intrinsic::X86FPFmaMemoryState) {
        R.Value.Inputs[0] =
            MedVar::makeConst(unsigned(Intrinsic::X86FPFmaState), 2);
        R.Value.Inputs[1] =
            MedVar::makeConst(Op.Inputs[2].ConstVal & ~UINT64_C(32), 2);
        R.Value.Inputs[2] = Op.Inputs[3];
        R.Value.Inputs[3] = Op.Inputs[4];
        R.Value.Inputs[4] = Source;
      } else if (Id == Intrinsic::X86FPMaskCompareMemoryState) {
        R.Value.Inputs[0] =
            MedVar::makeConst(unsigned(Intrinsic::X86FPMaskCompareState), 2);
        R.Value.Inputs[1] = Op.Inputs[2];
        R.Value.Inputs[2] = Op.Inputs[3];
        R.Value.Inputs[3] = Op.Inputs[4];
        R.Value.Inputs[4] = Source;
      } else if (Id == Intrinsic::X86FPComiMemoryState) {
        R.Value.Inputs[0] =
            MedVar::makeConst(unsigned(Intrinsic::X86FPComiState), 2);
        R.Value.Inputs[1] = Op.Inputs[2];
        R.Value.Inputs[2] = Op.Inputs[3];
        R.Value.Inputs[3] = Source;
      } else if (Id == Intrinsic::X86FPArithMemoryState) {
        R.Value.Inputs[0] =
            MedVar::makeConst(unsigned(Intrinsic::X86FPArithState), 2);
        R.Value.Inputs[1] = MedVar::makeConst(Op.Inputs[2].ConstVal & 31, 1);
        R.Value.Inputs[2] = Op.Inputs[3];
        R.Value.Inputs[3] = Source;
      } else {
        const auto ValueId = Id == Intrinsic::X86FPRoundMemoryState
                                 ? Intrinsic::X86FPRoundState
                                 : Intrinsic::X86FPApprox12State;
        R.Value.Inputs[0] = MedVar::makeConst(unsigned(ValueId), 2);
        R.Value.Inputs[1] = MedVar::makeConst(
            Op.Inputs[2].ConstVal &
                (ValueId == Intrinsic::X86FPRoundState ? 6 : 3),
            1);
        R.Value.Inputs[2] = Source;
      }
      Rewrites.emplace(std::pair{B, I}, std::move(R));
    }
  if (Rewrites.empty())
    return;
  for (size_t B = 0; B < Func.Blocks.size(); ++B) {
    auto &Ops = Func.Blocks[B].Ops;
    std::vector<MedOp> Rebuilt;
    for (size_t I = 0; I < Ops.size(); ++I) {
      const auto It = Rewrites.find({B, I});
      if (It != Rewrites.end()) {
        for (auto &Prefix : It->second.Prefix)
          Rebuilt.push_back(std::move(Prefix));
        Rebuilt.push_back(std::move(It->second.Value));
      } else
        Rebuilt.push_back(std::move(Ops[I]));
    }
    Ops = std::move(Rebuilt);
  }
}

/// An i386 parameter register can look "live-in" purely because the body uses
/// it as scratch in a way that reads its incoming bits — never because it
/// receives an argument.  Two idioms produce that false signal:
///   * a partial sub-register write (`setne %cl`, `mov %cx,..`) merges the
///     register's old upper bits (`(reg & 0xFFFFFF00) | new_low`);
///   * BSR/BSF model their architecturally-undefined zero-source destination as
///     the preserved old value (`SELECT(src==0, old_dst, computed)`), so the
///     first such instruction reads the register's incoming value.
/// Returns true when the register's live-in value (and everything transitively
/// copied from it) is consumed ONLY by those scratch idioms and never as a
/// genuine value, so it must not be recovered as a parameter (doing so injects
/// a phantom leading argument that shifts every real stack argument).
static bool liveInOnlyFeedsScratchImpl(const MedFunc &Func,
                                       uint64_t ParamRegOff,
                                       bool IgnoreStoredValues,
                                       bool IgnoreReturns = false) {
  if (Func.Blocks.empty())
    return false;

  llvm::DenseMap<med_calling_conv_detail::ValueKey, const MedOp *> Definitions;
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (!Op.Output.isConst())
        Definitions.try_emplace(med_calling_conv_detail::valueKey(Op.Output),
                                &Op);
  auto findDef = [&](const MedVar &V) -> const MedOp * {
    if (V.isConst())
      return nullptr;
    auto It = Definitions.find(med_calling_conv_detail::valueKey(V));
    return It == Definitions.end() ? nullptr : It->second;
  };

  // Seed the taint set with the entry-block live-in self-copies of the
  // register.
  llvm::SmallVector<MedVar, 2> Seeds;
  for (const auto &Op : Func.Blocks[0].Ops) {
    if (Op.Opcode != NdOp::COPY || Op.NumInputs < 1)
      continue;
    if (Op.Output.Kind == MedVar::Reg && Op.Output.RegOff == ParamRegOff &&
        Op.Inputs[0].Kind == MedVar::Reg && Op.Inputs[0].Id == Op.Output.Id) {
      Seeds.push_back(Op.Output);
      if (isRenamedEntryLiveInCopy(Op, ParamRegOff))
        Seeds.push_back(Op.Inputs[0]);
    }
  }
  if (Seeds.empty())
    return false; // no identifiable live-in value: keep existing behavior

  // The BSR/BSF zero-source preserve `SELECT(src==0, old_dst, computed)` reads
  // the register only as `old_dst` (input 1); `computed` is `(bits-1) -
  // LZCOUNT`. Matching that shape (not an arbitrary cmov) keeps a genuine
  // `cond?reg:y` parameter use out of the scratch bucket.
  auto isBsrBsfPreserve = [&](const MedOp &Op, int TaintedIdx) {
    if (Op.Opcode != NdOp::SELECT || Op.NumInputs != 3 || TaintedIdx != 1)
      return false;
    const MedOp *Comp = findDef(Op.Inputs[2]);
    if (!Comp || Comp->Opcode != NdOp::INT_SUB || Comp->NumInputs < 2)
      return false;
    const MedOp *Lz = findDef(Comp->Inputs[1]);
    return Lz && Lz->Opcode == NdOp::LZCOUNT;
  };

  // Track the exact incoming bits that survive each lane view/splice.  Clang
  // commonly lowers consecutive CH/CL writes as
  //
  //   SUBBYTES old_ecx, 0/2; CONCAT ...; COPY new_ecx
  //
  // rather than as an AND/OR mask.  Boolean taint would call the first
  // CONCAT a genuine use, even when every surviving incoming lane is later
  // discarded.  A bit mask distinguishes that scratch reconstruction from a
  // real regparm use of the preserved upper bytes.
  auto widthMask = [](uint16_t Size) -> std::optional<uint64_t> {
    if (Size == 0 || Size > sizeof(uint64_t))
      return std::nullopt;
    const unsigned Bits = static_cast<unsigned>(Size) * 8;
    return Bits == 64 ? ~uint64_t{0} : (uint64_t{1} << Bits) - 1;
  };

  uint16_t ParamWidth = 0;
  for (const MedVar &Seed : Seeds)
    ParamWidth = std::max(ParamWidth, Seed.Size);
  if (ParamWidth == 0 || ParamWidth > sizeof(uint64_t))
    return false;

  struct TaintUse {
    const MedOp *Op = nullptr;
    const PhiNode *Phi = nullptr;
  };
  llvm::DenseMap<med_calling_conv_detail::ValueKey,
                 llvm::SmallVector<TaintUse, 4>>
      Uses;
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis)
      for (const auto &[Pred, Arg] : Phi.Args) {
        (void)Pred;
        if (!Arg.isConst())
          Uses[med_calling_conv_detail::valueKey(Arg)].push_back(
              {nullptr, &Phi});
      }
    for (const MedOp &Op : Block.Ops)
      for (uint8_t I = 0; I < Op.NumInputs; ++I)
        if (!Op.Inputs[I].isConst())
          Uses[med_calling_conv_detail::valueKey(Op.Inputs[I])].push_back(
              {&Op, nullptr});
  }

  llvm::DenseMap<med_calling_conv_detail::ValueKey, uint64_t> TaintMasks;
  llvm::SmallVector<med_calling_conv_detail::ValueKey, 32> Worklist;
  auto taintMask = [&](const MedVar &V) -> uint64_t {
    if (V.isConst())
      return 0;
    auto It = TaintMasks.find(med_calling_conv_detail::valueKey(V));
    return It == TaintMasks.end() ? 0 : It->second;
  };
  const TargetRegInfo &TRI = getTargetRegInfo(Arch::X86);
  auto isScratchTransport = [&](const MedVar &V) {
    if (V.Kind == MedVar::Temp)
      return true;
    if (V.Kind != MedVar::Reg || V.Size == 0 || V.Size > sizeof(uint64_t))
      return false;
    const uint64_t End = V.RegOff + V.Size;
    if (End < V.RegOff)
      return false;
    const auto [WideReg, WideSize] = TRI.findWideReg(V.RegOff, V.Size);
    (void)WideSize;
    // Transport through an ordinary scratch register remains internal until a
    // later use proves otherwise.  Crossing into a frame register, the return
    // register, or the other regparm slot is already ABI-observable and must
    // keep the incoming parameter.  Permit the queried register itself even
    // when it aliases i386's secondary integer-return register.
    if (TRI.isFrameReg(WideReg) ||
        (WideReg != ParamRegOff && TRI.isReturnReg(WideReg)))
      return false;
    for (uint64_t OtherParam : TRI.IntParamRegs) {
      if (OtherParam == ParamRegOff)
        continue;
      const uint64_t OtherEnd = OtherParam + ParamWidth;
      if (V.RegOff < OtherEnd && OtherParam < End)
        return false;
    }
    return true;
  };
  bool InvalidTransport = false;
  auto addTaint = [&](const MedVar &Output, uint64_t Mask) {
    std::optional<uint64_t> OutputMask = widthMask(Output.Size);
    if (!OutputMask || !isScratchTransport(Output)) {
      InvalidTransport = Mask != 0;
      return;
    }
    Mask &= *OutputMask;
    if (Mask == 0)
      return;
    uint64_t &Known = TaintMasks[med_calling_conv_detail::valueKey(Output)];
    const uint64_t Added = Mask & ~Known;
    Known |= Mask;
    if (Added != 0)
      Worklist.push_back(med_calling_conv_detail::valueKey(Output));
  };
  for (const MedVar &Seed : Seeds) {
    std::optional<uint64_t> Mask = widthMask(Seed.Size);
    if (!Mask)
      return false;
    addTaint(Seed, *Mask);
    if (InvalidTransport)
      return false;
  }

  auto propagateOp = [&](const MedOp &Op) {
    // A return under an ABI that returns nothing in a register reads none of
    // it (Go before its internal ABI).
    if (IgnoreReturns && Op.Opcode == NdOp::RETURN)
      return true;
    llvm::SmallVector<uint64_t, 6> InputMasks(Op.NumInputs, 0);
    bool HasTaint = false;
    for (uint8_t I = 0; I < Op.NumInputs; ++I) {
      InputMasks[I] = taintMask(Op.Inputs[I]);
      HasTaint |= InputMasks[I] != 0;
    }
    if (!HasTaint)
      return true;

    // When looking outside the ordinary argument registers, saving an
    // incoming value is not enough to call it an argument. A separate value
    // use must establish it; the address of a store is still such a use.
    if (IgnoreStoredValues && Op.Opcode == NdOp::STORE && Op.NumInputs == 2 &&
        InputMasks[0] == 0 && llvm::is_contained(Seeds, Op.Inputs[1]))
      return true;

    // BSR/BSF's old-destination operand is architecturally undefined when
    // selected.  It must not make a scratch destination into an argument.
    if (isBsrBsfPreserve(Op, 1)) {
      bool OnlyPreservedDestination = InputMasks[1] != 0;
      for (uint8_t I = 0; I < Op.NumInputs; ++I)
        if (I != 1)
          OnlyPreservedDestination &= InputMasks[I] == 0;
      if (OnlyPreservedDestination)
        return true;
    }

    uint64_t OutputTaint = 0;
    switch (Op.Opcode) {
    case NdOp::COPY:
      if (Op.NumInputs != 1)
        return false;
      OutputTaint = InputMasks[0];
      break;
    case NdOp::INT_ZEXT:
      if (Op.NumInputs != 1)
        return false;
      OutputTaint = InputMasks[0];
      break;
    case NdOp::INT_SEXT: {
      if (Op.NumInputs != 1 || Op.Inputs[0].Size == 0 ||
          Op.Inputs[0].Size > sizeof(uint64_t))
        return false;
      OutputTaint = InputMasks[0];
      const unsigned SignBit = static_cast<unsigned>(Op.Inputs[0].Size) * 8 - 1;
      std::optional<uint64_t> OutputMask = widthMask(Op.Output.Size);
      if (!OutputMask)
        return false;
      if (OutputTaint & (uint64_t{1} << SignBit))
        OutputTaint |= *OutputMask & (~uint64_t{0} << SignBit);
      break;
    }
    case NdOp::SUBBYTES: {
      if (Op.NumInputs < 2 || Op.Inputs[1].Kind != MedVar::Const)
        return false;
      const uint64_t Offset = Op.Inputs[1].ConstVal;
      OutputTaint =
          Offset >= sizeof(uint64_t) ? 0 : InputMasks[0] >> (Offset * 8);
      break;
    }
    case NdOp::CONCAT: {
      if (Op.NumInputs != 2 || Op.Inputs[1].Size == 0 ||
          Op.Inputs[1].Size > sizeof(uint64_t))
        return false;
      const unsigned LowBits = static_cast<unsigned>(Op.Inputs[1].Size) * 8;
      if (LowBits == 64 && InputMasks[0] != 0)
        return false;
      OutputTaint = InputMasks[1];
      if (LowBits < 64)
        OutputTaint |= InputMasks[0] << LowBits;
      break;
    }
    case NdOp::SELECT:
      // A CMOV choosing between two partially written registers carries
      // their lanes, not the whole incoming register. The condition itself
      // is an observation, as is a later read of either preserved lane.
      if (Op.NumInputs != 3 || InputMasks[0] ||
          Op.Inputs[1].Size != Op.Output.Size ||
          Op.Inputs[2].Size != Op.Output.Size)
        return false;
      OutputTaint = InputMasks[1] | InputMasks[2];
      if (OutputTaint & 0xff)
        return false;
      break;
    case NdOp::INT_XOR:
      if (Op.NumInputs != 2 || Op.Inputs[0].Size != Op.Output.Size ||
          Op.Inputs[1].Size != Op.Output.Size)
        return false;
      OutputTaint = InputMasks[0] | InputMasks[1];
      if (OutputTaint & 0xff)
        return false;
      break;
    case NdOp::INT_EQUAL:
    case NdOp::INT_NOTEQUAL:
    case NdOp::INT_LESS:
    case NdOp::INT_SLESS:
    case NdOp::INT_CARRY:
    case NdOp::INT_SOVF:
    case NdOp::INT_SBOR:
      // Parameter discovery precedes flag DCE. DEC computes ZF/SF/OF
      // even when only BX survives. A flag read (including a PHI input)
      // still observes the whole arithmetic operation.
      return Op.NumInputs == 2 && !((InputMasks[0] | InputMasks[1]) & 0xff) &&
             (Op.Output.Kind == MedVar::Flag ||
              (Op.Output.Kind == MedVar::Reg &&
               TRI.isFlag(Op.Output.RegOff, Op.Output.Size))) &&
             !Uses.contains(valueKey(Op.Output));
    case NdOp::INT_ADD:
    case NdOp::INT_SUB: {
      // An add or subtract can propagate a carry or borrow upwards only.
      // Keep ordinary arithmetic uses; only transport a preserved upper
      // slice. A separate flags computation still reads its own inputs.
      if (Op.NumInputs != 2 || Op.Inputs[0].Size != Op.Output.Size ||
          Op.Inputs[1].Size != Op.Output.Size)
        return false;
      const uint64_t Lanes = InputMasks[0] | InputMasks[1];
      // A terminal full-width arithmetic operation is itself a use.
      // Only a downstream consumer can prove the upper lanes discarded.
      if ((Lanes & 0xff) || !Uses.contains(valueKey(Op.Output)))
        return false;
      OutputTaint = Lanes | (uint64_t{0} - Lanes);
      break;
    }
    case NdOp::INT_AND: {
      if (Op.NumInputs != 2)
        return false;
      const int ConstIdx = Op.Inputs[0].Kind == MedVar::Const
                               ? 0
                               : (Op.Inputs[1].Kind == MedVar::Const ? 1 : -1);
      if (ConstIdx < 0)
        return false;
      OutputTaint =
          InputMasks[ConstIdx == 0 ? 1 : 0] & Op.Inputs[ConstIdx].ConstVal;
      break;
    }
    case NdOp::INT_OR:
      if (Op.NumInputs != 2)
        return false;
      OutputTaint = InputMasks[0] | InputMasks[1];
      if (Op.Inputs[0].Kind == MedVar::Const)
        OutputTaint = InputMasks[1] & ~Op.Inputs[0].ConstVal;
      else if (Op.Inputs[1].Kind == MedVar::Const)
        OutputTaint = InputMasks[0] & ~Op.Inputs[1].ConstVal;
      break;
    default:
      return false; // a genuine consumer: keep the register parameter
    }

    addTaint(Op.Output, OutputTaint);
    return !InvalidTransport;
  };

  while (!Worklist.empty()) {
    const med_calling_conv_detail::ValueKey Changed = Worklist.pop_back_val();
    auto UsesIt = Uses.find(Changed);
    if (UsesIt == Uses.end())
      continue;
    for (const TaintUse &Use : UsesIt->second) {
      if (Use.Phi) {
        uint64_t Mask = 0;
        for (const auto &[Pred, Arg] : Use.Phi->Args) {
          (void)Pred;
          Mask |= taintMask(Arg);
        }
        addTaint(Use.Phi->Output, Mask);
        if (InvalidTransport)
          return false;
        continue;
      }
      if (!propagateOp(*Use.Op))
        return false;
    }
  }

  return true; // all surviving incoming lanes feed scratch reconstruction only
}

bool liveInOnlyFeedsScratch(const MedFunc &Func, uint64_t ParamRegOff) {
  return liveInOnlyFeedsScratchImpl(Func, ParamRegOff, false);
}

bool liveInOnlyFeedsScratchOrReturns(const MedFunc &Func,
                                     uint64_t ParamRegOff) {
  return liveInOnlyFeedsScratchImpl(Func, ParamRegOff, false,
                                    /*IgnoreReturns=*/true);
}

static bool liveInReachesUse(const MedFunc &Func, uint64_t RegOff,
                             bool IncludeReturns, bool IgnoreStoredValues) {
  if (Func.Blocks.empty())
    return !IgnoreStoredValues;
  llvm::SmallVector<MedVar, 2> Seeds;
  for (const MedOp &Op : Func.Blocks.front().Ops) {
    if (Op.Opcode != NdOp::COPY)
      break;
    if (!isEntryLiveInCopy(Op, RegOff))
      continue;
    Seeds.push_back(Op.Output);
    if (isRenamedEntryLiveInCopy(Op, RegOff))
      Seeds.push_back(Op.Inputs[0]);
  }
  if (Seeds.empty())
    return !IgnoreStoredValues;
  // The operations that carry the value's bytes without reading them.
  auto Carries = [](const MedOp &Op) {
    switch (Op.Opcode) {
    case NdOp::COPY:
    case NdOp::SUBBYTES:
    case NdOp::INT_ZEXT:
    case NdOp::INT_SEXT:
    case NdOp::CONCAT:
      return true;
    default:
      return false;
    }
  };
  const ValueSet Reached = computeForwardValueClosure(
      Func, Seeds, [&](const MedOp &Op, unsigned) { return Carries(Op); });
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops) {
      if (Carries(Op))
        continue;
      // A return reads the integer return register whatever the function
      // returns (a float in XMM0 leaves EAX untouched).
      if (!IncludeReturns && Op.Opcode == NdOp::RETURN)
        continue;
      // A synthetic continuation passing a preserved jump register
      // through unchanged does not shift the caller's regparm prefix.
      if (IgnoreStoredValues && Op.Opcode == NdOp::CALL && Op.OriginSeq < 0 &&
          Op.NumInputs == 2 && Op.Inputs[0].isConst() &&
          Op.Inputs[0].ConstVal == Op.Addr && Op.IntegerCallSignature &&
          Op.IntegerCallSignature->Parameters.size() == 1) {
        const auto &Arg = Op.IntegerCallSignature->Parameters.front();
        if (Arg.Kind == SourceABICarrierKind::IntegerRegister &&
            Arg.Register == RegOff && Arg.Bytes == 4)
          continue;
      }
      // A push stores at the stack pointer itself; a spill to a frame slot,
      // read back later, is a use.
      const bool Push = Op.Opcode == NdOp::STORE && Op.NumInputs >= 2 &&
                        Op.Inputs[0].Kind == MedVar::Reg &&
                        Op.Inputs[0].RegOff ==
                            getTargetRegInfo(Op.Inputs[0].TheArch).StackPointer;
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (containsValue(Reached, Op.Inputs[I]) && !(Push && I == 1) &&
            !(IgnoreStoredValues && Op.Opcode == NdOp::STORE && I == 1))
          return true;
    }
  return false;
}

bool liveInReachesNonPushUse(const MedFunc &Func, uint64_t RegOff) {
  return liveInReachesUse(Func, RegOff, false, false);
}

bool liveInReachesLiveUse(const MedFunc &Func, uint64_t RegOff) {
  if (Func.Blocks.empty())
    return true;
  llvm::SmallVector<MedVar, 2> Seeds;
  for (const MedOp &Op : Func.Blocks.front().Ops) {
    if (Op.Opcode != NdOp::COPY)
      break;
    if (!isEntryLiveInCopy(Op, RegOff))
      continue;
    Seeds.push_back(Op.Output);
    if (isRenamedEntryLiveInCopy(Op, RegOff))
      Seeds.push_back(Op.Inputs[0]);
  }
  if (Seeds.empty())
    return true;
  auto Carries = [](const MedOp &Op) {
    switch (Op.Opcode) {
    case NdOp::COPY:
    case NdOp::SUBBYTES:
    case NdOp::INT_ZEXT:
    case NdOp::INT_SEXT:
    case NdOp::CONCAT:
      return true;
    default:
      return false;
    }
  };
  const ValueSet Reached = computeForwardValueClosure(
      Func, Seeds, [&](const MedOp &Op, unsigned) { return Carries(Op); });
  const TargetRegInfo &TRI = getTargetRegInfo(Seeds.front().TheArch);
  // A push stores at the stack pointer itself; a spill to a frame slot, read
  // back later, is a use.
  auto Push = [&](const MedOp &Op) {
    return Op.Opcode == NdOp::STORE && Op.NumInputs >= 2 &&
           Op.Inputs[0].Kind == MedVar::Reg &&
           Op.Inputs[0].RegOff == TRI.StackPointer;
  };
  // What may be needed before call recovery decides each call's arguments:
  // an effect MedDCE keeps but a return, which reads the integer return
  // register whatever the function returns, and every write of a register
  // but a flag, which a later call may take as an argument.  A temporary or
  // a flag is needed only where something needed reads it.
  auto RegisterWrite = [&](const MedOp &Op) {
    return Op.Output.Kind == MedVar::Reg &&
           !TRI.isFlag(Op.Output.RegOff, Op.Output.Size);
  };
  auto Root = [&](const MedOp &Op) {
    return Op.Opcode == NdOp::STORE || Op.Opcode == NdOp::ATOMIC_XCHG ||
           Op.Opcode == NdOp::ATOMIC_ADD || Op.Opcode == NdOp::ATOMIC_CMPXCHG ||
           Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
           Op.Opcode == NdOp::INTRINSIC || Op.Opcode == NdOp::BRANCH ||
           Op.Opcode == NdOp::COND_BR || Op.Opcode == NdOp::INDIR_BR ||
           Op.MemoryOrdering != NdMemoryOrdering::None ||
           Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
           RegisterWrite(Op);
  };
  llvm::DenseMap<ValueKey, const MedOp *> OpDefs;
  llvm::DenseMap<ValueKey, const PhiNode *> PhiDefs;
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis)
      if (Phi.Output.Id >= 0)
        PhiDefs.try_emplace(valueKey(Phi.Output), &Phi);
    for (const MedOp &Op : Block.Ops)
      if (Op.Output.Id >= 0)
        OpDefs.try_emplace(valueKey(Op.Output), &Op);
  }
  ValueSet Live;
  llvm::SmallVector<ValueKey, 32> Worklist;
  auto MarkLive = [&](const MedVar &V) {
    if (!V.isConst() && Live.insert(valueKey(V)).second)
      Worklist.push_back(valueKey(V));
  };
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (Op.Opcode != NdOp::RETURN && Root(Op))
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          if (!(Push(Op) && I == 1))
            MarkLive(Op.Inputs[I]);
  while (!Worklist.empty()) {
    const ValueKey Key = Worklist.pop_back_val();
    if (const auto Def = OpDefs.find(Key); Def != OpDefs.end()) {
      for (unsigned I = 0; I < Def->second->NumInputs; ++I)
        MarkLive(Def->second->Inputs[I]);
    } else if (const auto Phi = PhiDefs.find(Key); Phi != PhiDefs.end()) {
      for (const auto &[Pred, Arg] : Phi->second->Args) {
        (void)Pred;
        MarkLive(Arg);
      }
    }
  }
  for (const MedBlock &Block : Func.Blocks)
    for (const MedOp &Op : Block.Ops) {
      if (Op.Opcode == NdOp::RETURN || isEntryLiveInCopy(Op, RegOff) ||
          !(Root(Op) ||
            (Op.Output.Id >= 0 && containsValue(Live, Op.Output))) ||
          (Carries(Op) && !RegisterWrite(Op)))
        continue;
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (containsValue(Reached, Op.Inputs[I]) && !(Push(Op) && I == 1))
          return true;
    }
  return false;
}

namespace {

/// Where the values of a function that come from the stack pointer point, from
/// the stack pointer it was entered with.
class StackValues {
public:
  explicit StackValues(const MedFunc &Func) : Func(Func) {
    const uint64_t SP = getTargetRegInfo(Arch::X86).StackPointer;
    for (const MedOp &Op : Func.Blocks.front().Ops) {
      if (Op.Opcode != NdOp::COPY)
        break;
      if (isEntryLiveInCopy(Op, SP)) {
        Offsets[valueKey(Op.Output)] = 0;
        Offsets[valueKey(Op.Inputs[0])] = 0;
      }
    }
    // Blocks come in an order that defines before most uses; a join of the same
    // distance takes a second look.
    for (unsigned Pass = 0; Pass < 2; ++Pass)
      for (const MedBlock &Block : Func.Blocks) {
        for (const PhiNode &Phi : Block.Phis) {
          std::optional<int64_t> Agreed;
          bool Same = true;
          for (const auto &[Pred, Arg] : Phi.Args) {
            (void)Pred;
            const auto At = find(Arg);
            Same &= At && (!Agreed || *Agreed == *At);
            if (At)
              Agreed = At;
          }
          if (Same && Agreed)
            Offsets[valueKey(Phi.Output)] = *Agreed;
        }
        for (const MedOp &Op : Block.Ops)
          note(Op);
      }
  }

  std::optional<int64_t> find(const MedVar &V) const {
    if (V.isConst())
      return std::nullopt;
    const auto It = Offsets.find(valueKey(V));
    return It == Offsets.end() ? std::nullopt
                               : std::optional<int64_t>(It->second);
  }

  /// Whether a pointer the function lets go of can reach the word at \p Slot:
  /// one no higher than it, since nothing indexes a frame downward.
  bool mayEscapeTo(int64_t Slot) const {
    const auto Reaches = [&](const MedVar &V) {
      const auto At = find(V);
      return At && *At <= Slot + int64_t(sizeof(uint32_t)) - 1;
    };
    for (const MedBlock &Block : Func.Blocks) {
      for (const PhiNode &Phi : Block.Phis)
        if (!find(Phi.Output))
          for (const auto &[Pred, Arg] : Phi.Args) {
            (void)Pred;
            if (Reaches(Arg))
              return true;
          }
      for (const MedOp &Op : Block.Ops) {
        if (carries(Op) || Op.Opcode == NdOp::LOAD)
          continue;
        for (unsigned I = 0; I < Op.NumInputs; ++I)
          if (!(Op.Opcode == NdOp::STORE && I == 0) && Reaches(Op.Inputs[I]))
            return true;
      }
    }
    return false;
  }

private:
  const MedFunc &Func;
  llvm::DenseMap<ValueKey, int64_t> Offsets;

  /// Whether \p Op only moves a stack address along, with its output known.
  static bool carries(const MedOp &Op) {
    switch (Op.Opcode) {
    case NdOp::COPY:
    case NdOp::INT_ZEXT:
      return true;
    case NdOp::INT_ADD:
    case NdOp::INT_SUB:
      return Op.NumInputs == 2 && Op.Inputs[1].isConst();
    default:
      return false;
    }
  }

  void note(const MedOp &Op) {
    if (!carries(Op) || !Op.NumInputs)
      return;
    const auto Base = find(Op.Inputs[0]);
    if (!Base)
      return;
    int64_t Offset = *Base;
    if (Op.Opcode == NdOp::INT_ADD)
      Offset += llvm::SignExtend64<32>(Op.Inputs[1].ConstVal);
    else if (Op.Opcode == NdOp::INT_SUB)
      Offset -= llvm::SignExtend64<32>(Op.Inputs[1].ConstVal);
    Offsets[valueKey(Op.Output)] = Offset;
  }
};

/// A caller can pass the address of a local after initializing it. When
/// the first push reserves that local, a later escape cannot observe the
/// entry word. Require a straight-line prefix with no previous publication,
/// reads, calls, registration frame or non-stack memory access.
bool overwrittenBeforeExposure(const MedFunc &Func, const StackValues &Stack,
                               int64_t Slot, size_t Push) {
  constexpr int64_t Word = sizeof(uint32_t);
  const MedBlock &Entry = Func.Blocks.front();
  const auto &Ops = Entry.Ops;
  if (Func.SkippedSSA || Func.AnalystStackFrame || Func.RegistrationStates ||
      Func.ExceptionMetadata || Func.EntryKind != StackEntryKind::Call ||
      !Entry.Preds.empty() || !Entry.Phis.empty() || Slot != -Word || !Push ||
      Ops[Push].Addr != Func.Entry || Ops[Push].Inputs[1].Size != Word ||
      Ops[Push].MemoryOrdering != NdMemoryOrdering::None ||
      Ops[Push].MemoryAddressSpace != NdMemoryAddressSpace::Default)
    return false;
  const MedOp &Alloc = Ops[Push - 1];
  if (Alloc.Dead || Alloc.Opcode != NdOp::INT_SUB || Alloc.NumInputs != 2 ||
      Alloc.Output.Size != Word || Alloc.Inputs[0].Size != Word ||
      Alloc.Addr != Func.Entry || Alloc.Output != Ops[Push].Inputs[0] ||
      !Alloc.Inputs[1].isConst() || Alloc.Inputs[1].ConstVal != Word ||
      Stack.find(Alloc.Inputs[0]) != 0)
    return false;
  for (size_t I = 0; I + 1 < Push; ++I)
    if (Ops[I].Opcode != NdOp::COPY)
      return false;
  for (size_t I = Push + 1; I < Ops.size(); ++I) {
    const MedOp &Op = Ops[I];
    switch (Op.Opcode) {
    case NdOp::COPY:
    case NdOp::INT_ZEXT:
    case NdOp::SUBBYTES:
    case NdOp::INT_ADD:
    case NdOp::INT_SUB:
      // Do not treat a narrowed alias as the original stack address.
      if (!Op.NumInputs || Op.Inputs[0].Size < Word || Op.Output.Size < Word)
        return false;
      continue;
    case NdOp::STORE: {
      if (Op.Dead || Op.NumInputs != 2 ||
          Op.MemoryOrdering != NdMemoryOrdering::None ||
          Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
          Op.Inputs[0].Size < Word || !Op.Inputs[1].isConst() ||
          Op.Inputs[1].Size != Word)
        return false;
      const auto At = Stack.find(Op.Inputs[0]);
      if (!At || *At > Slot || *At % Word)
        return false;
      if (*At == Slot)
        return true;
      break;
    }
    default:
      return false;
    }
  }
  return false;
}

/// A framed i386 function can push a scratch register to make room for
/// a local and then initialize it with an import's return value. Only
/// cross a fixed, callee-cleaned call with a complete set of constant
/// stack arguments below the local. Match the SSA loads as well as the
/// declared locations, so no argument can contain a pointer to this slot.
bool overwrittenByImportResult(const MedFunc &Func, const BinaryImage &Image,
                               const StackValues &Stack, int64_t Slot,
                               size_t Push) {
  constexpr int64_t Word = sizeof(uint32_t);
  const MedBlock &Entry = Func.Blocks.front();
  const auto &Ops = Entry.Ops;
  if (Slot != -2 * Word || Func.SkippedSSA || !Func.CompleteLiftCoverage ||
      Func.AnalystStackFrame || Func.RegistrationStates ||
      Func.ExceptionMetadata || Func.EntryKind != StackEntryKind::Call ||
      !Entry.Preds.empty() || !Entry.ExceptionalPreds.empty() ||
      !Entry.Phis.empty() || !Entry.ExceptionalSuccs.empty() ||
      Image.Arch != Arch::X86 || Image.abiFormat() != BinaryFormat::COFF ||
      Image.IsRelocatable || Image.functionHasBytePatch(Func.Entry))
    return false;
  auto Plain = [](const MedOp &Op) {
    return !Op.Dead && Op.MemoryOrdering == NdMemoryOrdering::None &&
           Op.MemoryAddressSpace == NdMemoryAddressSpace::Default;
  };
  if (!Plain(Ops[Push]) || Ops[Push].Inputs[0].Size != Word ||
      Ops[Push].Inputs[1].Size != Word)
    return false;
  size_t I = Push + 1;
  int64_t Bottom = Slot;
  while (I + 1 < Ops.size() && Ops[I].Opcode == NdOp::INT_SUB) {
    const MedOp &Alloc = Ops[I++];
    const MedOp &Store = Ops[I++];
    if (Alloc.Dead || Alloc.NumInputs != 2 || Alloc.Inputs[0].Size != Word ||
        Alloc.Output.Kind != MedVar::Reg ||
        Alloc.Output.RegOff != x86reg::RSP || Alloc.Output.Size != Word ||
        !Alloc.Inputs[1].isConst() || Alloc.Inputs[1].ConstVal != Word ||
        Stack.find(Alloc.Inputs[0]) != Bottom ||
        Stack.find(Alloc.Output) != Bottom - Word ||
        Store.Opcode != NdOp::STORE || !Plain(Store) || Store.NumInputs != 2 ||
        Store.Inputs[0].Size != Word || Store.Inputs[0] != Alloc.Output ||
        !Store.Inputs[1].isConst() || Store.Inputs[1].Size != Word)
      return false;
    Bottom -= Word;
  }
  const size_t Count = static_cast<size_t>((Slot - Bottom) / Word);
  if (!Count || Ops.size() - I < 2 * Count + 2)
    return false;
  const MedOp &Call = Ops[I + 2 * Count];
  if (Call.Dead || Call.Opcode != NdOp::INDIR_CALL || Call.DoesNotReturn ||
      !Call.IntegerCallSignature || Call.CalleeVariadicFrom >= 0 ||
      Call.CalleeRegisterArgs != 0 || Call.CalleeVectorArgs != 0 ||
      Call.NumInputs != Count + 1 || !Call.Inputs[0].isConst() ||
      Call.Inputs[0].Size != Word || Call.CalleeStackArgs != int(Count) ||
      Call.IntegerCallSignature->Parameters.size() != Count ||
      Call.Output.Kind != MedVar::Reg || Call.Output.RegOff != x86reg::RAX ||
      Call.Output.Size != Word)
    return false;
  const Import *Target = Image.findImportAt(Call.Inputs[0].ConstVal);
  if (!Target || Target->IATAddr != Call.Inputs[0].ConstVal)
    return false;
  for (size_t J = 0; J != Count; ++J) {
    // Signature offsets include the return address pushed by CALL.
    const auto &Arg = Call.IntegerCallSignature->Parameters[J];
    const MedOp &Address = Ops[I++];
    const MedOp &Read = Ops[I++];
    if (Arg.Kind != SourceABICarrierKind::Stack || Arg.Bytes != Word ||
        Arg.StackOffset != int64_t(J + 1) * Word ||
        Address.Opcode != NdOp::INT_ADD || Address.Dead ||
        Address.NumInputs != 2 || Address.Addr != Call.Addr ||
        Address.Output.Size != Word || Address.Inputs[0].Size != Word ||
        Stack.find(Address.Output) != Bottom + Arg.StackOffset - Word ||
        Read.Opcode != NdOp::LOAD || Read.NumInputs != 1 || !Plain(Read) ||
        Read.Inputs[0].Size != Word || Read.Inputs[0] != Address.Output ||
        Read.Output.Size != Word || Call.Inputs[J + 1].Size != Word ||
        Read.Output != Call.Inputs[J + 1] || Read.Addr != Call.Addr)
      return false;
  }
  ++I;
  const MedOp &Pop = Ops[I++];
  if (Pop.Dead || Pop.Opcode != NdOp::INT_ADD || Pop.Addr != Call.Addr ||
      Pop.NumInputs != 2 || Pop.Inputs[0].Size != Word ||
      Pop.Output.Kind != MedVar::Reg || Pop.Output.RegOff != x86reg::RSP ||
      Pop.Output.Size != Word || !Pop.Inputs[1].isConst() ||
      Pop.Inputs[1].ConstVal != Count * Word ||
      Stack.find(Pop.Inputs[0]) != Bottom || Stack.find(Pop.Output) != Slot)
    return false;
  for (; I < Ops.size(); ++I) {
    const MedOp &Op = Ops[I];
    if (Op.Opcode == NdOp::STORE)
      return Plain(Op) && Op.NumInputs == 2 && Op.Inputs[0].Size >= Word &&
             Op.Inputs[1].Size == Word && Op.Inputs[1] == Call.Output &&
             Stack.find(Op.Inputs[0]) == Slot;
    if (!Op.NumInputs || Op.Inputs[0].Size < Word ||
        (Op.Opcode != NdOp::COPY && Op.Opcode != NdOp::INT_ADD &&
         Op.Opcode != NdOp::INT_ZEXT) ||
        Op.Dead || !Stack.find(Op.Output) || Op.Output.Size < Word)
      return false;
  }
  return false;
}

/// Whether the word at \p Slot, written just before \p After in the entry
/// block, is written again before anything reads it on every path.  A call
/// could read it as its stack argument.
bool wordIsWrittenBeforeRead(const MedFunc &Func, const StackValues &Stack,
                             int64_t Slot, size_t After) {
  const auto Overlaps = [&](const MedVar &Address, uint16_t Size) {
    const auto At = Stack.find(Address);
    return At && *At < Slot + int64_t(sizeof(uint32_t)) && Slot < *At + Size;
  };
  llvm::SmallVector<std::pair<int, size_t>, 8> Work{{0, After}};
  llvm::DenseSet<int> Seen;
  while (!Work.empty()) {
    const auto [Id, From] = Work.pop_back_val();
    if (Id < 0 || size_t(Id) >= Func.Blocks.size())
      return false;
    const MedBlock &Block = Func.Blocks[Id];
    bool Ended = false;
    for (size_t I = From; I < Block.Ops.size() && !Ended; ++I) {
      const MedOp &Op = Block.Ops[I];
      switch (Op.Opcode) {
      case NdOp::CALL:
      case NdOp::INDIR_CALL:
        return false;
      case NdOp::LOAD:
        if (Op.NumInputs && Overlaps(Op.Inputs[0], Op.Output.Size))
          return false;
        break;
      case NdOp::STORE:
        if (Op.NumInputs < 2)
          break;
        if (Stack.find(Op.Inputs[0]) == Slot &&
            Op.Inputs[1].Size == sizeof(uint32_t))
          Ended = true;
        else if (Overlaps(Op.Inputs[0], Op.Inputs[1].Size))
          return false;
        break;
      default:
        break;
      }
    }
    if (Ended)
      continue;
    for (int Succ : Block.Succs)
      if (Seen.insert(Succ).second)
        Work.push_back({Succ, 0});
  }
  return true;
}

/// Whether anything but \p Copy reads the value \p LiveIn.
bool isReadElsewhere(const MedFunc &Func, const MedVar &LiveIn,
                     const MedOp &Copy) {
  const auto Same = [&](const MedVar &V) {
    return !V.isConst() && valueKey(V) == valueKey(LiveIn);
  };
  for (const MedBlock &Block : Func.Blocks) {
    for (const PhiNode &Phi : Block.Phis)
      for (const auto &[Pred, Arg] : Phi.Args) {
        (void)Pred;
        if (Same(Arg))
          return true;
      }
    for (const MedOp &Op : Block.Ops) {
      if (&Op == &Copy)
        continue;
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        if (Same(Op.Inputs[I]))
          return true;
    }
  }
  return false;
}

/// The direct MSVC C++ frame reserves its SavedESP cell with PUSH ECX.
/// The source continuation analysis has proved the stack the runtime
/// resumes on. Check the two straight-line installation orders separately:
/// neither exposes the reserved value to a call, an active try, or a read.
/// This is a display proof only. Keep the physical frame untouched.
bool dropCxxStackReservation(MedFunc &Func, const BinaryImage &Image) {
  if (!Func.AnalysisOnly || Func.SkippedSSA || Func.AnalystStackFrame ||
      Func.EntryKind != StackEntryKind::Call || !Func.RegistrationStates ||
      Func.RegistrationStates->AnalysisCxxContinuations.empty() ||
      !Func.ExceptionMetadata || Image.Arch != Arch::X86 ||
      Image.abiFormat() != BinaryFormat::COFF)
    return false;
  const auto &EH = *Func.ExceptionMetadata;
  if (EH.Encoding != ExceptionEncoding::X86CxxFuncInfo ||
      EH.ParseStatus != ExceptionParseStatus::Complete || !EH.Cxx ||
      !EH.Cxx->hasValidStateGraph() || !EH.Registration ||
      EH.CodeRange.Begin != Func.Entry || Func.Entry > UINT32_MAX ||
      (EH.Personality != ExceptionPersonality::CxxFrameHandler3 &&
       EH.Personality != ExceptionPersonality::CxxFrameHandlerX86) ||
      EH.Registration->cxxRuntimeFrameOffset() != 0 ||
      EH.Registration->RealignedFrame)
    return false;
  const auto &Chain = *EH.Registration;
  auto &Entry = Func.Blocks.front();
  if (Entry.StartAddr != Func.Entry || !Entry.Preds.empty() ||
      !Entry.ExceptionalPreds.empty() || !Entry.Phis.empty() ||
      Entry.Succs.size() != 1 ||
      size_t(Entry.Succs.front()) >= Func.Blocks.size())
    return false;
  auto &Body = Func.Blocks[Entry.Succs.front()];
  if (Body.Preds.size() != 1 || Body.Preds.front() != Entry.Id ||
      !Body.ExceptionalPreds.empty() || !Body.Phis.empty() ||
      Body.StartAddr != Entry.EndAddr)
    return false;

  va_t At = Func.Entry;
  auto Take = [&](std::initializer_list<uint8_t> Expected) {
    const auto *Bytes = Image.readVA(At, Expected.size());
    if (!Bytes || !std::equal(Expected.begin(), Expected.end(), Bytes))
      return false;
    At += Expected.size();
    return true;
  };
  // PUSH EBP; MOV EBP,ESP; PUSH -1; PUSH handler; PUSH FS:[0] via EAX.
  if (!Take({0x55, 0x8b, 0xec, 0x6a, 0xff, 0x68}))
    return false;
  const auto *Handler = Image.readVA(At, sizeof(uint32_t));
  if (!Handler || llvm::support::endian::read32le(Handler) != Chain.HandlerVA)
    return false;
  At += sizeof(uint32_t);
  if (!Take({0x64, 0xa1, 0, 0, 0, 0, 0x50}))
    return false;
  const bool InstallFirst = Chain.ChainInstallVA == At;
  if (InstallFirst &&
      (!Take({0x64, 0x89, 0x25, 0, 0, 0, 0}) || Body.StartAddr != At))
    return false;
  const va_t Push = At;
  if (!Take({0x51, 0x83, 0xec}))
    return false;
  const auto *Allocation = Image.readVA(At++, 1);
  if (!Allocation || int8_t(*Allocation) < int(sizeof(uint32_t)))
    return false;
  // Some GS frames place an extra copy of the cookie in a local
  // before saving EBX, ESI and EDI. All three registers follow the
  // allocation immediately in the other two layouts.
  const bool SavedFirst = Take({0x53, 0x56, 0x57});
  if (!InstallFirst) {
    // The one load between the reservation and its overwrite must
    // address the image, never the pending stack cell.
    if (!Take({0xa1}))
      return false;
    const auto *Cookie = Image.readVA(At, sizeof(uint32_t));
    if (!Cookie || !Image.readVA(llvm::support::endian::read32le(Cookie),
                                 sizeof(uint32_t)))
      return false;
    At += sizeof(uint32_t);
    if (!Take({0x33, 0xc5}) || (!SavedFirst && !Take({0x89, 0x45, 0xec})))
      return false;
  }
  if (!SavedFirst && (InstallFirst || !Take({0x53, 0x56, 0x57})))
    return false;
  if (!InstallFirst &&
      (!Take({0x50, 0x8d, 0x45, 0xf4}) || Chain.ChainInstallVA != At ||
       !Take({0x64, 0xa3, 0, 0, 0, 0}) || Body.StartAddr != At))
    return false;
  const va_t Save = At;
  if (!Take({0x89, 0x65, 0xf0}) || At > Body.EndAddr || At > EH.CodeRange.End)
    return false;
  constexpr int32_t Word = sizeof(uint32_t);
  const int32_t Slot = *Chain.RegistrationOffset - Word;
  const int32_t Saved = Slot - *Allocation - (InstallFirst ? 3 : 4) * Word;
  // Nested catch returns restore their own stack. Require an independent
  // parent continuation and agreement on every such return.
  bool Parent = false;
  for (const auto &C : Func.RegistrationStates->AnalysisCxxContinuations) {
    if (C.SavedCallbackVA)
      continue;
    if (C.SavedStackOffset != Saved)
      return false;
    Parent = true;
  }
  if (!Parent)
    return false;
  // The two stores must still agree in SSA. Coordinates in StackValues
  // include the word that saved EBP before establishing the frame.
  StackValues Stack(Func);
  auto &Ops = (InstallFirst ? Body : Entry).Ops;
  auto It = llvm::find_if(Ops, [&](const auto &Op) {
    return Op.Addr == Push && Op.Opcode == NdOp::STORE;
  });
  auto Store = llvm::find_if(Body.Ops, [&](const auto &Op) {
    return Op.Addr == Save && Op.Opcode == NdOp::STORE;
  });
  const auto AtSlot = [&](const MedOp &Op) {
    return !Op.Dead && Op.NumInputs == 2 && Op.Inputs[1].Size == Word &&
           Op.MemoryOrdering == NdMemoryOrdering::None &&
           Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
           Stack.find(Op.Inputs[0]) == Slot - Word;
  };
  if (It == Ops.end() || Store == Body.Ops.end() || !AtSlot(*It) ||
      !AtSlot(*Store) || It->Inputs[1].Kind != MedVar::Reg ||
      It->Inputs[0].Kind != MedVar::Reg ||
      It->Inputs[0].RegOff != x86reg::RSP ||
      It->Inputs[1].RegOff != x86reg::RCX || It->Inputs[1].SSAVer != 0 ||
      Store->Inputs[1].Kind != MedVar::Reg ||
      Store->Inputs[1].RegOff != x86reg::RSP ||
      Stack.find(Store->Inputs[1]) != Saved - Word)
    return false;
  Ops.erase(It);
  return true;
}

} // namespace

void dropReservingPushes(MedFunc &Func, const BinaryImage *Image) {
  if (Func.Blocks.empty())
    return;
  MedBlock &Entry = Func.Blocks.front();
  const TargetRegInfo &TRI = getTargetRegInfo(Arch::X86);
  // What the registers a call need not preserve came in with.
  llvm::SmallDenseMap<ValueKey, uint64_t, 8> Incoming;
  for (const MedOp &Op : Entry.Ops) {
    if (Op.Opcode != NdOp::COPY)
      break;
    for (const uint64_t Register : {x86reg::RAX, x86reg::RCX, x86reg::RDX})
      if (isEntryLiveInCopy(Op, Register)) {
        Incoming[valueKey(Op.Output)] = Register;
        Incoming[valueKey(Op.Inputs[0])] = Register;
      }
  }
  const auto IncomingRegister =
      [&](const MedVar &V) -> std::optional<uint64_t> {
    if (V.Kind != MedVar::Reg)
      return std::nullopt;
    if (const auto It = Incoming.find(valueKey(V)); It != Incoming.end())
      return It->second;
    // Written nowhere before this: `push eax` is all that reads it.
    if (V.SSAVer == 0 &&
        llvm::is_contained(
            std::array<uint64_t, 3>{x86reg::RAX, x86reg::RCX, x86reg::RDX},
            V.RegOff))
      return V.RegOff;
    return std::nullopt;
  };
  std::optional<StackValues> Stack;
  llvm::SmallVector<size_t, 2> Dropped;
  llvm::SmallVector<uint64_t, 2> Registers;
  if (Image && dropCxxStackReservation(Func, *Image))
    Registers.push_back(x86reg::RCX);
  for (size_t I = 0; I < Entry.Ops.size(); ++I) {
    const MedOp &Op = Entry.Ops[I];
    // An authenticated returning entry probe precedes the prologue.
    // Only walk past it when looking for a reservation, never when
    // proving that the reserved bytes are unobserved after the push.
    if ((Op.Addr == Func.Entry && Op.Opcode == NdOp::CALL &&
         Op.PreservesCallerSaved && !Op.Output.Size) ||
        Op.Opcode == NdOp::COPY ||
        (Op.Opcode == NdOp::INT_SUB && Op.Output.Kind == MedVar::Reg &&
         Op.Output.RegOff == TRI.StackPointer))
      continue;
    if (Op.Opcode != NdOp::STORE || Op.NumInputs < 2 ||
        Op.Inputs[0].Kind != MedVar::Reg ||
        Op.Inputs[0].RegOff != TRI.StackPointer)
      break;
    const auto Register = IncomingRegister(Op.Inputs[1]);
    if (!Register)
      continue;
    if (!Stack)
      Stack.emplace(Func);
    const auto Slot = Stack->find(Op.Inputs[0]);
    if (!Slot ||
        (Stack->mayEscapeTo(*Slot) &&
         !overwrittenBeforeExposure(Func, *Stack, *Slot, I)) ||
        (!wordIsWrittenBeforeRead(Func, *Stack, *Slot, I + 1) &&
         (!Image ||
          !overwrittenByImportResult(Func, *Image, *Stack, *Slot, I))))
      continue;
    Dropped.push_back(I);
    Registers.push_back(*Register);
  }
  for (size_t K = Dropped.size(); K-- > 0;)
    Entry.Ops.erase(Entry.Ops.begin() + static_cast<ptrdiff_t>(Dropped[K]));
  // The register is no parameter when nothing else reads what it came in with.
  for (const uint64_t Register : Registers) {
    const auto Copy = llvm::find_if(Entry.Ops, [&](const MedOp &Op) {
      return isEntryLiveInCopy(Op, Register);
    });
    if (Copy == Entry.Ops.end() || isReadElsewhere(Func, Copy->Output, *Copy) ||
        isReadElsewhere(Func, Copy->Inputs[0], *Copy))
      continue;
    Entry.Ops.erase(Copy);
  }
}

std::vector<uint64_t> additionalI386ParameterRegisters(const MedFunc &Func,
                                                       bool InheritedFrame) {
  std::vector<uint64_t> Registers;
  if (Func.Blocks.empty())
    return Registers;
  for (uint64_t Register : i386NonstandardArgumentRegisters()) {
    // Compilers can give private callees inputs in normally preserved
    // registers. Keep that exact machine carrier in the recovered order;
    // this does not declare an external platform calling convention.
    if (llvm::none_of(Func.Blocks.front().Ops, [&](const MedOp &Op) {
          return isEntryLiveInCopy(Op, Register);
        }))
      continue;
    // An inherited frame adds live forwarded and stored inputs. It does
    // not replace ordinary uses: a push of [reg] reads the address even
    // before call recovery has bound the pushed value to an argument.
    if ((liveInReachesUse(Func, Register, true, true) &&
         !liveInOnlyFeedsScratchImpl(Func, Register, true)) ||
        (InheritedFrame && liveInReachesLiveUse(Func, Register)))
      Registers.push_back(Register);
  }
  return Registers;
}

llvm::ArrayRef<uint64_t> i386NonstandardArgumentRegisters() {
  static constexpr uint64_t Registers[] = {x86reg::RBX, x86reg::RSI,
                                           x86reg::RDI};
  return Registers;
}

} // namespace med_calling_conv_detail

} // namespace neverd
