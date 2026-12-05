//===- RegistrationStdioStartup.cpp - Reaching PE32 formatter bytes ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Follow the loader entry to the first physical call, including matched
/// returns and writes to the executable's ordinary data.
//===----------------------------------------------------------------------===//

#include "RegistrationStdioStartup.h"

#include "RegistrationABIPrivate.h"
#include "RegistrationCRTFrame.h"
#include "RegistrationFrame.h"
#include "RegistrationMemoryPermissions.h"
#include "RegistrationSEHPrivateCall.h"

#include "neverd/Limits.h"
#include "neverd/decode/InstructionRelocations.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/RegistrationCRTControl.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/LowNoReturn.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/COFFRegistrationEH.h"
#include "neverd/loader/COFF/PEProcessEntry.h"
#include "neverd/loader/COFF/RuntimeProviders.h"
#include "neverd/loader/ReadOnlyBytes.h"
#include "neverd/loader/ReadOnlyBytesScope.h"
#include "neverd/loader/RegistrationScopeGraph.h"
#include "neverd/support/ISAEncoding.h"

#include <deque>
#include <map>
#include <optional>
#include <tuple>
#include <vector>

namespace neverd::registration_state {
namespace {
constexpr unsigned SP = x86reg::RSP / x86reg::GeneralRegStride;
constexpr unsigned AX = x86reg::RAX / x86reg::GeneralRegStride;
constexpr std::array<unsigned, 4> CalleeSaved{3, 5, 6, 7};
struct RunningInitializers {
  std::vector<va_t> Targets;
  size_t Next = 0;
  bool CheckResult = false;
  uint32_t Resume = 0;
  int32_t Top = 0;
  std::array<FrameValue, 4> Saved;
};
struct StartupState {
  FrameState Frame;
  // A present unknown byte shadows the loader just as an exact byte does.
  std::map<uint32_t, std::optional<uint8_t>> Data;
  std::map<int32_t, uint8_t> StackBytes;
  std::vector<uint32_t> Returns;
  FrameValue Chain = FrameValue::previousChain();
  const Import *CRTCell = nullptr;
  std::optional<uint32_t> UnhandledFilter = 0;
  std::optional<RunningInitializers> Table;
  // Set only while following the direct call first reached from the PE entry.
  std::optional<int32_t> PrintStack;
  bool Formatted = false;
  uint32_t PrintReturn = 0;
  uint32_t PrintFormat = 0;
  uint64_t PrintOptions = 0;
  std::optional<int32_t> ParentBP;
  size_t ParentDepth = 0;
};

class StartupWalk {
  const BinaryImage &Image;
  const coff_loader::PE32ProcessEntryData &Entry;
  size_t &Work;
  IndexedPE32CodeBytes Code;
  const StdioInvocation &Invocation;
  const std::optional<va_t> ReturningSlot;
  std::optional<uint32_t> ReturnAddress;
  bool SawReturn = false;
  bool CollectPrefix = false;
  bool FollowingReturns = false;
  std::optional<uint32_t> Wrapper;
  const ExceptionFunction *ParentEH = nullptr;
  va_t PersonalitySlot = InvalidVA;
  std::optional<StartupStdioPrefix> Prefix;
  std::map<va_t, StartupStdioOccurrence> Calls;
  Decoder Dec;
  std::optional<StartupStdioStorage> Result;
  struct Instruction {
    uint16_t Size;
    unsigned Id;
    std::vector<LowOp> Ops;
    std::optional<va_t> ImportSlot;
  };
  std::map<va_t, Instruction> Instructions;
  std::map<std::pair<uint32_t, uint16_t>, std::optional<uint32_t>> Initial;
  std::deque<std::pair<uint32_t, StartupState>> Pending;
  std::deque<std::pair<uint32_t, StartupState>> Returned;
  using Location = std::tuple<uint32_t, std::vector<uint32_t>, int32_t>;
  std::map<Location, StartupState> Incoming;

  bool charge(size_t Amount) {
    return registration_abi::chargeCalleeWork(Work, Amount);
  }

  bool bindParent(va_t Call) {
    const auto *EH = Image.ExceptionMetadata.findFunction(Call);
    if (ParentEH)
      return EH == ParentEH;
    if (!EH || !EH->Registration || EH->Cxx ||
        EH->Personality != ExceptionPersonality::ExceptHandler3 ||
        EH->Encoding != ExceptionEncoding::X86ScopeTableEH3 ||
        EH->Registration->RealignedFrame ||
        EH->Registration->RegistrationOffset != -16 ||
        EH->Registration->TryLevelOffset != -4)
      return false;
    auto Runtime = coff_loader::getCheckedX86SEHRuntimeCode(Image, *EH, Work);
    // The EH3 dispatcher does not read a table row at the outside level.
    // The installed table pointer and the numeric frame level are checked
    // here. A search that follows a row must authenticate its storage.
    if (!Runtime || Runtime->IATVA > UINT32_MAX - 3 ||
        !charge(EH->Registration->Scopes.size()) ||
        !hasValidRegistrationScopeGraph(*EH->Registration, false))
      return false;
    ParentEH = EH;
    PersonalitySlot = Runtime->IATVA;
    return true;
  }

  std::optional<int32_t> parentLevel(const StartupState &State) {
    if (!ParentEH || !State.ParentBP || *State.ParentBP < INT32_MIN + 16 ||
        !charge(5))
      return std::nullopt;
    const auto &Chain = *ParentEH->Registration;
    const auto BP = *State.ParentBP;
    const auto Written = State.Data.lower_bound(uint32_t(PersonalitySlot));
    if ((Written != State.Data.end() && Written->first < PersonalitySlot + 4) ||
        State.Chain != FrameValue::frame(BP + *Chain.RegistrationOffset) ||
        State.Frame.load(BP - 12, 4) !=
            FrameValue::imageAddress(Chain.HandlerVA) ||
        State.Frame.load(BP - 8, 4) !=
            FrameValue::imageAddress(Chain.ScopeTableVA))
      return std::nullopt;
    const auto Level = State.Frame.load(BP + *Chain.TryLevelOffset, 4).Constant;
    if (!Level || !isValidRegistrationScopeLevel(int32_t(*Level),
                                                 Chain.Scopes.size(), false))
      return std::nullopt;
    return int32_t(*Level);
  }

  size_t stateWork(const StartupState &State) const {
    return State.Frame.cellCount() + State.Frame.OtherRegisterBytes.size() +
           State.Data.size() + State.StackBytes.size() + State.Returns.size() +
           10;
  }

  // A loop or a second machine-dependent predecessor can revisit the same
  // active stack. Only facts common to every arrival reach its successors.
  std::optional<bool> enter(uint32_t PC, StartupState &State) {
    if (State.Table || State.PrintStack)
      return true;
    auto Top = State.Frame.Registers[SP].Offset;
    if (!Top || !charge(stateWork(State)))
      return std::nullopt;
    auto [It, New] = Incoming.try_emplace({PC, State.Returns, *Top}, State);
    if (New)
      return true;
    auto &Joined = It->second;
    if (State.ParentBP != Joined.ParentBP ||
        State.ParentDepth != Joined.ParentDepth)
      return std::nullopt;
    if (!charge(stateWork(Joined)))
      return std::nullopt;
    bool Changed = Joined.Frame.merge(State.Frame);
    for (auto &[At, V] : Joined.Data) {
      const auto Other = State.Data.find(At);
      const auto Byte = Other == State.Data.end()
                            ? std::optional<uint8_t>(initial(At, 1))
                            : Other->second;
      if (V && V != Byte) {
        V.reset();
        Changed = true;
      }
    }
    for (const auto &[At, V] : State.Data)
      if (!Joined.Data.contains(At)) {
        const auto InitialByte = std::optional<uint8_t>(initial(At, 1));
        Joined.Data.emplace(At, V == InitialByte ? V : std::nullopt);
        Changed = true;
      }
    Changed |= std::erase_if(Joined.StackBytes, [&](const auto &Cell) {
                 auto Other = State.StackBytes.find(Cell.first);
                 return Other == State.StackBytes.end() ||
                        Other->second != Cell.second;
               }) != 0;
    const auto Chain = join(Joined.Chain, State.Chain);
    Changed |= Chain != Joined.Chain;
    Joined.Chain = Chain;
    if (Joined.CRTCell && Joined.CRTCell != State.CRTCell) {
      Changed = true;
      Joined.CRTCell = nullptr;
    }
    if (Joined.UnhandledFilter &&
        Joined.UnhandledFilter != State.UnhandledFilter) {
      Changed = true;
      Joined.UnhandledFilter.reset();
    }
    if (Changed)
      State = Joined;
    return Changed;
  }

  const Instruction *instruction(uint32_t PC) {
    if (!charge(1))
      return nullptr;
    if (const auto It = Instructions.find(PC); It != Instructions.end())
      return &It->second;
    const auto *Seg = Image.getSegmentFor(PC);
    if (!Seg || !Seg->isExecutable() || PC - Seg->VA >= Seg->Data.size() ||
        !charge(Image.Segments.size() + Image.Sections.size() + 1))
      return nullptr;
    const auto Span = llvm::ArrayRef(Seg->Data).drop_front(PC - Seg->VA);
    DecodedInsn Insn;
    if (!Dec.decodeOne(Span.data(),
                       std::min(Span.size(), x86::kMaxInstructionLen), PC,
                       Insn) ||
        !Insn.Raw || !Insn.Raw->detail || !Insn.Size ||
        PC > UINT32_MAX - Insn.Size)
      return nullptr;
    const auto Relocs = instructionRelocations(Image, Insn);
    std::vector<va_t> Fields;
    for (const auto &Operand : Relocs.Addresses) {
      if (Operand.Width != 4 || Operand.PCRelativeFromInstructionEnd ||
          !isExactAddressProvenance(Operand.Provenance))
        return nullptr;
      Fields.push_back(Operand.FieldVA);
    }
    if (!Code.read(PC, Insn.Size, Fields, true))
      return nullptr;
    Instruction Next{Insn.Size, Insn.Id, {}};
    try {
      Dec.liftToLow(Insn, Next.Ops, Relocs.Addresses, Relocs.Scalars);
    } catch (const UnliftedInstruction &) {
      return nullptr;
    }
    if (Next.Ops.empty() || !charge(Next.Ops.size()))
      return nullptr;
    const auto &Op = Next.Ops.back();
    if (Op.Opcode == NdOp::INDIR_CALL ||
        (Op.Opcode == NdOp::CALL && Op.NumInputs == 1 &&
         Op.Inputs[0].isConst() && Image.findImportStubAt(Op.Inputs[0].Offset)))
      Next.ImportSlot = checkedCRTCallSlot(Image, Op, Work, true);
    return &Instructions.emplace(PC, std::move(Next)).first->second;
  }

  std::optional<uint32_t> initial(uint32_t VA, uint16_t Width) {
    auto [It, New] = Initial.try_emplace({VA, Width});
    if (New)
      if (const auto Bytes = Entry.read(VA, Width, Work,
                                        limits::kMaxRegistrationEHStateWork)) {
        uint32_t Bits = 0;
        for (unsigned I = 0; I < Width; ++I)
          Bits |= uint32_t((*Bytes)[I]) << (8 * I);
        It->second = Bits;
      }
    return It->second;
  }

  std::optional<uint32_t> data(const StartupState &State, uint32_t At,
                               uint16_t Width) {
    if (!Width || Width > 4 || At > UINT32_MAX - (Width - 1) || !charge(Width))
      return std::nullopt;
    const auto It = State.Data.lower_bound(At);
    if (It == State.Data.end() || uint64_t(It->first) >= uint64_t(At) + Width)
      return initial(At, Width);
    uint32_t Bits = 0;
    for (unsigned I = 0; I < Width; ++I) {
      const auto Byte = State.Data.find(At + I);
      const auto V = Byte == State.Data.end()
                         ? initial(At + I, 1)
                         : std::optional<uint32_t>(Byte->second);
      if (!V)
        return std::nullopt;
      Bits |= *V << (8 * I);
    }
    return Bits;
  }

  std::optional<StartupStdioStorage>
  observe(const StartupState &State, const StdioInvocation &Invocation) {
    const auto &Top = State.Frame.Registers[SP];
    if (!Top.Offset ||
        State.Frame.load(*Top.Offset, 4) !=
            FrameValue::imageAddress(Invocation.Format) ||
        Invocation.Forwarding.Options > UINT32_MAX - 7)
      return std::nullopt;
    const auto Low = data(State, Invocation.Forwarding.Options, 4);
    const auto High = data(State, Invocation.Forwarding.Options + 4, 4);
    if (!Low || !High)
      return std::nullopt;
    StartupStdioStorage Current{uint64_t(*Low) | (uint64_t(*High) << 32), {}};
    for (uint64_t I = 0; I < limits::kMaxStringScanLen; ++I) {
      if (I > UINT32_MAX - Invocation.Format)
        return std::nullopt;
      const auto Byte = data(State, Invocation.Format + uint32_t(I), 1);
      if (!Byte)
        return std::nullopt;
      if (!*Byte)
        return Current;
      Current.Format.push_back(char(*Byte));
    }
    return std::nullopt;
  }

  bool memory(StartupState &State, FrameTransfer &Transfer, const LowOp &Op,
              FrameValue &Value, bool CRTAddress) {
    const auto Mem = lowMemoryOperands(Op);
    if (!Mem.Address || !Mem.Complete || !Mem.AccessSize || Mem.AccessSize > 4)
      return false;
    const auto Width = Mem.AccessSize;
    const auto Address = Transfer.read(*Mem.Address);
    const auto Stored =
        Mem.StoredValue ? Transfer.read(*Mem.StoredValue) : FrameValue{};
    if (CRTAddress && State.CRTCell && Width == 4 &&
        Op.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
      if (Mem.StoredValue)
        return State.CRTCell->Name == "__p__commode" &&
               Stored.Constant.has_value();
      Value = {};
      return true;
    }
    if (Op.MemoryAddressSpace == NdMemoryAddressSpace::X86FS &&
        Address ==
            FrameValue::constant(RegistrationSEHThreadAccess::SelfOffset) &&
        Width == 4 && !Mem.StoredValue)
      return Value.ThreadAddress.has_value();
    if (Op.MemoryAddressSpace == NdMemoryAddressSpace::Default &&
        !Mem.StoredValue && Width == 4 && Address.ThreadAddress &&
        Address.ThreadAddress->Offset ==
            RegistrationSEHThreadAccess::StackBaseOffset)
      return true;
    if (Op.MemoryAddressSpace == NdMemoryAddressSpace::X86FS &&
        Address == FrameValue::constant(0) && Width == 4) {
      if (Mem.StoredValue)
        State.Chain = Stored;
      else
        Value = State.Chain;
      return true;
    }
    if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return false;
    if (Address.Offset && Address == FrameValue::frame(*Address.Offset)) {
      const auto &Top = State.Frame.Registers[SP];
      const int32_t At = *Address.Offset;
      const int32_t End = State.Table ? State.Table->Top : 4;
      if (!Top.Offset || At < *Top.Offset || int64_t(At) + Width > End ||
          At < -limits::kMaxFrameSize)
        return false;
      if (Mem.StoredValue) {
        State.Frame.store(At, Width, Stored);
        for (unsigned I = 0; I < Width; ++I)
          if (Stored.Constant)
            State.StackBytes[At + int32_t(I)] = *Stored.Constant >> (I * 8);
          else
            State.StackBytes.erase(At + int32_t(I));
      } else {
        Value = State.Frame.load(At, Width);
        uint32_t Bits = 0;
        for (unsigned I = 0; I < Width; ++I) {
          const auto It = State.StackBytes.find(At + int32_t(I));
          if (It == State.StackBytes.end())
            return true;
          Bits |= uint32_t(It->second) << (I * 8);
        }
        Value = FrameValue::constant(Bits);
      }
      return true;
    }
    if (!Address.ImageAddress ||
        Address != FrameValue::imageAddress(*Address.ImageAddress))
      return false;
    const uint32_t At = *Address.ImageAddress;
    if (Mem.StoredValue) {
      if (State.PrintStack || !isMappedWritablePE32DataRange(Image, At, Width))
        return false;
      for (unsigned I = 0; I < Width; ++I)
        State.Data[At + I] =
            Stored.Constant
                ? std::optional<uint8_t>(*Stored.Constant >> (8 * I))
                : std::nullopt;
    } else if (const auto Bits = data(State, At, Width))
      Value = FrameValue::constant(*Bits);
    else if (isMappedWritablePE32DataRange(Image, At, Width))
      Value = {};
    else
      return false;
    return true;
  }

  void clobber(StartupState &State) const {
    State.CRTCell = nullptr;
    State.Frame.Registers[AX] = {};
    State.Frame.Registers[x86reg::RCX / x86reg::GeneralRegStride] = {};
    State.Frame.Registers[x86reg::RDX / x86reg::GeneralRegStride] = {};
    State.Frame.OtherRegisterBytes.clear();
  }

  bool nextInitializer(StartupState &State, uint32_t &PC, bool Returned) {
    auto &Table = *State.Table;
    if (Returned) {
      const auto AXBefore = State.Frame.Registers[AX];
      for (unsigned I = 0; I < CalleeSaved.size(); ++I) {
        FrameValue Token;
        Token.SavedRegister = CalleeSaved[I] + 1;
        Token.MayBeFrame = true;
        if (State.Frame.Registers[CalleeSaved[I]] != Token)
          return false;
        State.Frame.Registers[CalleeSaved[I]] = Table.Saved[I];
      }
      clobber(State);
      if (Table.CheckResult) {
        if (!AXBefore.Constant)
          return false;
        if (*AXBefore.Constant != 0)
          Table.Next = Table.Targets.size();
        State.Frame.Registers[AX] = AXBefore;
      }
    }
    if (Table.Next == Table.Targets.size()) {
      PC = Table.Resume;
      State.Table.reset();
      return true;
    }
    clobber(State);
    for (unsigned I = 0; I < CalleeSaved.size(); ++I) {
      FrameValue Token;
      Token.SavedRegister = CalleeSaved[I] + 1;
      Token.MayBeFrame = true;
      State.Frame.Registers[CalleeSaved[I]] = Token;
    }
    State.Frame.Registers[SP] = FrameValue::frame(Table.Top - 4);
    FrameValue CallbackPC;
    CallbackPC.ReturnPC = true;
    State.Frame.store(Table.Top - 4, 4, CallbackPC);
    for (int I = 1; I <= 4; ++I)
      State.StackBytes.erase(Table.Top - I);
    State.Returns.push_back(0);
    PC = uint32_t(Table.Targets[Table.Next++]);
    return true;
  }

  bool external(StartupState &State, va_t Slot, uint32_t &PC) {
    const auto *Import = Image.findImportAt(Slot);
    const auto Top = State.Frame.Registers[SP].Offset;
    const auto Touch = State.Data.lower_bound(uint32_t(Slot));
    if (!Top || Slot > UINT32_MAX - 3 || !Import || Import->IsDelayImport ||
        (Touch != State.Data.end() && Touch->first < Slot + 4) ||
        !isFileBackedPEImportSlot(Image, Slot))
      return false;
    const auto Pop =
        registration_abi::checkedRegistrationImportStackPop(Image, Slot);
    if (!Pop || int64_t(*Top) + *Pop > 0)
      return false;
    const auto Arg = [&](unsigned I) {
      return State.Frame.load(*Top + int32_t(I * 4), 4);
    };
    clobber(State);
    const auto &Name = Import->Name;
    const bool Runtime = coff_loader::isUCRTRuntimeProvider(Import->Module);
    if (State.PrintStack) {
      const auto &Packet = Invocation.Forwarding;
      if (!coff_loader::isUCRTStdioProvider(Import->Module) || *Pop ||
          State.Formatted || Packet.Stream.Index != 1)
        return false;
      if (Name == "__acrt_iob_func" && Slot == Packet.Stream.GetterSlot &&
          Arg(0) == FrameValue::constant(Packet.Stream.Index)) {
        State.Frame.Registers[AX] = FrameValue::standardStream(Packet.Stream);
        return true;
      }
      if (Name != "__stdio_common_vfprintf" || Slot != Packet.FormatterSlot ||
          Arg(0) != FrameValue::constant(uint32_t(State.PrintOptions)) ||
          Arg(1) != FrameValue::constant(uint32_t(State.PrintOptions >> 32)) ||
          Arg(2) != FrameValue::standardStream(Packet.Stream) ||
          Arg(3) != FrameValue::imageAddress(State.PrintFormat) ||
          Arg(4) != FrameValue::constant(0) ||
          Arg(5) != FrameValue::frame(*State.PrintStack + 4))
        return false;
      // A formatter fault can enter the installed SEH frame before either
      // wrapper returns. An active local filter can change application memory
      // and resume the formatter. Such a return needs that filter's effects.
      if (parentLevel(State) != registrationOutsideTryLevel(false))
        return false;
      // Narrow ASCII literals have no conversions, destination arguments or
      // locale-dependent multibyte sequences. The startup prefix admits only
      // calls with known CRT ownership. In particular it cannot install a FILE
      // buffer or alter stdout translation or the invalid-parameter handler.
      // The six published UCRT printf option bits govern rendering of
      // conversions or string buffers; none affects a plain stream literal.
      State.Formatted = true;
      return true;
    }
    if (FollowingReturns)
      return false;
    if (Runtime && (Name == "_initterm" || Name == "_initterm_e")) {
      const auto Begin = Arg(0), End = Arg(1);
      if (State.Table || *Pop || *Top < -limits::kMaxFrameSize + 4 ||
          !Begin.ImageAddress || !End.ImageAddress)
        return false;
      auto Targets = readCRTInitializerTargets(Image, *Begin.ImageAddress,
                                               *End.ImageAddress, Work);
      if (!Targets)
        return false;
      RunningInitializers Table{
          std::move(*Targets), 0, Name == "_initterm_e", PC, *Top, {}};
      for (unsigned I = 0; I < CalleeSaved.size(); ++I)
        Table.Saved[I] = State.Frame.Registers[CalleeSaved[I]];
      if (Table.CheckResult)
        State.Frame.Registers[AX] = FrameValue::constant(0);
      State.Table = std::move(Table);
      return nextInitializer(State, PC, false);
    }
    if (const auto Kind = kernelStartupCall(*Import)) {
      if (*Kind == KernelStartupCall::Clock) {
        const auto P = Arg(0);
        if (!P.Offset || P != FrameValue::frame(*P.Offset) ||
            *P.Offset < *Top + 4 || int64_t(*P.Offset) + 8 > 0)
          return false;
        State.Frame.store(*P.Offset, 8, {});
        for (unsigned I = 0; I < 8; ++I)
          State.StackBytes.erase(*P.Offset + int32_t(I));
      } else if (*Kind == KernelStartupCall::ProcessorFeature) {
        if (!Arg(0).Constant)
          return false;
      } else if (*Kind == KernelStartupCall::SetExceptionFilter) {
        const auto Filter = Arg(0);
        if (Filter != FrameValue::constant(0) &&
            (!Filter.ImageAddress ||
             !Image.isCodeAddress(*Filter.ImageAddress)))
          return false;
        State.UnhandledFilter = Filter.ImageAddress.value_or(0);
      } else if (*Kind == KernelStartupCall::InitializeSList) {
        const auto P = Arg(0);
        if (!P.ImageAddress || *P.ImageAddress % 8 ||
            !isMappedWritablePE32DataRange(Image, *P.ImageAddress, 8))
          return false;
        for (unsigned I = 0; I < 8; ++I)
          State.Data[*P.ImageAddress + I] = std::nullopt;
      }
    } else if (coff_loader::isUCRTStdioProvider(Import->Module) &&
               Import->Name == "__p__commode") {
      State.CRTCell = Import;
    } else if (coff_loader::isUCRTRuntimeProvider(Import->Module) &&
               (Import->Name == "__p___argv" || Import->Name == "__p___argc")) {
      State.CRTCell = Import;
    } else if (Name == "memset" &&
               coff_loader::isX86MemoryCleanupProvider(Import->Module)) {
      const auto Dest = Arg(0), Byte = Arg(1), Count = Arg(2);
      if (!Dest.Offset || Dest != FrameValue::frame(*Dest.Offset) ||
          !Byte.Constant || !Count.Constant || *Count.Constant > UINT16_MAX ||
          *Dest.Offset < *Top + 12 ||
          int64_t(*Dest.Offset) + *Count.Constant >
              (State.Table ? State.Table->Top : 0) ||
          !charge(*Count.Constant))
        return false;
      if (*Count.Constant)
        State.Frame.store(*Dest.Offset, uint16_t(*Count.Constant), {});
      for (uint32_t I = 0; I < *Count.Constant; ++I)
        State.StackBytes[*Dest.Offset + int32_t(I)] = uint8_t(*Byte.Constant);
      State.Frame.Registers[AX] = Dest;
    } else if (llvm::StringRef(Import->Module)
                   .equals_insensitive("kernel32.dll") &&
               Name == "UnhandledExceptionFilter") {
      const auto P = Arg(0);
      if (State.UnhandledFilter != 0 || !P.Offset || *P.Offset < *Top + 4 ||
          int64_t(*P.Offset) + 8 > 0 ||
          !State.Frame.load(*P.Offset, 4).Offset ||
          !State.Frame.load(*P.Offset + 4, 4).Offset)
        return false;
    } else {
      const auto A = Arg(0).Constant;
      const bool PrivateCRT =
          (llvm::StringRef(Import->Module).equals_insensitive("kernel32.dll") &&
           Name == "IsDebuggerPresent") ||
          (Runtime && ((Name == "_set_app_type" && A && *A <= 2) ||
                       (Name == "_configure_narrow_argv" && A == 1) ||
                       Name == "_initialize_narrow_environment" ||
                       Name == "_get_initial_narrow_environment" ||
                       (Name == "_crt_atexit" && Arg(0).ImageAddress &&
                        Image.isCodeAddress(*Arg(0).ImageAddress)))) ||
          (coff_loader::isUCRTStdioProvider(Import->Module) &&
           Name == "_set_fmode" && A == 0x4000) ||
          (coff_loader::isUCRTLocaleProvider(Import->Module) &&
           Name == "_configthreadlocale" && A == 0) ||
          (coff_loader::isUCRTHeapProvider(Import->Module) &&
           Name == "_set_new_mode" && A == 0) ||
          (isCheckedControlFPSlot(Image, Slot) && A == 0 && Arg(1).Constant &&
           Arg(2).Constant &&
           registration_crt::isX86ControlFPPrecisionSetting(*Arg(1).Constant,
                                                            *Arg(2).Constant));
      if (!PrivateCRT)
        return false;
    }
    State.Frame.Registers[SP] = FrameValue::frame(*Top + int32_t(*Pop));
    return true;
  }

  bool atomic(StartupState &State, FrameTransfer &Transfer, const LowOp &Op) {
    const bool Compare = Op.Opcode == NdOp::ATOMIC_CMPXCHG;
    if ((!Compare && Op.Opcode != NdOp::ATOMIC_XCHG) ||
        Op.MemoryAddressSpace != NdMemoryAddressSpace::Default ||
        Op.MemoryOrdering != NdMemoryOrdering::SequentiallyConsistent ||
        Op.Output.Size != 4 || Op.NumInputs != (Compare ? 3 : 2))
      return false;
    const auto P = Transfer.read(Op.Inputs[0]);
    if (!P.ImageAddress || P != FrameValue::imageAddress(*P.ImageAddress) ||
        *P.ImageAddress % 4 ||
        !isMappedWritablePE32DataRange(Image, *P.ImageAddress, 4))
      return false;
    const auto Old = data(State, *P.ImageAddress, 4);
    auto Value = Transfer.read(Op.Inputs[Compare ? 2 : 1]).Constant;
    if (Compare) {
      const auto Expected = Transfer.read(Op.Inputs[1]).Constant;
      if (Old && Expected && *Old != *Expected)
        Value = Old;
      else if ((!Old || !Expected) && Old != Value)
        Value.reset();
    }
    for (unsigned I = 0; I < 4; ++I)
      State.Data[*P.ImageAddress + I] =
          Value ? std::optional<uint8_t>(*Value >> (8 * I)) : std::nullopt;
    Transfer.write(Op, Old ? FrameValue::constant(*Old) : FrameValue{});
    return true;
  }

  bool walk(uint32_t PC, StartupState &State, uint32_t Stop) {
    for (;;) {
      const auto Visit = enter(PC, State);
      if (!Visit || !*Visit)
        return Visit.has_value();
      const auto *Insn = instruction(PC);
      if (!Insn)
        return false;
      const uint32_t Next = PC + Insn->Size;
      const auto EntrySP = State.Frame.Registers[SP].Offset;
      const auto BP =
          State.Frame.Registers[x86reg::RBP / x86reg::GeneralRegStride].Offset;
      const auto &Last = Insn->Ops.back();
      const bool InParent = State.ParentBP && BP == State.ParentBP &&
                            State.ParentDepth == State.Returns.size();
      const bool Direct =
          Insn->Id == X86_INS_CALL && Last.Opcode == NdOp::CALL &&
          Last.NumInputs == 1 && Last.Inputs[0].isConst() &&
          Last.Inputs[0].Offset <= UINT32_MAX && !Insn->ImportSlot;
      if (PC == Stop || (FollowingReturns && InParent && Direct &&
                         Wrapper == Last.Inputs[0].Offset)) {
        if (State.PrintStack || !Direct || !EntrySP ||
            *EntrySP > INT32_MAX - 16)
          return false;
        StdioInvocation Args = Invocation;
        if (FollowingReturns) {
          if (PC == Stop || !BP)
            return false;
          const auto Format = State.Frame.load(*EntrySP, 4);
          const auto Cursor = int64_t(*EntrySP) + 4 - *BP;
          if (!Format.ImageAddress || Cursor < INT32_MIN || Cursor > INT32_MAX)
            return false;
          Args.Format = *Format.ImageAddress;
          Args.VariadicArguments = int32_t(Cursor);
        }
        auto Storage = observe(State, Args);
        if (!Storage)
          return false;
        if (!FollowingReturns) {
          if (Result && *Result != *Storage)
            return false;
          Result = *Storage;
        }
        if (!ReturningSlot)
          return true;
        constexpr uint64_t KnownPrintfOptions = 0x3f;
        if (!BP || int64_t(*EntrySP) + 4 - *BP != Args.VariadicArguments ||
            (Storage->Options & ~KnownPrintfOptions) ||
            llvm::any_of(Storage->Format,
                         [](unsigned char C) { return C == '%' || C >= 0x80; }))
          return false;
        if (CollectPrefix) {
          const StartupStdioOccurrence Occurrence{Args, Next};
          auto [Seen, New] = Calls.emplace(PC, Occurrence);
          if (!New && Seen->second != Occurrence)
            return false;
        }
        if (!FollowingReturns) {
          if (!bindParent(PC))
            return false;
          Wrapper = uint32_t(Last.Inputs[0].Offset);
          State.ParentBP = BP;
          State.ParentDepth = State.Returns.size();
          ReturnAddress = Next;
        }
        State.PrintStack = EntrySP;
        State.PrintFormat = Args.Format;
        State.PrintOptions = Storage->Options;
        State.PrintReturn = Next;
        State.Formatted = false;
      } else if (FollowingReturns && InParent && !State.PrintStack &&
                 Insn->ImportSlot && Insn->ImportSlot == ReturningSlot) {
        if (!EntrySP || *EntrySP > INT32_MAX - 16 ||
            !registration_abi::isCheckedRegistrationRaiseSlot(Image,
                                                              *ReturningSlot))
          return false;
        const auto Written = State.Data.lower_bound(uint32_t(*ReturningSlot));
        if (Written != State.Data.end() && Written->first < *ReturningSlot + 4)
          return false;
        const auto Status = State.Frame.load(*EntrySP, 4);
        if (!Status.Constant || (Prefix && (Prefix->Raise != PC ||
                                            Prefix->Code != *Status.Constant)))
          return false;
        for (int I = 1; I <= 3; ++I)
          if (State.Frame.load(*EntrySP + I * 4, 4) != FrameValue::constant(0))
            return false;
        const auto Level = parentLevel(State);
        if (Prefix && Prefix->RaiseLevel != Level)
          return false;
        Prefix =
            StartupStdioPrefix{PC, *ReturningSlot, *Status.Constant, {}, Level};
        return true;
      }
      PC = Next;
      FrameTransfer Transfer(State.Frame, 0);
      std::set<std::pair<uint64_t, uint16_t>> CRTTemps;
      const auto IsCRT = [&](const NdVar &V) {
        return State.CRTCell &&
               (V == NdVar::reg(x86reg::RAX, 4) ||
                (V.isTemp() && CRTTemps.contains({V.Offset, V.Size})));
      };
      for (const auto &Op : Insn->Ops) {
        if (!charge(State.Frame.cellCount() + 1))
          return false;
        const auto BeforeSP = State.Frame.Registers[SP].Offset;
        if (!BeforeSP)
          return false;
        if (Insn->ImportSlot &&
            (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)) {
          if (State.PrintStack &&
              *Insn->ImportSlot == Invocation.Forwarding.FormatterSlot &&
              Op.Addr != Invocation.Forwarding.Call)
            return false;
          if (!external(State, *Insn->ImportSlot, PC))
            return false;
        } else if (Op.Opcode == NdOp::CALL && Op.NumInputs == 1 &&
                   Op.Inputs[0].isConst() &&
                   Op.Inputs[0].Offset <= UINT32_MAX &&
                   Insn->Id == X86_INS_CALL) {
          if (State.Returns.size() >=
                  limits::ir::kMaxReturningStackProofDepth ||
              *BeforeSP < -limits::kMaxFrameSize + 4)
            return false;
          State.Returns.push_back(Next);
          State.Frame.Registers[SP] = FrameValue::frame(*BeforeSP - 4);
          State.Frame.store(*BeforeSP - 4, 4, FrameValue::imageAddress(Next));
          for (int I = 1; I <= 4; ++I)
            State.StackBytes.erase(*BeforeSP - I);
          PC = uint32_t(Op.Inputs[0].Offset);
        } else if (Op.Opcode == NdOp::RETURN) {
          const auto Pop =
              registration_abi::checkedNearReturnStackPop(Image, Op.Addr);
          if (!Pop || int64_t(*BeforeSP) + 4 + *Pop > INT32_MAX)
            return false;
          const auto Saved = State.Frame.load(*BeforeSP, 4);
          if (State.Returns.empty())
            return Saved.ReturnPC && *BeforeSP == 0;
          PC = State.Returns.back();
          if (!PC && State.Table && Saved.ReturnPC &&
              *BeforeSP == State.Table->Top - 4 && !*Pop) {
            State.Returns.pop_back();
            State.Frame.Registers[SP] = FrameValue::frame(*BeforeSP + 4);
            if (!nextInitializer(State, PC, true))
              return false;
            continue;
          }
          if (Saved != FrameValue::imageAddress(PC))
            return false;
          State.Returns.pop_back();
          State.Frame.Registers[SP] =
              FrameValue::frame(*BeforeSP + 4 + int32_t(*Pop));
          if (State.PrintStack && PC == State.PrintReturn) {
            const auto Written =
                State.Data.lower_bound(uint32_t(*ReturningSlot));
            if (!State.Formatted ||
                State.Frame.Registers[SP].Offset != State.PrintStack ||
                State.Returns.size() != State.ParentDepth ||
                State.Frame.Registers[x86reg::RBP / x86reg::GeneralRegStride]
                        .Offset != State.ParentBP ||
                (Written != State.Data.end() &&
                 Written->first < *ReturningSlot + 4))
              return false;
            State.PrintStack.reset();
            if (!FollowingReturns) {
              SawReturn = true;
              if (CollectPrefix) {
                if (!charge(stateWork(State)))
                  return false;
                const int32_t Top = *State.Frame.Registers[SP].Offset;
                discardFrameCellsBelow(State.Frame.Cells, Top);
                State.StackBytes.erase(State.StackBytes.begin(),
                                       State.StackBytes.lower_bound(Top));
                Returned.emplace_back(PC, State);
              }
              return true;
            }
          } else if (FollowingReturns && !State.PrintStack &&
                     State.Returns.size() < State.ParentDepth) {
            return false;
          }
        } else if (Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR) {
          if (!Op.NumInputs || !Op.Inputs[0].isConst() ||
              Op.Inputs[0].Offset > UINT32_MAX)
            return false;
          const auto Target = uint32_t(Op.Inputs[0].Offset);
          if (Op.Opcode == NdOp::BRANCH)
            PC = Target;
          else {
            if (Op.NumInputs != 2)
              return false;
            const auto Condition = Transfer.read(Op.Inputs[1]);
            if (Condition.Constant)
              PC = *Condition.Constant ? Target : Next;
            else if (charge(State.Data.size() + State.StackBytes.size() +
                            State.Frame.cellCount() + State.Returns.size() +
                            10))
              Pending.emplace_back(Target, State);
            else
              return false;
          }
        } else {
          if (isArchitecturalNoReturn(Op) || Insn->Id == X86_INS_INT3)
            return true;
          if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
              Op.Inputs[0].isConst() &&
              ((Insn->Id == X86_INS_CPUID &&
                Op.Inputs[0].Offset == uint64_t(Intrinsic::Cpuid)) ||
               (Insn->Id == X86_INS_XGETBV &&
                Op.Inputs[0].Offset == uint64_t(Intrinsic::Xgetbv)) ||
               (Insn->Id == X86_INS_FNCLEX &&
                Op.Inputs[0].Offset == uint64_t(Intrinsic::X87Fnclex)) ||
               (Insn->Id == X86_INS_WAIT &&
                Op.Inputs[0].Offset == uint64_t(Intrinsic::X87Wait)) ||
               (Insn->Id == X86_INS_MOV &&
                Op.Inputs[0].Offset == uint64_t(Intrinsic::ReadSegment)) ||
               (Insn->Id == X86_INS_PUSHFD &&
                Op.Inputs[0].Offset == uint64_t(Intrinsic::Pushf)))) {
            // On their ordinary continuation these instructions change
            // processor state only. The native lifter owns the result lanes.
            Transfer.write(Op, {});
            continue;
          }
          if (Op.Opcode == NdOp::ATOMIC_CMPXCHG ||
              Op.Opcode == NdOp::ATOMIC_XCHG) {
            if (State.PrintStack || !atomic(State, Transfer, Op))
              return false;
            continue;
          }
          FrameValue Value = Transfer.evaluate(Op, false);
          if (Op.MemoryOrdering != NdMemoryOrdering::None)
            return false;
          if (Op.Opcode == NdOp::LOAD || Op.Opcode == NdOp::STORE) {
            const auto M = lowMemoryOperands(Op);
            if (!memory(State, Transfer, Op, Value,
                        M.Address && IsCRT(*M.Address)))
              return false;
          } else if (!registration_abi::hasClosedRegistrationIntegerEffect(Op))
            return false;
          Transfer.write(Op, Value);
          if (Op.Output.isTemp()) {
            const bool Carry =
                Op.NumInputs == 1 && IsCRT(Op.Inputs[0]) &&
                ((Op.Opcode == NdOp::COPY &&
                  Op.Output.Size == Op.Inputs[0].Size) ||
                 (Op.Opcode == NdOp::INT_ZEXT && Op.Inputs[0].Size == 4 &&
                  Op.Output.Size == 8));
            std::erase_if(CRTTemps, [&](const auto &T) {
              return T.first == Op.Output.Offset;
            });
            if (Carry)
              CRTTemps.emplace(Op.Output.Offset, Op.Output.Size);
          }
          if (Op.Output.isReg() && Op.Output.Offset < x86reg::GeneralRegStride)
            State.CRTCell = nullptr;
        }
      }
      const auto NewSP = State.Frame.Registers[SP].Offset;
      if (EntrySP && NewSP && *EntrySP < *NewSP) {
        discardFrameCellsBelow(State.Frame.Cells, *NewSP);
        State.StackBytes.erase(State.StackBytes.begin(),
                               State.StackBytes.lower_bound(*NewSP));
      }
    }
  }

public:
  StartupWalk(const BinaryImage &Image,
              const coff_loader::PE32ProcessEntryData &Entry,
              const StdioInvocation &Invocation,
              std::optional<va_t> ReturningSlot, size_t &Work)
      : Image(Image), Entry(Entry), Work(Work),
        Code(Image, Work, limits::kMaxRegistrationEHStateWork),
        Invocation(Invocation), ReturningSlot(ReturningSlot) {}

  std::optional<StartupStdioStorage> run(uint32_t Stop, bool Collect = false) {
    CollectPrefix = Collect;
    if (!Dec.init(Image))
      return std::nullopt;
    Dec.setStrict(true);
    StartupState State;
    State.Frame.Registers[SP] = FrameValue::frame(0);
    FrameValue Return;
    Return.ReturnPC = true;
    State.Frame.store(0, 4, Return);
    Pending.emplace_back(uint32_t(Image.Entry), std::move(State));
    while (!Pending.empty()) {
      auto [PC, Current] = std::move(Pending.back());
      Pending.pop_back();
      if (!walk(PC, Current, Stop))
        return std::nullopt;
    }
    return ReturningSlot && !SawReturn ? std::nullopt : Result;
  }
  std::optional<StartupStdioPrefix> followToRaise(uint32_t Stop) {
    if (!SawReturn || Returned.empty())
      return std::nullopt;
    FollowingReturns = true;
    Incoming.clear();
    Pending.swap(Returned);
    while (!Pending.empty()) {
      auto [PC, Current] = std::move(Pending.back());
      Pending.pop_back();
      if (!walk(PC, Current, Stop))
        return std::nullopt;
    }
    if (Prefix)
      Prefix->Calls = std::move(Calls);
    return std::move(Prefix);
  }
  std::optional<uint32_t> returnAddress() const { return ReturnAddress; }
};
} // namespace

std::optional<StartupStdioStorage>
readStdioStorageAtFirstVisit(const BinaryImage &Image, va_t Call,
                             const StdioInvocation &Invocation, size_t &Work) {
  if (Call > UINT32_MAX)
    return std::nullopt;
  auto Entry = coff_loader::PE32ProcessEntryData::open(
      Image, Work, limits::kMaxRegistrationEHStateWork);
  if (!Entry)
    return std::nullopt;
  return StartupWalk(Image, *Entry, Invocation, std::nullopt, Work)
      .run(uint32_t(Call));
}

std::optional<StartupStdioReturn>
checkFirstStdioReturn(const BinaryImage &Image, va_t Call,
                      const StdioInvocation &Invocation, va_t Slot,
                      size_t &Work, std::optional<StartupStdioPrefix> *Prefix) {
  if (Prefix)
    Prefix->reset();
  if (Call > UINT32_MAX || Slot > UINT32_MAX - 3 ||
      !isFileBackedPEImportSlot(Image, Slot))
    return std::nullopt;
  auto Entry = coff_loader::PE32ProcessEntryData::open(
      Image, Work, limits::kMaxRegistrationEHStateWork);
  if (!Entry)
    return std::nullopt;
  StartupWalk Walk(Image, *Entry, Invocation, Slot, Work);
  auto Data = Walk.run(uint32_t(Call), Prefix != nullptr);
  if (!Data || !Walk.returnAddress())
    return std::nullopt;
  if (Prefix)
    *Prefix = Walk.followToRaise(uint32_t(Call));
  return StartupStdioReturn{*Walk.returnAddress(), Slot, std::move(*Data)};
}
} // namespace neverd::registration_state
