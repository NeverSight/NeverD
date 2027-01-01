//===- PDBProcedureFrame.cpp - Where CodeView puts locals -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "PDBProcedureFrame.h"

#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/ARM64UnwindFrame.h"
#include "neverd/loader/COFF/X64UnwindFrame.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/DebugInfo/CodeView/SymbolDeserializer.h"
#include "llvm/DebugInfo/CodeView/SymbolRecord.h"
#include "llvm/Support/Error.h"

#include <set>
#include <tuple>
#include <utility>

namespace neverd::pdb_loader_detail {
namespace {

using llvm::codeview::CPUType;
using llvm::codeview::RegisterId;
using llvm::codeview::SymbolKind;

/// The registers Windows x64 unwind codes can set as frame registers and
/// CodeView names, by the codes' numbers.
RegisterId x64FrameRegister(uint16_t Number) {
  switch (Number) {
  case 5:
    return RegisterId::RBP;
  case 13:
    return RegisterId::R13;
  default:
    return RegisterId::NONE;
  }
}

std::optional<FrameRegister> frameRegister(const BinaryImage &Image,
                                           const ExceptionFunction &Function) {
  if (Function.Kind != RuntimeFunctionKind::Primary)
    return std::nullopt;
  const va_t Entry = Function.CodeRange.Begin;
  if (Image.Arch == Arch::AArch64) {
    const auto Frame = coff_loader::decodeARM64UnwindFrame(Function);
    if (!Frame || !Frame->FramePointerBytes)
      return std::nullopt;
    return FrameRegister{Entry, RegisterId::ARM64_FP,
                         -static_cast<int64_t>(*Frame->FramePointerBytes)};
  }
  if (Image.Arch != Arch::X64 || !Function.FrameRegister)
    return std::nullopt;
  auto Frame = decodeX64UnwindFrame(Function, /*AllowFrameRegister=*/true);
  if (!Frame) {
    llvm::consumeError(Frame.takeError());
    return std::nullopt;
  }
  return FrameRegister{Entry, x64FrameRegister(Function.FrameRegister),
                       static_cast<int64_t>(Function.FrameOffset) -
                           static_cast<int64_t>(Frame->EstablisherBytes)};
}

} // namespace

std::vector<FrameRegister> frameRegisters(const BinaryImage &Image) {
  std::vector<FrameRegister> Registers;
  for (const ExceptionFunction &Function : Image.ExceptionMetadata.Functions)
    if (auto Found = frameRegister(Image, Function);
        Found && Found->Register != RegisterId::NONE)
      Registers.push_back(*Found);
  llvm::sort(Registers,
             [](const FrameRegister &Left, const FrameRegister &Right) {
               return Left.Entry < Right.Entry;
             });
  return Registers;
}

const FrameRegister *frameRegisterOf(llvm::ArrayRef<FrameRegister> Registers,
                                     va_t Entry) {
  const auto At =
      llvm::partition_point(Registers, [&](const FrameRegister &Candidate) {
        return Candidate.Entry < Entry;
      });
  return At != Registers.end() && At->Entry == Entry ? At : nullptr;
}

template <typename Symbol>
std::optional<Symbol>
ProcedureFrame::as(const llvm::codeview::CVSymbol &Record) {
  auto Read = llvm::codeview::SymbolDeserializer::deserializeAs<Symbol>(Record);
  if (Read)
    return std::move(*Read);
  llvm::consumeError(Read.takeError());
  return std::nullopt;
}

void ProcedureFrame::put(Base From, RegisterId Register, int64_t Offset) {
  if (!Current)
    return;
  Current->From = From;
  Current->Register = Register;
  Current->Offset = Offset;
  Records.push_back(*Current);
}

void ProcedureFrame::read(const llvm::codeview::CVSymbol &Record) {
  using namespace llvm::codeview;
  // A variable of its own, not the one of the ranges read before it.
  const auto Begin = [&](llvm::StringRef Name, TypeIndex Type, bool IsParam) {
    Current = Placed{Name.str(), Type.getIndex(), IsParam, InlineSites != 0};
  };
  switch (Record.kind()) {
  case SymbolKind::S_INLINESITE:
  case SymbolKind::S_INLINESITE2:
    ++InlineSites;
    Current.reset();
    return;
  case SymbolKind::S_INLINESITE_END:
    if (InlineSites)
      --InlineSites;
    Current.reset();
    return;
  case SymbolKind::S_FRAMEPROC:
    if (const auto Frame = as<FrameProcSym>(Record)) {
      FrameStated = true;
      FrameBytes = Frame->TotalFrameBytes;
      SavedRegisterBytes = Frame->BytesOfCalleeSavedRegisters;
      StackMoves = (Frame->Flags & FrameProcedureOptions::HasAlloca) !=
                   FrameProcedureOptions::None;
      if (CPU != CPUType::Unknown) {
        LocalBase = Frame->getLocalFramePtrReg(CPU);
        ParamBase = Frame->getParamFramePtrReg(CPU);
      }
    }
    return;
  case SymbolKind::S_LOCAL:
    Current.reset();
    if (const auto Local = as<LocalSym>(Record)) {
      HasRanges = true;
      Begin(Local->Name, Local->Type,
            (Local->Flags & LocalSymFlags::IsParameter) != LocalSymFlags::None);
    }
    return;
  case SymbolKind::S_DEFRANGE_FRAMEPOINTER_REL:
    if (const auto Range = as<DefRangeFramePointerRelSym>(Record))
      put(Base::OfFrame, RegisterId::NONE, Range->Hdr.Offset);
    return;
  case SymbolKind::S_DEFRANGE_FRAMEPOINTER_REL_FULL_SCOPE:
    if (const auto Range = as<DefRangeFramePointerRelFullScopeSym>(Record))
      put(Base::OfFrame, RegisterId::NONE, Range->Offset);
    return;
  case SymbolKind::S_DEFRANGE_REGISTER_REL:
    // A member of a variable the compiler took apart is no variable.
    if (const auto Range = as<DefRangeRegisterRelSym>(Record);
        Range && !Range->hasSpilledUDTMember())
      put(Base::OfRange,
          static_cast<RegisterId>(static_cast<uint16_t>(Range->Hdr.Register)),
          static_cast<int32_t>(Range->Hdr.BasePointerOffset));
    return;
  case SymbolKind::S_REGREL32:
    if (const auto Local = as<RegRelativeSym>(Record)) {
      Begin(Local->Name, Local->Type, false);
      put(Base::OfProcedure, Local->Register,
          static_cast<int32_t>(Local->Offset));
      Current.reset();
    }
    return;
  case SymbolKind::S_BPREL32:
    // Offset 0 is the caller's EBP: the compiler says so of a variable it
    // keeps nowhere in memory.
    if (const auto Local = as<BPRelativeSym>(Record);
        Local && Local->Offset != 0) {
      Begin(Local->Name, Local->Type, false);
      put(Base::OfProcedure, RegisterId::EBP, Local->Offset);
      Current.reset();
    }
    return;
  default:
    return;
  }
}

std::optional<int64_t> ProcedureFrame::placeX86(const Placed &Local) const {
  // VFRAME stands for the stack pointer at the entry.  In a procedure that
  // aligns its frame it stands for an address the prologue computes, and only
  // the parameters keep EBP, which every prologue sets right below the return
  // address.
  constexpr int64_t EBP = -4;
  const bool Aligned = LocalBase != ParamBase;
  const RegisterId From = Local.From == Base::OfFrame
                              ? Local.IsParam ? ParamBase : LocalBase
                              : Local.Register;
  switch (From) {
  case RegisterId::EBP:
    if (ParamBase == RegisterId::EBP)
      return Local.Offset + EBP;
    return std::nullopt;
  case RegisterId::VFRAME:
    break;
  case RegisterId::ESP:
    // It moves with each push. The records that hold for the whole procedure
    // mean the one at the entry.
    if (Local.From == Base::OfProcedure)
      break;
    return std::nullopt;
  default:
    return std::nullopt;
  }
  if (Aligned || LocalBase != RegisterId::VFRAME)
    return std::nullopt;
  return Local.Offset;
}

std::optional<int64_t> ProcedureFrame::place(const Placed &Local) const {
  if (!FrameStated)
    return std::nullopt;
  if (CPU == CPUType::Pentium3)
    return placeX86(Local);
  if (CPU != CPUType::X64 && CPU != CPUType::ARM64)
    return std::nullopt;
  const RegisterId From = Local.From == Base::OfFrame
                              ? Local.IsParam ? ParamBase : LocalBase
                              : Local.Register;
  if (From != RegisterId::NONE && From == Register.Register)
    return Local.Offset + Register.Displacement;
  // The stack pointer keeps its place where nothing else is made the base.
  const bool Moves =
      StackMoves || (CPU == CPUType::X64 && LocalBase != RegisterId::RSP);
  if ((From == RegisterId::RSP || From == RegisterId::ARM64_SP) && !Moves)
    return Local.Offset - static_cast<int64_t>(FrameBytes) -
           static_cast<int64_t>(SavedRegisterBytes);
  return std::nullopt;
}

std::vector<FrameLocal> ProcedureFrame::locals() const {
  std::vector<FrameLocal> Result;
  std::set<std::tuple<std::optional<int64_t>, std::string, uint32_t>> Seen;
  for (const Placed &Local : Records) {
    // Compilers that state ranges also state one place for each variable, a
    // register's among them, for the debuggers that read no ranges.
    if (HasRanges && Local.From == Base::OfProcedure)
      continue;
    FrameLocal Found;
    Found.Place = place(Local);
    if (!Seen.emplace(Found.Place, Local.Name, Local.Type).second)
      continue;
    Found.Variable.Name = Local.Name;
    Found.Variable.TypeId = Local.Type;
    // The places above the return address were the caller's to fill.
    Found.Variable.IsParam = Local.From == Base::OfProcedure
                                 ? Found.Place && *Found.Place >= 0
                                 : Local.IsParam && !Local.Inlined;
    Result.push_back(std::move(Found));
  }
  return Result;
}

} // namespace neverd::pdb_loader_detail
