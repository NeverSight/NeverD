//===- SBFRegisterTrace.cpp - LiteSVM execution witnesses ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "SBFRegisterTrace.h"

#include "neverd/sbf/SBFIR.h"
#include "neverd/sbf/runtime/SBFSemantics.h"
#include "neverd/sbf/solana/SBFPubkey.h"
#include "neverd/support/FilePath.h"
#include "neverd/support/SHA256.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"

#include <fstream>
#include <map>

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

} // namespace

llvm::Expected<llvm::json::Object>
checkRegisterTrace(const SBFProgram &Program, llvm::ArrayRef<uint8_t> ELF,
                   std::filesystem::path Registers, llvm::StringRef ProgramID,
                   uint64_t ByteBudget) {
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
    if (Inst.Call != CallKind::Indirect)
      continue;
    if (Step + 1 == Steps) {
      Result["terminal_callx_slot"] = static_cast<int64_t>(PC);
      continue;
    }
    const auto Target =
        rawCallXTargetSlot(Word(Step, Inst.CallRegister), Low.TextAddress,
                           Low.Instructions.size());
    if (!Target || *Target != Word(Step + 1, kProgramCounterRegister))
      return llvm::createStringError(
          "CALLX target differs from next trace PC at step %zu", Step);
    auto &Hit = Observations.try_emplace({PC, *Target}, Observation{Step, 0})
                    .first->second;
    ++Hit.Count;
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
  Result["steps"] = static_cast<int64_t>(Steps);
  Result["observed_edges"] = std::move(Edges);
  return Result;
}
} // namespace neverd::sbf
