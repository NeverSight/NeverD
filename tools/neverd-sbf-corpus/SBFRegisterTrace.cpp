//===- SBFRegisterTrace.cpp - LiteSVM execution witnesses ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "SBFRegisterTrace.h"

#include "neverd/sbf/SBFIR.h"
#include "neverd/sbf/runtime/SBFSemantics.h"
#include "neverd/sbf/runtime/SBFSyscalls.h"
#include "neverd/sbf/solana/SBFPubkey.h"
#include "neverd/support/FilePath.h"
#include "neverd/support/SHA256.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <fstream>
#include <map>
#include <vector>

namespace neverd::sbf {
namespace {

// The producer writes r0..r10 and the instruction slot as native u64 words.
constexpr size_t RegisterRowBytes = kVMRegisterCount * sizeof(uint64_t);

llvm::Expected<std::string> readPart(const std::filesystem::path &Path,
                                     uint64_t &Remaining) {
  std::ifstream In(Path, std::ios::binary | std::ios::ate);
  const auto End = In.tellg();
  if (End < 0)
    return llvm::createStringError("cannot read trace file %s",
                                   pathToUTF8(Path).c_str());
  const auto Size = static_cast<uint64_t>(End);
  if (Size > Remaining || Size > std::string().max_size())
    return llvm::createStringError("trace exceeds the input byte budget");
  std::string Bytes(static_cast<size_t>(Size), '\0');
  In.seekg(0);
  if (!In.read(Bytes.data(), static_cast<std::streamsize>(Size)) ||
      In.peek() != std::ifstream::traits_type::eof())
    return llvm::createStringError("incomplete or changing trace file %s",
                                   pathToUTF8(Path).c_str());
  Remaining -= Size;
  return Bytes;
}

std::string digest(llvm::StringRef Bytes) {
  return llvm::toHex(sha256(llvm::arrayRefFromStringRef(Bytes)), true);
}

// Only the words requested by this projection have to survive to the cutpoint.
class ObservedScratchWords {
public:
  explicit ObservedScratchWords(llvm::ArrayRef<uint64_t> Addresses)
      : Requested(Addresses.begin(), Addresses.end()) {
    llvm::sort(Requested);
    Requested.erase(std::unique(Requested.begin(), Requested.end()),
                    Requested.end());
  }

  void observe(const LowInstruction &I, const SBFProgram &Program,
               llvm::function_ref<uint64_t(unsigned)> Before,
               llvm::function_ref<uint64_t(unsigned)> After) {
    const Operation Op = I.Info->Op;
    const unsigned Width = I.Info->Width / kBitsPerByte;
    if (Op == Operation::Load) {
      observeBytes(Before(I.Src) + I.Offset, Width, After(I.Dst));
    } else if (Op == Operation::Store) {
      const uint64_t Value =
          I.Info->Form == OperandForm::StoreReg
              ? Before(I.Src)
              : normalizeImmediate(
                    I.Immediate,
                    semanticTraits(*I.Info, Program.Low.TheVersion).Immediate);
      observeBytes(Before(I.Dst) + I.Offset, Width, Value);
    } else if (I.Call == CallKind::Syscall && I.Syscall) {
      // Only the write windows affect prior observations. The trace does not
      // observe the bytes written by the host, even for a copy.
      for (const auto &Window : getSyscallMemory(I.Syscall->ID)) {
        if (Window.Access != SyscallMemoryAccess::Write)
          continue;
        const uint64_t Base = Before(argumentRegister(Window.Argument));
        if (const auto Bytes = Window.fixedBytes())
          invalidate(Base, *Bytes);
        else if (const auto Length = Window.lengthArgument())
          invalidate(Base, Before(argumentRegister(*Length)));
        else {
          Known.clear();
          return;
        }
      }
    } else if (I.Info->isCall() || I.Info->isExit()) {
      if (I.Call == CallKind::Syscall ||
          (I.Dispatch == CallDispatchPolicy::LegacyRuntimeThenFunction &&
           Program.isSyscallRegistered(static_cast<uint32_t>(I.Immediate))) ||
          versionHasFeature(Program.Low.TheVersion,
                            VersionFeature::ManualStackFrames)) {
        Known.clear();
        return;
      }
      // A new or popped frame has no certified lifetime across the boundary.
      const auto Top = I.Info->isExit() ? Before(kFramePointerRegister)
                                        : After(kFramePointerRegister);
      invalidate(Top - Program.Config.StackFrameSize,
                 Program.Config.StackFrameSize);
    }
  }

  void bind(MachineState &State) const {
    for (const auto &[Address, Word] : Known) {
      if (!Word.Seen.all())
        continue;
      // These are simultaneous facts. Writing to State directly would
      // invalidate a previously projected overlapping word.
      StoredRegisterMemory Snapshot;
      Snapshot.write(Address,
                     {RegisterValue::Kind::Constant,
                      llvm::support::endian::read64le(Word.Bytes.data()), 0});
      State.Scratch.Values.includeCells(
          Snapshot, [](const RegisterValue &) { return true; });
    }
  }

private:
  static constexpr size_t WordSize = sizeof(uint64_t);
  struct Observation {
    std::array<uint8_t, WordSize> Bytes{};
    std::bitset<WordSize> Seen;
  };

  void observeBytes(uint64_t Address, unsigned Width, uint64_t Value) {
    if (!isScratchRange(Address, Width)) {
      invalidate(Address, Width);
      return;
    }
    // A completed access can straddle multiple requested words. Keep
    // only the intersection with each one, including unaligned bytes.
    auto It = llvm::lower_bound(Requested, Address - (WordSize - 1));
    const uint64_t End = Address + Width;
    for (; It != Requested.end() && *It < End; ++It) {
      auto &Word = Known[*It];
      const uint64_t Limit = std::min<uint64_t>(End, *It + WordSize);
      for (uint64_t Byte = std::max(Address, *It); Byte < Limit; ++Byte) {
        Word.Bytes[Byte - *It] =
            static_cast<uint8_t>(Value >> ((Byte - Address) * kBitsPerByte));
        Word.Seen.set(Byte - *It);
      }
    }
  }

  void invalidate(uint64_t Address, uint64_t Width) {
    if (!Width)
      return;
    if (Address > UINT64_MAX - Width) {
      Known.clear();
      return;
    }
    constexpr auto LastByte = WordSize - 1;
    Known.erase(Known.lower_bound(Address < LastByte ? 0 : Address - LastByte),
                Known.lower_bound(Address + Width));
  }

  std::vector<uint64_t> Requested;
  std::map<uint64_t, Observation> Known;
};
} // namespace

llvm::Expected<llvm::json::Object>
checkRegisterTrace(const SBFProgram &Program, llvm::ArrayRef<uint8_t> ELF,
                   std::filesystem::path Registers, llvm::StringRef ProgramID,
                   uint64_t ByteBudget, RegisterTraceOrigin *Origin) {
  if (Registers.extension() != ".regs")
    return llvm::createStringError("expected a LiteSVM .regs file");
  if (auto Key = parsePubkey(ProgramID); !Key)
    return Key.takeError();

  if (ELF.size() > ByteBudget)
    return llvm::createStringError("ELF exceeds the input byte budget");
  uint64_t RemainingBytes = ByteBudget - ELF.size();
  auto Part = [&](const char *Extension) {
    auto Path = Registers;
    return readPart(Path.replace_extension(Extension), RemainingBytes);
  };
  auto CapturedID = Part(".program_id");
  if (!CapturedID)
    return CapturedID.takeError();
  if (*CapturedID != ProgramID)
    return llvm::createStringError(
        "trace program ID differs from expected program ID");
  auto CapturedHash = Part(".exec.sha256");
  if (!CapturedHash)
    return CapturedHash.takeError();
  if (*CapturedHash != llvm::toHex(sha256(ELF), true))
    return llvm::createStringError(
        "trace executable SHA-256 differs from input ELF");

  auto Regs = Part(".regs");
  if (!Regs)
    return Regs.takeError();
  auto Insns = Part(".insns");
  if (!Insns)
    return Insns.takeError();
  const size_t Steps = Regs->size() / RegisterRowBytes;
  if (Steps == 0 || Regs->size() % RegisterRowBytes ||
      Insns->size() != Steps * kInstructionSize)
    return llvm::createStringError(
        "incomplete or mismatched register and instruction rows");
  std::optional<ObservedScratchWords> Scratch;
  if (Origin) {
    if (Origin->Step >= Steps || Origin->Registers.empty() ||
        llvm::any_of(Origin->Registers,
                     [](unsigned Reg) { return Reg >= kRegisterCount; }) ||
        llvm::any_of(Origin->WordAddresses, [](uint64_t Address) {
          return !isScratchRange(Address, sizeof(uint64_t));
        }))
      return llvm::createStringError(
          "invalid trace origin row, register or scratch word");
    if (!Origin->WordAddresses.empty())
      Scratch.emplace(Origin->WordAddresses);
  }
  const std::string RegHash = digest(*Regs);
  if (pathToUTF8(Registers.stem()) != RegHash.substr(0, 16))
    return llvm::createStringError(
        "register digest differs from the LiteSVM trace name");

  const LowIR &Low = Program.Low;
  auto Word = [&](size_t Step, unsigned Register) {
    return llvm::support::endian::read64le(
        Regs->data() + Step * RegisterRowBytes + Register * sizeof(uint64_t));
  };
  if (Word(0, kProgramCounterRegister) != Low.EntrySlot)
    return llvm::createStringError(
        "trace does not start at the executable entry");
  struct Observation {
    size_t FirstStep;
    size_t Count;
  };
  std::map<std::pair<size_t, size_t>, Observation> Observations;
  std::vector<size_t> ReturnSlots;
  llvm::json::Object Result;
  for (size_t Step = 0; Step < Steps; ++Step) {
    const uint64_t PC = Word(Step, kProgramCounterRegister);
    if (PC >= Low.Instructions.size())
      return llvm::createStringError("trace PC outside program at step %zu",
                                     Step);
    const auto &Inst = Low.Instructions[PC];
    const auto Encoding = llvm::StringRef(*Insns).substr(
        Step * kInstructionSize, kInstructionSize);
    if (Inst.IsContinuation || Inst.isInvalid() ||
        llvm::arrayRefFromStringRef(Encoding) !=
            llvm::ArrayRef<uint8_t>(Inst.Encoding))
      return llvm::createStringError(
          "trace instruction differs from decoded program at step %zu", Step);
    const OpcodeInfo &Info = *Inst.Info;
    if (Origin && Step == Origin->Step) {
      if (Origin->Slot != PC)
        return llvm::createStringError(
            "trace origin slot differs from route start");
      Origin->Facts = {};
      for (unsigned Reg : Origin->Registers)
        Origin->Facts.Registers[Reg] = {RegisterValue::Kind::Constant,
                                        Word(Step, Reg), 0};
      if (Scratch)
        Scratch->bind(Origin->Facts);
    }
    if (Scratch && Step < Origin->Step)
      Scratch->observe(
          Inst, Program, [&](unsigned R) { return Word(Step, R); },
          [&](unsigned R) { return Word(Step + 1, R); });
    if (Step + 1 == Steps) {
      if (Info.Op == Operation::CallX)
        Result["terminal_callx_slot"] = static_cast<int64_t>(PC);
      break;
    }

    const uint64_t Next = Word(Step + 1, kProgramCounterRegister);
    size_t Expected = Inst.Slot + Inst.SlotWidth;
    if (Info.Op == Operation::CallX) {
      const auto Target =
          rawCallXTargetSlot(Word(Step, Inst.CallRegister), Low.TextAddress,
                             Low.Instructions.size());
      if (!Target || *Target != Next)
        return llvm::createStringError(
            "CALLX target differs from next trace PC at step %zu", Step);
      ReturnSlots.push_back(Expected);
      auto &Hit = Observations.try_emplace({PC, *Target}, Observation{Step, 0})
                      .first->second;
      ++Hit.Count;
      continue;
    }
    if (Inst.Call == CallKind::Internal && Inst.CallTarget) {
      // A successful legacy runtime dispatch still enters the registered guest
      // function when both registries contain the key.
      ReturnSlots.push_back(Expected);
      Expected = *Inst.CallTarget;
    } else if (Info.isExit()) {
      if (ReturnSlots.empty())
        return llvm::createStringError(
            "trace continues after the entry returned at step %zu", Step);
      Expected = ReturnSlots.back();
      ReturnSlots.pop_back();
    } else if (Info.Op == Operation::Jump || Info.isConditionalBranch()) {
      if (!Inst.BranchTarget)
        return llvm::createStringError(
            "missing trace branch target at step %zu", Step);
      if (Info.Op == Operation::Jump) {
        Expected = *Inst.BranchTarget;
      } else {
        const auto Traits = semanticTraits(Info, Low.TheVersion);
        const uint64_t Source =
            Traits.Source == OperandSourceKind::SourceRegister
                ? Word(Step, Inst.Src)
                : normalizeImmediate(Inst.Immediate, Traits.Immediate);
        if (evaluateBranchCondition(Info.Op, Info.Width, Word(Step, Inst.Dst),
                                    Source))
          Expected = *Inst.BranchTarget;
      }
    } else if (Info.isCall() && Inst.Call != CallKind::Syscall) {
      return llvm::createStringError("unresolved trace call at step %zu", Step);
    }
    if (Expected != Next)
      return llvm::createStringError(
          "control flow expects slot %zu after step %zu, trace records %llu",
          Expected, Step, static_cast<unsigned long long>(Next));
  }

  llvm::json::Array Edges;
  for (const auto &[Sites, Hit] : Observations)
    Edges.push_back(llvm::json::Object{
        {"callx_slot", static_cast<int64_t>(Sites.first)},
        {"register", Low.Instructions[Sites.first].CallRegister},
        {"target_slot", static_cast<int64_t>(Sites.second)},
        {"occurrences", static_cast<int64_t>(Hit.Count)},
        {"first_step", static_cast<int64_t>(Hit.FirstStep)}});
  Result["schema"] = 1;
  Result["scope"] = "observed_in_trace";
  Result["program_id"] = ProgramID.str();
  Result["executable_sha256"] = *CapturedHash;
  Result["registers_sha256"] = RegHash;
  Result["instructions_sha256"] = digest(*Insns);
  Result["checked_pc_transitions"] = static_cast<int64_t>(Steps - 1);
  Result["steps"] = static_cast<int64_t>(Steps);
  Result["observed_edges"] = std::move(Edges);
  return Result;
}
} // namespace neverd::sbf
