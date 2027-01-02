//===- PipelineFormattedCalls.cpp - Calls a constant format describes -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A printf-family call reads its fixed parameters and the further arguments
/// its format's conversions name.  Where the format is a constant string the
/// image holds, those are known at the call: the call's summary reads exactly
/// them, and the call passes them in the source's order.
///
//===----------------------------------------------------------------------===//

#include "PipelineLowIRDetail.h"
#include "X86/X64DirectBranchSites.h"
#include "X86/X64FrameArguments.h"

#include "neverd/Limits.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/CallRegisterContract.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/SourceParameterPlacement.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/low/CallRegisterBody.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/low/LowLandingPad.h"
#include "neverd/ir/med/MedByteDemand.h"
#include "neverd/ir/med/MedCallConvention.h"
#include "neverd/ir/med/MedCallingConvDetail.h"
#include "neverd/ir/med/X86/X86LinuxFormat.h"
#include "neverd/libc/LibCLibintl.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/COFF/RuntimeProviders.h"
#include "neverd/loader/DataSectionRun.h"
#include "neverd/loader/ObjC/ObjCFormattedCalls.h"
#include "neverd/loader/X86LinuxPatchSites.h"
#include "neverd/pipeline/Limits.h"

#include "llvm/ADT/STLFunctionalExtras.h"

#include <algorithm>
#include <iterator>
#include <map>
#include <optional>
#include <set>

namespace neverd::pipeline_detail {
namespace {

/// Integer-register constants used to form a format address. The call-effect
/// family numbering is x64-only; this local state also follows A64 X registers.
std::optional<unsigned> formatRegister(Arch A, uint64_t Register) {
  if (A == Arch::AArch64 && Register < a64reg::SP && Register % 8 == 0)
    return static_cast<unsigned>(Register / 8);
  return gprFamilyOf(A, Register);
}

bool isWin64(const BinaryImage &Img) {
  return Img.Arch == Arch::X64 && Img.abiFormat() == BinaryFormat::COFF;
}

/// The complete C string at \p Address in read-only data. Mach-O's
/// __cstring shares __TEXT's protection with its instruction sections.
std::optional<std::vector<uint16_t>>
constantFormat(const BinaryImage &Img, va_t Address, bool KernelLog) {
  const Segment *Seg = Img.getSegmentFor(Address);
  const Section *Sec = Img.getSectionFor(Address);
  // A kernel linker can give the merged .rodata section SHF_WRITE
  // for its tables. The mapped segment must still be read-only.
  if (!Address || !Seg || !Seg->isReadable() || Seg->isWritable() ||
      (Sec ? (Sec->isWritable() && !(KernelLog && Sec->Name == ".rodata")) ||
                 sectionHoldsInstructions(Img, *Sec)
           : Seg->isExecutable()))
    return std::nullopt;
  std::vector<uint16_t> Units;
  for (uint32_t I = 0;
       I < ::neverd::limits::pipeline::kPipelineFormattedCallsMaxUnits &&
       Address <= InvalidVA - I;
       ++I) {
    if (!Seg->contains(Address + I) || (Sec && !Sec->contains(Address + I)))
      return std::nullopt;
    const uint8_t *Byte = Img.readVA(Address + I, 1);
    if (!Byte)
      return std::nullopt;
    if (!*Byte) {
      if (KernelLog && Img.hasBytePatchIn(Address, I + 1))
        return std::nullopt;
      return Units;
    }
    Units.push_back(*Byte);
  }
  return std::nullopt;
}

/// The source type of a fixed parameter or return of C type \p Type: what
/// the carrier assignment needs of it.
TypeRef fixedType(std::string_view Type) {
  if (Type == "void")
    return NdType::makeVoid();
  if (Type == "int")
    return NdType::makeInt(sizeof(int32_t), true);
  if (Type == "unsigned int")
    return NdType::makeInt(sizeof(uint32_t), false);
  if (Type == "size_t")
    return NdType::makeInt(sizeof(uint64_t), false);
  if (libc::isPointerType(Type))
    return NdType::makePtr(NdType::makeVoid());
  return nullptr;
}

/// A formatted routine and the integer register family carrying its format.
struct PrintfCallee {
  const libc::LibCPrintfFormat *Routine = nullptr;
  unsigned FormatFamily = 0;
  const X86LinuxPatchSites::Logger *KernelLog = nullptr;
};

std::optional<PrintfCallee> printfCallee(const BinaryImage &Img, va_t Target) {
  if (Img.Arch == Arch::X64)
    if (const auto *Logger = x86LinuxLogger(&Img, Target)) {
      const auto Registers =
          getTargetRegInfo(Img.Arch).integerParamRegs(Img.abiFormat());
      if (const auto Family =
              formatRegister(Img.Arch, Registers[Logger->formatIndex()]))
        return PrintfCallee{nullptr, *Family, Logger};
      return std::nullopt;
    }
  const std::string Name = importCalleeName(Img, Target);
  const libc::LibCPrintfFormat *Routine =
      Name.empty() ? nullptr
                   : libc::libcPrintfFormat(
                         cNameOfSymbol(Name, Img.Format, Img.Arch).str());
  if (!Routine || !Routine->ParamCount)
    return std::nullopt;
  if (isWin64(Img)) {
    // A same-named export in another DLL has no CRT contract. Neither
    // do POSIX routines or fortified entry points in the printf table.
    const Import *I = Img.findImportAt(Target);
    if (!I || I->Name != Routine->Name ||
        !(coff_loader::isX64CRTStdioProvider(I->Module) ||
          llvm::StringRef(I->Module).equals_insensitive("msvcrt.dll")) ||
        (Routine->Name != "printf" && Routine->Name != "fprintf" &&
         Routine->Name != "sprintf" && Routine->Name != "snprintf"))
      return std::nullopt;
  }
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  const unsigned FormatParameter = Routine->ParamCount - 1;
  const auto Registers = TRI.integerParamRegs(Img.abiFormat());
  if (FormatParameter >= Registers.size())
    return std::nullopt;
  const std::optional<unsigned> Family =
      formatRegister(Img.Arch, Registers[FormatParameter]);
  if (!Family)
    return std::nullopt;
  return PrintfCallee{Routine, *Family};
}

/// The arguments of a call to \p Callee with the format at \p Format, given
/// the count of vector arguments AL holds, if known.
std::optional<FormattedCall> formattedCall(const BinaryImage &Img,
                                           const PrintfCallee &Callee,
                                           uint64_t Format,
                                           std::optional<uint8_t> VectorCount) {
  const auto *KernelLog = Callee.KernelLog;
  const bool Win64 = isWin64(Img);
  const unsigned Fixed =
      KernelLog ? KernelLog->FixedCount : Callee.Routine->ParamCount;
  SourceFunctionTypeHint Signature;
  Signature.Origin = SourceFunctionTypeHint::OriginKind::NativeAnalysis;
  Signature.Architecture = Img.Arch;
  Signature.ReturnType = KernelLog ? x86LinuxLoggerResult(*KernelLog)
                                   : fixedType(Callee.Routine->Return);
  if (!Signature.ReturnType)
    return std::nullopt;
  for (unsigned I = 0; I < Fixed; ++I) {
    TypeRef Type =
        KernelLog ? x86LinuxLoggerParameter(*KernelLog, I, Img.getPointerSize())
                  : fixedType(Callee.Routine->Params[I]);
    if (!Type || Type->Kind == NdTypeKind::Void)
      return std::nullopt;
    Signature.Parameters.push_back({"", std::move(Type)});
  }
  // Bind only a complete format. Win64 requires the entire literal and
  // its terminator to occupy a unique, unpatched file-backed range.
  const auto Named = [&]() -> std::optional<std::vector<TypeRef>> {
    if (Win64)
      return win64PrintfArgumentTypes(Img, Format);
    if (x86LinuxNullMessage(KernelLog, Format))
      return std::vector<TypeRef>{};
    const auto Units = constantFormat(Img, Format, KernelLog);
    if (!Units)
      return std::nullopt;
    if (KernelLog)
      return linuxFormatArgumentTypes(*Units, Img.getPointerSize(),
                                      KernelLog->Scan);
    return objcFormatArgumentTypes(*Units,
                                   SourceCallTypeHint::FormatSyntax::Printf);
  }();
  if (!Named || Signature.Parameters.size() + Named->size() >
                    static_cast<size_t>(limits::kMaxBoundSourceCallArgs))
    return std::nullopt;
  for (const TypeRef &Type : *Named)
    Signature.Parameters.push_back({"", Type});
  if (Img.Arch == Arch::X64 && !Win64) {
    std::string Diagnostic;
    if (!assignSysVX64VariadicSourceABI(Signature, Fixed, Diagnostic))
      return std::nullopt;
  } else {
    // AAPCS64 uses the ordinary scalar banks. Win64 integer and pointer
    // arguments use the ordinary positional slots, including the shadow
    // space below the first stack argument. Floating arguments would
    // also need a copy in the corresponding integer slot.
    std::vector<TypeRef> Types;
    for (const auto &Parameter : Signature.Parameters)
      Types.push_back(Parameter.Type);
    const auto Placement = placeSourceParameters(Img.Arch, Img.abiFormat(),
                                                 Signature.ReturnType, Types);
    if (!Placement || Placement->Parameters.size() != Types.size())
      return std::nullopt;
    for (size_t I = 0; I < Types.size(); ++I) {
      const auto &Pieces = Placement->Parameters[I];
      if (Pieces.size() != 1 || Pieces.front().Indirect ||
          Pieces.front().Offset != 0)
        return std::nullopt;
      Signature.Parameters[I].Location = Pieces.front().Location;
    }
  }
  FormattedCall Result;
  unsigned Vectors = 0;
  for (const SourceParameterTypeHint &Parameter : Signature.Parameters) {
    const SourceABIValueLocation &Location = Parameter.Location;
    const bool Vector = Location.Kind == SourceABICarrierKind::FloatingRegister;
    // Once a register bank of the amd64 convention fills, each further
    // argument of its class is one stack word, a double too, and the same
    // placement supplies the exact stack offsets. The kernel uses integer
    // words only. Other stack conventions still use the ordinary argument
    // scan.
    const bool Stack =
        Img.Arch == Arch::X64 && Location.Kind == SourceABICarrierKind::Stack;
    if (!Stack && !Vector &&
        Location.Kind != SourceABICarrierKind::IntegerRegister)
      return std::nullopt;
    const bool Floating = Vector || (Stack && Parameter.Type &&
                                     Parameter.Type->Kind == NdTypeKind::Float);
    if (Stack && Location.EntryStackOffset <= 0)
      return std::nullopt;
    Result.Arguments.push_back(
        {Location.RegisterOffset, Location.ValueBytes, Floating,
         Parameter.Type && Parameter.Type->Kind == NdTypeKind::Ptr,
         Stack ? static_cast<uint32_t>(Location.EntryStackOffset) : 0u});
    Vectors += Vector;
  }
  // AL counts vector arguments on System V only. Kernel logging and
  // the Win64 subset above both use integer carriers exclusively.
  if ((KernelLog || Win64) ? Vectors != 0
                           : VectorCount && *VectorCount != Vectors)
    return std::nullopt;
  return Result;
}

/// Joins into \p Bound the call \p Each describes, where both pass their
/// arguments in the same locations and classes; false where they do not. A
/// register or a stack word is passed whole whichever format reads it, so
/// one that one format reads as an `int` and the other as a pointer is
/// passed at the wider width: the `int` is its low bytes. An argument
/// carries an address only where both say so.
bool joinCarriers(FormattedCall &Bound, const FormattedCall &Each) {
  if (Bound.Arguments.size() != Each.Arguments.size() ||
      !std::equal(
          Bound.Arguments.begin(), Bound.Arguments.end(),
          Each.Arguments.begin(),
          [](const FormattedCallArgument &X, const FormattedCallArgument &Y) {
            return X.Register == Y.Register && X.Floating == Y.Floating &&
                   (!X.Floating || X.Bytes == Y.Bytes) &&
                   X.EntryStackOffset == Y.EntryStackOffset;
          }))
    return false;
  for (size_t I = 0; I < Bound.Arguments.size(); ++I) {
    FormattedCallArgument &Joined = Bound.Arguments[I];
    Joined.Bytes = std::max(Joined.Bytes, Each.Arguments[I].Bytes);
    Joined.Pointer &= Each.Arguments[I].Pointer;
  }
  return true;
}

/// The constants each integer register family may hold: one where a block
/// sets it, a few where paths that set it differently join.  A family it
/// lacks may hold anything.  Past kTranslationKeys, the key of a family
/// that holds what a message catalog's lookup returned gives the messages
/// the lookup was passed: the translation of a format has that format's
/// conversions (libc::libintlFormatArguments), whatever its address is.
using FamilyConstants = std::map<unsigned, std::set<uint64_t>>;
constexpr unsigned kTranslationKeys = 64;
// Every family is a bit of a family mask, or one of AArch64's X registers.
static_assert(kTranslationKeys >= 8 * sizeof(GPRFamilyMask),
              "a translation's key is no register family");
constexpr unsigned translationKey(unsigned Family) {
  return kTranslationKeys + Family;
}
constexpr unsigned familyOfKey(unsigned Key) {
  return Key >= kTranslationKeys ? Key - kTranslationKeys : Key;
}

/// Whether a call preserves integer register family \p Family under the
/// convention of \p Img: a format a loop keeps in a callee-saved register
/// (AArch64's X19-X28, x86-64's RBX) reaches each of its calls. Family N
/// is the register at byte offset 8N in both numberings (formatRegister,
/// gprFamilyOf).
bool familySurvivesCalls(const BinaryImage &Img, unsigned Family) {
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  return TRI.isCallPreserved(uint64_t(Family) * 8, TRI.PointerSize,
                             Img.abiFormat());
}

/// The messages the call to \p Target is passed, where it is a lookup in a
/// message catalog (libc::libintlFormatArguments) and each of its message
/// registers holds constants in \p Constants: its result is a translation
/// of one of them.
std::optional<std::set<uint64_t>>
translatedMessages(const BinaryImage &Img, va_t Target,
                   const FamilyConstants &Constants) {
  if (isWin64(Img))
    return std::nullopt;
  const std::string Name = importCalleeName(Img, Target);
  const uint8_t Messages =
      Name.empty() ? 0
                   : libc::libintlFormatArguments(
                         cNameOfSymbol(Name, Img.Format, Img.Arch).str());
  if (!Messages)
    return std::nullopt;
  const TargetRegInfo &TRI = getTargetRegInfo(Img.Arch);
  std::set<uint64_t> Passed;
  for (unsigned Parameter = 0; Parameter < 8; ++Parameter) {
    if (!((Messages >> Parameter) & 1))
      continue;
    if (Parameter >= TRI.IntParamRegs.size())
      return std::nullopt;
    const std::optional<unsigned> Family =
        formatRegister(Img.Arch, TRI.IntParamRegs[Parameter]);
    const auto Held = Family ? Constants.find(*Family) : Constants.end();
    if (Held == Constants.end() || Held->second.empty())
      return std::nullopt;
    Passed.insert(Held->second.begin(), Held->second.end());
  }
  if (Passed.empty() || Passed.size() >
                            ::neverd::limits::pipeline::
                                kPipelineFormattedCallsMaxJoinedFormatConstants)
    return std::nullopt;
  return Passed;
}

/// Gets each call to a printf-family routine: the call, the routine, the
/// constants its format may be (null for unknown), and the count AL holds,
/// if known.
using PrintfCallVisitor = llvm::function_ref<void(
    const LowOp &, const PrintfCallee &, const std::set<uint64_t> *,
    std::optional<uint8_t>)>;

/// The constants \p Block of the function at \p Caller leaves each family
/// when it begins with \p Constants, visiting its printf-family calls with
/// \p OnCall, if given.
FamilyConstants scanBlock(
    const BinaryImage &Img, va_t Caller, const LowBlock &Block,
    FamilyConstants Constants, PrintfCallVisitor OnCall = nullptr,
    llvm::function_ref<void(const LowOp &, const FamilyConstants &)> OnValues =
        nullptr) {
  const std::optional<unsigned> VectorCountFamily =
      Img.Arch == Arch::X64 && !isWin64(Img)
          ? gprFamilyOf(Img.Arch, x86reg::RAX)
          : std::nullopt;
  // The constant each temporary holds here, and the count AL holds.
  std::map<uint64_t, uint64_t> Temporaries;
  std::optional<uint8_t> VectorCount;
  if (VectorCountFamily)
    if (const auto It = Constants.find(*VectorCountFamily);
        It != Constants.end())
      for (uint64_t Value : It->second) {
        const uint8_t Count = Value & 0xFF;
        if (VectorCount && *VectorCount != Count) {
          // No one argument layout agrees with different known AL counts.
          VectorCount = 0xFF;
          break;
        }
        VectorCount = Count;
      }
  auto Truncated = [](uint64_t Value, uint16_t Size) {
    return Size >= 8 ? Value : Value & ((uint64_t(1) << (8 * Size)) - 1);
  };
  auto ValueOf = [&](const NdVar &V) -> std::optional<uint64_t> {
    if (V.isConst())
      return Truncated(V.Offset, V.Size);
    if (V.isTemp())
      if (const auto It = Temporaries.find(V.Offset); It != Temporaries.end())
        return Truncated(It->second, V.Size);
    if (V.isReg() && V.Offset % 8 == 0)
      if (const auto Family = formatRegister(Img.Arch, V.Offset))
        if (const auto It = Constants.find(*Family);
            It != Constants.end() && It->second.size() == 1)
          return Truncated(*It->second.begin(), V.Size);
    return std::nullopt;
  };
  for (const LowOp &Op : Block.Ops) {
    if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL) {
      if (OnValues)
        OnValues(Op, Constants);
      if (OnCall && Op.NumInputs > 0 && Op.Inputs[0].isConst())
        if (const auto Callee = printfCallee(Img, Op.Inputs[0].Offset)) {
          // The format itself, or the messages it is a translation of.
          auto Format = Constants.find(Callee->FormatFamily);
          if (Format == Constants.end() && !Callee->KernelLog)
            Format = Constants.find(translationKey(Callee->FormatFamily));
          OnCall(Op, *Callee,
                 Format == Constants.end() ? nullptr : &Format->second,
                 VectorCount);
        }
      // What a catalog's lookup of constant messages returns is a
      // translation of one of them.
      std::optional<std::set<uint64_t>> Translated;
      if (Op.NumInputs > 0 && Op.Inputs[0].isConst())
        Translated = translatedMessages(Img, Op.Inputs[0].Offset, Constants);
      // The call leaves only what its contract preserves, as MedIR's call
      // does: the convention's callee-saved registers where it is the
      // platform's (callRegisterContractOf), none of Go's.
      const va_t Callee =
          Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst()
              ? Op.Inputs[0].Offset
              : InvalidVA;
      if (callRegisterContractOf(Img, Caller, Callee) !=
          CallRegisterContract::Platform)
        Constants.clear();
      else
        std::erase_if(Constants, [&](const auto &Entry) {
          return !familySurvivesCalls(Img, familyOfKey(Entry.first));
        });
      if (Translated)
        if (const auto Result = formatRegister(
                Img.Arch, getTargetRegInfo(Img.Arch).IntReturnReg))
          Constants[translationKey(*Result)] = std::move(*Translated);
      Temporaries.clear();
      VectorCount.reset();
      continue;
    }
    // `lea rdx, [rip + d]` lifts as the next instruction's address plus d.
    std::optional<uint64_t> Value;
    if ((Op.Opcode == NdOp::COPY || Op.Opcode == NdOp::INT_ZEXT) &&
        Op.NumInputs == 1) {
      Value = ValueOf(Op.Inputs[0]);
    } else if ((Op.Opcode == NdOp::INT_ADD || Op.Opcode == NdOp::INT_SUB) &&
               Op.NumInputs == 2) {
      const auto Left = ValueOf(Op.Inputs[0]);
      const auto Right = ValueOf(Op.Inputs[1]);
      if (Left && Right)
        Value = Op.Opcode == NdOp::INT_ADD ? *Left + *Right : *Left - *Right;
    } else if (Op.Opcode == NdOp::INT_XOR && Op.NumInputs == 2 &&
               Op.Inputs[0] == Op.Inputs[1] && !Op.Inputs[0].isConst()) {
      Value = 0;
    }
    if (Value)
      Value = Truncated(*Value, Op.Output.Size);
    if (Op.Output.isTemp()) {
      if (Value)
        Temporaries[Op.Output.Offset] = *Value;
      else
        Temporaries.erase(Op.Output.Offset);
      continue;
    }
    if (!Op.Output.isReg())
      continue;
    const std::optional<unsigned> Family =
        formatRegister(Img.Arch, Op.Output.Offset);
    if (!Family)
      continue;
    const bool LowByte = Op.Output.Offset % 8 == 0;
    {
      // A whole copy of a register carries the translation it holds; any
      // other write of the family ends the one it held.
      std::optional<std::set<uint64_t>> Carried;
      if (Op.Opcode == NdOp::COPY && Op.NumInputs == 1 && LowByte &&
          Op.Output.Size == 8 && Op.Inputs[0].isReg() &&
          Op.Inputs[0].Size == 8 && Op.Inputs[0].Offset % 8 == 0)
        if (const auto Source = formatRegister(Img.Arch, Op.Inputs[0].Offset))
          if (const auto It = Constants.find(translationKey(*Source));
              It != Constants.end())
            Carried = It->second;
      if (Carried)
        Constants.insert_or_assign(translationKey(*Family),
                                   std::move(*Carried));
      else
        Constants.erase(translationKey(*Family));
    }
    if (Family == VectorCountFamily)
      VectorCount = Value && LowByte ? std::optional<uint8_t>(*Value & 0xFF)
                                     : std::nullopt;
    // A loop can keep alternative format pointers in a saved register
    // and copy it into the argument bank on each iteration. ValueOf
    // intentionally accepts only singletons for arithmetic. A full
    // register copy preserves the entire bounded set, not just one arm.
    if (!Value && !Constants.empty() && Op.Opcode == NdOp::COPY &&
        Op.NumInputs == 1 && LowByte && Op.Output.Size == 8 &&
        Op.Inputs[0].isReg() && Op.Inputs[0].Size == 8 &&
        Op.Inputs[0].Offset % 8 == 0 && Family != VectorCountFamily) {
      if (const auto Source = formatRegister(Img.Arch, Op.Inputs[0].Offset))
        if (const auto It = Constants.find(*Source); It != Constants.end()) {
          if (*Source != *Family)
            Constants.insert_or_assign(*Family, It->second);
          continue;
        }
    }
    // CMOV chooses between two live addresses in a single block. Read both
    // before replacing the destination: it is normally also the false arm.
    // Bind uses the same carrier agreement check as a CFG join.
    if (Op.Opcode == NdOp::SELECT && Op.NumInputs == 3 && LowByte &&
        Op.Output.Size >= 4 && Family != VectorCountFamily) {
      const auto True = ValueOf(Op.Inputs[1]);
      const auto False = ValueOf(Op.Inputs[2]);
      if (True && False) {
        Constants[*Family] = {Truncated(*True, Op.Output.Size),
                              Truncated(*False, Op.Output.Size)};
        continue;
      }
    }
    // A write of four or eight bytes defines the whole register; a
    // narrower one keeps the rest of an unknown old value.
    if (Value && LowByte && Op.Output.Size >= 4)
      Constants[*Family] = {*Value};
    else
      Constants.erase(*Family);
  }
  return Constants;
}

/// The call \p Call of block \p At, which no one argument list describes,
/// as the paths into the block share it, given what each path passes
/// (\p PassedFrom): the paths that jump to the block with a format of their
/// own take a copy of it up to the call. None where no path can.
std::optional<SharedFormattedCall> shareFormattedCall(
    llvm::ArrayRef<LowBlock> Blocks, const std::map<int, size_t> &IndexOf,
    size_t At, const LowOp &Call,
    llvm::function_ref<std::optional<FormattedCall>(int)> PassedFrom) {
  const LowBlock &Block = Blocks[At];
  const size_t Before = static_cast<size_t>(&Call - Block.Ops.data());
  if (At == 0 || Block.Preds.size() < 2 ||
      Block.Preds.size() >
          ::neverd::limits::pipeline::kPipelineFormattedCallsMaxSharedPaths ||
      Before >
          ::neverd::limits::pipeline::kPipelineFormattedCallsMaxSharedOps ||
      !Block.ExceptionalPreds.empty() || !Block.ExceptionalSuccs.empty() ||
      // The shared operations set arguments up and do nothing else.
      llvm::any_of(
          llvm::ArrayRef(Block.Ops).take_front(Before), [](const LowOp &Op) {
            return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
                   Op.Opcode == NdOp::INTRINSIC;
          }))
    return std::nullopt;
  // The jump that alone ends \p Pred and leads to the block.
  const auto JumpOf = [&](int Pred) -> std::optional<va_t> {
    const auto It = IndexOf.find(Pred);
    if (It == IndexOf.end() || It->second == At)
      return std::nullopt;
    const LowBlock &From = Blocks[It->second];
    if (From.Ops.empty() || From.Succs.size() != 1 ||
        !From.ExceptionalSuccs.empty() ||
        From.InstructionBoundaries.empty() !=
            Block.InstructionBoundaries.empty())
      return std::nullopt;
    const LowOp &Jump = From.Ops.back();
    if (Jump.Opcode != NdOp::BRANCH || Jump.NumInputs != 1 ||
        !Jump.Inputs[0].isConst() || Jump.Inputs[0].Offset != Block.StartAddr ||
        (From.Ops.size() > 1 && From.Ops.end()[-2].Addr == Jump.Addr))
      return std::nullopt;
    return Jump.Addr;
  };
  SharedFormattedCall Shared;
  Shared.Call = Call.Addr;
  std::vector<std::pair<va_t, FormattedCall>> Jumping;
  // The paths that stay with the block: those that do not jump to it, and
  // those whose format is unknown. They agree on a call or leave it open.
  bool Stays = false, Known = true;
  const auto Stay = [&](const std::optional<FormattedCall> &Passed) {
    Known &= Passed.has_value();
    if (Known && !Shared.Kept)
      Shared.Kept = Passed;
    else if (Known)
      Known = joinCarriers(*Shared.Kept, *Passed);
    Stays = true;
  };
  for (const int Pred : Block.Preds) {
    std::optional<FormattedCall> Passed = PassedFrom(Pred);
    const std::optional<va_t> Jump = JumpOf(Pred);
    if (Passed && Jump)
      Jumping.emplace_back(*Jump, std::move(*Passed));
    else
      Stay(Passed);
  }
  for (auto &[Jump, Passed] : Jumping) {
    FormattedCall Joined;
    if (!Stays ||
        (Known && (Joined = *Shared.Kept, joinCarriers(Joined, Passed))))
      Stay(Passed);
    else
      Shared.Copies.emplace_back(Jump, std::move(Passed));
  }
  if (!Known)
    Shared.Kept.reset();
  if (Shared.Copies.empty())
    return std::nullopt;
  return Shared;
}

// The format word can also supply one or more unnamed operands. Reuse one
// SSA value per pair of verified conversion roles, specific to this call.
void selectLogOperands(const X86LinuxPatchSites::Logger &Log,
                       const MedOp &Choice, llvm::ArrayRef<TypeRef> Left,
                       llvm::ArrayRef<TypeRef> Right, MedOp &Call,
                       MedCallInfo *CI, int &Next, size_t I,
                       std::vector<std::pair<size_t, MedOp>> &Before) {
  const unsigned Format = 1 + Log.formatIndex();
  const MedVar Word = Call.Inputs[Format];
  // Keep the original SSA test. Re-evaluating its machine operation
  // at the call would repeat an earlier load or other side effect.
  using Role = ConstantAddressProvenance;
  std::map<std::pair<Role, Role>, MedVar> Selected;
  const auto Select = [&](Role Yes, Role No) {
    auto [At, Added] = Selected.try_emplace({Yes, No});
    if (!Added)
      return At->second;
    MedOp Copy;
    Copy.Opcode = NdOp::SELECT;
    Copy.Addr = Choice.Addr;
    Copy.OriginSeq = Choice.OriginSeq;
    Copy.Output.Id = Next++;
    Copy.Output.TheArch = Word.TheArch;
    Copy.Output.Size = Word.Size;
    Copy.addInput(Choice.Inputs[0]);
    Copy.addInput(MedVar::makeConst(Choice.Inputs[1].ConstVal, Word.Size, Yes));
    Copy.addInput(MedVar::makeConst(Choice.Inputs[2].ConstVal, Word.Size, No));
    At->second = Copy.Output;
    Before.emplace_back(I, std::move(Copy));
    return At->second;
  };
  const auto Set = [&](unsigned Index, Role Yes, Role No) {
    Call.Inputs[Index] = Select(Yes, No);
    if (CI)
      CI->Args[Index - 1] = Call.Inputs[Index];
  };
  Set(Format, Role::DataAddress, Role::DataAddress);
  // A clear bit in the joined pointer mask alone is inconclusive:
  // one conversion can be a pointer and the other an integer.
  const auto Conversion = [](const TypeRef &Type) {
    if (Type && Type->Kind == NdTypeKind::Int)
      return Role::Scalar;
    if (Type && Type->Kind == NdTypeKind::Ptr)
      return Role::DataAddress;
    return Role::Unknown;
  };
  for (size_t K = 0; K < Left.size(); ++K) {
    const unsigned Index = 1 + Log.FixedCount + K;
    const auto &Tail = Call.Inputs[Index];
    if (Tail != Word || Tail.Size != Word.Size)
      continue;
    const auto Yes = Conversion(Left[K]), No = Conversion(Right[K]);
    if (Yes != Role::Unknown && No != Role::Unknown)
      Set(Index, Yes, No);
  }
}

} // namespace

std::optional<std::vector<TypeRef>>
staticPrintfArguments(const BinaryImage &Img, va_t Format) {
  const auto Units = constantFormat(Img, Format, false);
  if (!Units || Img.hasBytePatchIn(Format, Units->size() + 1))
    return std::nullopt;
  return objcFormatArgumentTypes(*Units,
                                 SourceCallTypeHint::FormatSyntax::Printf);
}

// These are source hints only. The absence of other direct callers does
// not establish an internal ABI, or exclude calls through function pointers.
static std::set<va_t> observeDirectCalls(
    const BinaryImage &Img, const std::vector<LowFunc> &Bodies,
    const std::set<va_t> &Targets,
    llvm::function_ref<bool(const LowFunc &, const LowBlock &, const LowOp &,
                            const FamilyConstants &)>
        Accept) {
  if (Targets.empty() || Img.Arch != Arch::X64 || !Img.isELF() ||
      Img.ExceptionMetadata.GoModule)
    return {};
  size_t Left = ::neverd::limits::pipeline::kSourceCallerScanBytes;
  for (const auto &S : Img.Segments)
    if (S.isExecutable()) {
      if (S.Data.size() > Left)
        return {};
      Left -= S.Data.size();
    }
  struct Caller {
    const ExceptionFunction *Owner = nullptr;
    std::map<va_t, va_t> Sites;
  };
  std::map<va_t, Caller> Pending;
  std::set<va_t> Rejected;
  size_t Bytes = ::neverd::limits::pipeline::kSourceCallerFrameBytes;
  for (const auto &Site : findX64DirectBranchSites(Img, Targets)) {
    const auto *Owner = Img.ExceptionMetadata.findFunction(Site.Opcode);
    if (!Site.Call || !Owner ||
        Owner->Encoding != ExceptionEncoding::DwarfFDE ||
        Owner->ParseStatus != ExceptionParseStatus::Complete ||
        !Owner->CodeRange.contains(Site.Opcode) ||
        (Owner->FunctionEntry &&
         Owner->FunctionEntry != Owner->CodeRange.Begin)) {
      Rejected.insert(Site.Target);
      continue;
    }
    const auto Range = Owner->CodeRange;
    auto [It, Fresh] = Pending.try_emplace(Range.Begin);
    if (Fresh) {
      if (Pending.size() > ::neverd::limits::pipeline::kSourceCallerFrames ||
          Range.End - Range.Begin > Bytes ||
          Img.hasBytePatchIn(Range.Begin, Range.End - Range.Begin))
        return {};
      It->second.Owner = Owner;
      Bytes -= Range.End - Range.Begin;
    }
    if (It->second.Owner != Owner ||
        !It->second.Sites.emplace(Site.Opcode, Site.Target).second)
      Rejected.insert(Site.Target);
  }
  if (Pending.empty())
    return {};
  // Do not choose a calling frame from overlapping unwind records.
  for (const auto &F : Img.ExceptionMetadata.Functions) {
    auto I = Pending.lower_bound(F.CodeRange.Begin);
    if (I != Pending.begin() &&
        std::prev(I)->second.Owner->CodeRange.contains(F.CodeRange.Begin))
      return {};
    if (I != Pending.end() && &F != I->second.Owner &&
        F.CodeRange.contains(I->first))
      return {};
  }
  std::map<va_t, const LowFunc *> Selected;
  for (const LowFunc &F : Bodies)
    if (Pending.count(F.Entry) && !Selected.emplace(F.Entry, &F).second)
      return {};
  Decoder Dec;
  if (!Dec.init(Img))
    return {};
  Dec.readsWholeFunctions();
  CFGBuilder Builder;
  std::set<va_t> Result;
  for (auto &[Owner, Frame] : Pending) {
    auto &Sites = Frame.Sites;
    // An encoded displacement can be data inside another instruction.
    // Require each CALL and target at its real instruction boundary in
    // the recovered owner. Do not infer operands across basic blocks.
    const auto Observe = [&](const LowFunc &F) {
      if (F.AnalysisOnly || !F.hasCompleteInstructionLift())
        return;
      for (const auto &B : F.Blocks) {
        const auto At = Sites.lower_bound(B.StartAddr);
        if (At == Sites.end() || At->first >= B.EndAddr ||
            B.StartAddr < Owner || B.EndAddr > Frame.Owner->CodeRange.End)
          continue;
        scanBlock(Img, Owner, B, {}, nullptr,
                  [&](const LowOp &Op, const FamilyConstants &Constants) {
                    auto Match = Sites.find(Op.Addr);
                    if (Match == Sites.end() || Op.Opcode != NdOp::CALL ||
                        !Op.NumInputs || !Op.Inputs[0].isConst() ||
                        Op.Inputs[0].Offset != Match->second)
                      return;
                    if (Accept(F, B, Op, Constants))
                      Result.insert(Match->second);
                    else
                      Rejected.insert(Match->second);
                    Sites.erase(Match);
                  });
      }
    };
    if (const auto It = Selected.find(Owner); It != Selected.end())
      Observe(*It->second);
    else
      Observe(Builder.buildIntegerFrameProof(Img, Dec, Owner, ""));
    for (const auto &[Site, Callee] : Sites)
      Rejected.insert(Callee);
  }
  for (va_t Callee : Rejected)
    Result.erase(Callee);
  return Result;
}

// Keep this local to the first instruction. Later uses, implicit operands
// and another call would all require more than a fall-through observation.
static bool replacesResult(const LowFunc &F, const LowBlock &B,
                           const LowOp &Call) {
  if (!B.ExceptionalSuccs.empty())
    return false;
  llvm::ArrayRef<LowOp> Next =
      llvm::ArrayRef(B.Ops).drop_front(&Call - B.Ops.data() + 1);
  if (Next.empty() && B.Succs.size() == 1) {
    const int Id = B.Succs.front();
    if (static_cast<unsigned>(Id) >= F.Blocks.size() ||
        F.Blocks[Id].StartAddr != B.EndAddr)
      return false;
    Next = F.Blocks[Id].Ops;
  }
  for (const auto &Op : Next) {
    if (Op.Addr <= Call.Addr || Op.Addr != Next.front().Addr)
      return false;
    switch (Op.Opcode) {
    case NdOp::COPY:
    case NdOp::LOAD:
    case NdOp::INT_ZEXT:
    case NdOp::INT_SEXT:
    case NdOp::INT_ADD:
      break;
    default:
      return false;
    }
    for (unsigned I = 0; I < Op.NumInputs; ++I)
      if (Op.Inputs[I].isReg() &&
          gprFamilyOf(Arch::X64, Op.Inputs[I].Offset) == x86reg::RAX / 8)
        return false;
    if (Op.Output.isReg() && Op.Output.Offset == x86reg::RAX)
      // EAX writes zero the whole upper half too.
      return Op.Output.Size == 4 || Op.Output.Size == 8;
  }
  return false;
}

// A simple epilogue hands the entire register on without inspecting it. Do
// not step over another call, a conditional edge, or unknown effects.
static bool handsBackResult(const LowFunc &F, const LowBlock &B,
                            const LowOp &Call) {
  const LowBlock *Block = &B;
  auto Rest = llvm::ArrayRef(B.Ops).drop_front(&Call - B.Ops.data() + 1);
  if (!B.ExceptionalSuccs.empty())
    return false;
  if (Rest.empty() && B.Succs.size() == 1) {
    if (static_cast<unsigned>(B.Succs.front()) >= F.Blocks.size())
      return false;
    Block = &F.Blocks[B.Succs.front()];
    if (Block->StartAddr != B.EndAddr)
      return false;
    Rest = Block->Ops;
  }
  if (!Block->Succs.empty() || !Block->ExceptionalSuccs.empty() ||
      Rest.empty() || Rest.back().Opcode != NdOp::RETURN ||
      Rest.back().NumInputs != 1 || !Rest.back().Inputs[0].isReg() ||
      Rest.back().Inputs[0].Offset != x86reg::RAX ||
      Rest.back().Inputs[0].Size != 8)
    return false;
  for (const auto &Op : Rest.drop_back()) {
    if (Op.Addr <= Call.Addr)
      return false;
    switch (Op.Opcode) {
    case NdOp::NOP:
    case NdOp::COPY:
    case NdOp::INT_ADD:
    case NdOp::LOAD:
      break;
    default:
      return false;
    }
    const auto Frame = [](const NdVar &V) {
      return !V.isReg() || (V.Size == 8 && (V.Offset == x86reg::RSP ||
                                            V.Offset == x86reg::RBP));
    };
    if (!Frame(Op.Output))
      return false;
    for (unsigned I = 0; I < Op.NumInputs; ++I)
      if (!Frame(Op.Inputs[I]))
        return false;
  }
  return true;
}

std::set<va_t> overwrittenDirectResults(const BinaryImage &Img,
                                        const PipelineResult &Result,
                                        const std::set<va_t> &Targets,
                                        const std::set<va_t> &LoopBounds) {
  const auto &Bodies = Result.LowFuncs;
  std::map<va_t, std::set<va_t>> Forwarded;
  std::set<va_t> Parents;
  auto Dropped = observeDirectCalls(
      Img, Bodies, Targets,
      [&](const LowFunc &F, const LowBlock &B, const LowOp &Op,
          const FamilyConstants &) {
        if (replacesResult(F, B, Op))
          return true;
        if (!LoopBounds.contains(Op.Inputs[0].Offset) || F.Entry == Img.Entry ||
            Img.findExportAt(F.Entry) || Img.functionHasBytePatch(F.Entry) ||
            Result.CallUserPrototypes.count(F.Entry) ||
            Result.CallPrototypeArguments.count(F.Entry) ||
            !handsBackResult(F, B, Op))
          return false;
        Parents.insert(F.Entry);
        Forwarded[Op.Inputs[0].Offset].insert(F.Entry);
        return true;
      });
  if (!Parents.empty()) {
    // An observed address use of the wrapper invalidates the same
    // inference as one of the callee. Do not infer through a second wrapper.
    for (const auto &F : Result.MedFuncs)
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          for (unsigned I = Op.Opcode == NdOp::CALL; I < Op.NumInputs; ++I)
            if (Op.Inputs[I].isConst())
              Parents.erase(Op.Inputs[I].ConstVal);
    auto Dead = observeDirectCalls(
        Img, Bodies, Parents,
        [](const LowFunc &F, const LowBlock &B, const LowOp &Op,
           const FamilyConstants &) { return replacesResult(F, B, Op); });
    for (const auto &[Entry, Via] : Forwarded)
      if (!llvm::all_of(Via,
                        [&](va_t Wrapper) { return Dead.contains(Wrapper); }))
        Dropped.erase(Entry);
  }
  return Dropped;
}

std::set<va_t> observeX64CallerFrames(
    const BinaryImage &Img, const PipelineResult &Result,
    const std::set<va_t> &Targets,
    llvm::function_ref<bool(const LowFunc &, const LowBlock &, const LowOp &)>
        Accept) {
  return observeDirectCalls(
      Img, Result.LowFuncs, Targets,
      [&](const LowFunc &F, const LowBlock &B, const LowOp &Call,
          const FamilyConstants &) { return Accept(F, B, Call); });
}

ObservedArguments observeDirectArguments(const BinaryImage &Img,
                                         const std::vector<LowFunc> &Bodies,
                                         const std::set<va_t> &Targets) {
  ObservedArguments Observed;
  auto Complete = observeDirectCalls(
      Img, Bodies, Targets,
      [&](const LowFunc &, const LowBlock &, const LowOp &Op,
          const FamilyConstants &Constants) {
        auto &Values = Observed[Op.Inputs[0].Offset].emplace_back();
        for (uint64_t Reg : getTargetRegInfo(Img.Arch).IntParamRegs)
          if (auto Key = formatRegister(Img.Arch, Reg))
            if (const auto It = Constants.find(*Key);
                It != Constants.end() && It->second.size() == 1)
              Values.emplace(Reg, *It->second.begin());
        return true;
      });
  std::erase_if(Observed, [&](const auto &Pair) {
    return !Complete.contains(Pair.first);
  });
  return Observed;
}

void projectSelectedLogFormats(const BinaryImage &Image, MedFunc &F) {
  if (F.SkippedSSA || !F.CompleteLiftCoverage || Image.IsRelocatable ||
      Image.functionHasBytePatch(F.Entry))
    return;
  std::optional<int> Next;
  std::map<std::pair<int, int>, MedCallInfo *> Calls;
  for (auto &Block : F.Blocks) {
    MedValueMap<const MedOp *> Choices;
    std::vector<std::pair<size_t, MedOp>> Before;
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      auto &Call = Block.Ops[I];
      if (Call.Dead)
        continue;
      if (Call.Opcode == NdOp::SELECT && Call.NumInputs == 3 &&
          Call.Inputs.size() >= Call.NumInputs &&
          Call.Output.Size == Image.getPointerSize() &&
          Call.Inputs[1].isConst() && Call.Inputs[2].isConst()) {
        Choices.try_emplace(medValueKey(Call.Output), &Call);
        continue;
      }
      if (Choices.empty() || Call.Opcode != NdOp::CALL ||
          !Call.ExactArguments || !Call.NumInputs ||
          Call.NumInputs > 1 + limits::kMaxBoundSourceCallArgs ||
          Call.NumInputs > Call.Inputs.size() || !Call.Inputs[0].isConst() ||
          Call.SourceCallHint || Call.IntegerCallSignature ||
          Call.ScalarCallSignature)
        continue;
      const auto *Log = x86LinuxLogger(&Image, Call.Inputs[0].ConstVal);
      if (!Log || !Log->FixedCount || Log->FixedCount >= Call.NumInputs ||
          !(Call.ExactPointerInputs & (uint64_t{1} << Log->formatIndex())))
        continue;
      const unsigned Format = 1 + Log->formatIndex();
      const MedVar Word = Call.Inputs[Format];
      if (Word.isConst() || Word.Size != Image.getPointerSize())
        continue;
      const auto *Choice = Choices.lookup(medValueKey(Word));
      if (!Choice || Word != Choice->Output)
        continue;
      const auto Types =
          [&](const MedVar &V) -> std::optional<std::vector<TypeRef>> {
        if (V.Size != Word.Size || V.AddressOwnerVA != InvalidVA ||
            V.Provenance != ConstantAddressProvenance::Unknown)
          return std::nullopt;
        auto Units = constantFormat(Image, V.ConstVal, true);
        if (!Units)
          return std::nullopt;
        return linuxFormatArgumentTypes(*Units, Word.Size, Log->Scan);
      };
      const auto Left = Types(Choice->Inputs[1]),
                 Right = Types(Choice->Inputs[2]);
      if (!Left || !Right || Left->size() != Right->size() ||
          Left->size() + Log->FixedCount + 1 != Call.NumInputs)
        continue;
      if (!Next) {
        Next = med_calling_conv_detail::nextValueId(F);
        for (auto &CI : F.CallInfos)
          Calls.emplace(std::make_pair(CI.BlockId, CI.OpIdx), &CI);
      }
      auto It = Calls.find({Block.Id, I});
      auto *CI = It == Calls.end() ? nullptr : It->second;
      if (CI &&
          !std::equal(CI->Args.begin(), CI->Args.end(), Call.Inputs.begin() + 1,
                      Call.Inputs.begin() + Call.NumInputs,
                      [](const MedVar &A, const MedVar &B) {
                        return A == B && A.Size == B.Size;
                      }))
        continue;
      selectLogOperands(*Log, *Choice, *Left, *Right, Call, CI, *Next, I,
                        Before);
    }
    if (Before.empty())
      continue;
    // Move the block once and retain the index of every later call.
    std::vector<MedOp> Ops;
    Ops.reserve(Block.Ops.size() + Before.size());
    auto At = Before.begin();
    for (size_t I = 0; I < Block.Ops.size(); ++I) {
      while (At != Before.end() && At->first == I) {
        Ops.push_back(std::move(At->second));
        ++At;
      }
      if (auto It = Calls.find({Block.Id, I}); It != Calls.end())
        It->second->OpIdx = Ops.size();
      Ops.push_back(std::move(Block.Ops[I]));
    }
    Block.Ops = std::move(Ops);
  }
}

void collectFormattedCalls(const BinaryImage &Img, const LowFunc &F,
                           std::map<va_t, FormattedCall> &Calls,
                           std::vector<SharedFormattedCall> *Shared) {
  // The function's other roots, its landing pads among them: each begins a
  // block, or their positions say nothing a block view can use.
  std::set<va_t> Roots;
  for (const std::set<va_t> *Each :
       {&F.ModuleAnalysisRoots, &F.OrdinaryModuleAnalysisRoots})
    for (const va_t Root : *Each)
      if (Root != F.Entry)
        Roots.insert(Root);
  // Every function of a run comes here: one without other roots, as most
  // are, needs no index of where its blocks begin.
  bool AtBlocks = true;
  if (!Roots.empty()) {
    std::vector<va_t> Starts;
    Starts.reserve(F.Blocks.size());
    for (const LowBlock &Block : F.Blocks)
      Starts.push_back(Block.StartAddr);
    llvm::sort(Starts);
    AtBlocks = llvm::all_of(Roots, [&](va_t Root) {
      return std::binary_search(Starts.begin(), Starts.end(), Root);
    });
  }
  collectFormattedCalls(Img, F.Blocks, Calls, !Roots.empty(),
                        AtBlocks ? &Roots : nullptr, Shared);
}

void collectFormattedCalls(const BinaryImage &Img,
                           llvm::ArrayRef<LowBlock> Blocks,
                           std::map<va_t, FormattedCall> &Calls,
                           bool HasIndependentRoots,
                           const std::set<va_t> *Roots,
                           std::vector<SharedFormattedCall> *Shared) {
  const CallArgumentConvention *Convention =
      callArgumentConvention(Img.Arch, Img.abiFormat());
  if (!Convention || !Convention->FormattedCallArguments || Blocks.empty())
    return;
  // A call that paths setting different formats share passes the one its
  // path set: each must name the arguments in the same locations, and an
  // argument carries an address only where every format says so.
  const auto Describe =
      [&](const PrintfCallee &Callee, const std::set<uint64_t> &Formats,
          std::optional<uint8_t> VectorCount) -> std::optional<FormattedCall> {
    std::optional<FormattedCall> Bound;
    for (const uint64_t Format : Formats) {
      std::optional<FormattedCall> Each =
          formattedCall(Img, Callee, Format, VectorCount);
      if (!Each || (Bound && !joinCarriers(*Bound, *Each)))
        return std::nullopt;
      if (!Bound)
        Bound = std::move(Each);
    }
    return Bound;
  };
  const auto Bind = [&](const LowOp &Call, const PrintfCallee &Callee,
                        const std::set<uint64_t> &Formats,
                        std::optional<uint8_t> VectorCount) {
    if (std::optional<FormattedCall> Bound =
            Describe(Callee, Formats, VectorCount))
      Calls.emplace(Call.Addr, std::move(*Bound));
  };
  const va_t Caller = Blocks.front().StartAddr;
  // A format the call's block sets binds there.
  bool Unknown = false;
  for (const LowBlock &Block : Blocks)
    scanBlock(Img, Caller, Block, {},
              [&](const LowOp &Call, const PrintfCallee &Callee,
                  const std::set<uint64_t> *Formats,
                  std::optional<uint8_t> VectorCount) {
                if (Formats)
                  Bind(Call, Callee, *Formats, VectorCount);
                Unknown |= !Formats;
              });
  // Block views retain only the presence of extra roots, not each root's
  // position. Keep those bodies block-local until every entry can be seeded.
  if (!Unknown || (HasIndependentRoots && !Roots))
    return;
  // A format the block begins with is one its predecessors all leave, a few
  // at most where they leave different ones.  The function's entry, an
  // exception's landing pad and each other root begin with nothing known.
  std::map<int, size_t> IndexOf;
  for (size_t I = 0; I < Blocks.size(); ++I)
    IndexOf.emplace(Blocks[I].Id, I);
  std::vector<std::optional<FamilyConstants>> Out(Blocks.size());
  // Whether \p Edge unwinds from the call that ends its block
  // (unwindsFromBlockEndCall).
  const auto UnwindsFromBlockEnd = [&](const ExceptionalEdge &Edge) {
    const auto It = IndexOf.find(Edge.BlockId);
    return It != IndexOf.end() &&
           unwindsFromBlockEndCall(Blocks[It->second], Edge);
  };
  // None for a block no predecessor of which is scanned yet: it joins once
  // one is, so a loop's header sees what its back edge leaves.
  const auto In = [&](size_t Index) -> std::optional<FamilyConstants> {
    const LowBlock &Block = Blocks[Index];
    FamilyConstants Joined;
    // An exception's landing pad begins with what the calls that unwind
    // into it leave in the registers the convention preserves, as each of
    // them ends its block; the function's entry and each other root begin
    // with nothing known.
    const bool Pad = !Block.ExceptionalPreds.empty();
    if (Index == 0 || (Block.Preds.empty() && !Pad) ||
        (Pad && !llvm::all_of(Block.ExceptionalPreds, UnwindsFromBlockEnd)) ||
        (!Pad && Roots && Roots->count(Block.StartAddr)))
      return Joined;
    std::vector<int> From = Block.Preds;
    for (const ExceptionalEdge &Edge : Block.ExceptionalPreds)
      From.push_back(Edge.BlockId);
    bool First = true;
    for (const int Pred : From) {
      const auto It = IndexOf.find(Pred);
      if (It == IndexOf.end())
        return FamilyConstants{};
      // A predecessor not yet scanned joins in a later round.
      if (!Out[It->second])
        continue;
      const FamilyConstants &Leaves = *Out[It->second];
      if (First) {
        Joined = Leaves;
        First = false;
        continue;
      }
      for (auto J = Joined.begin(); J != Joined.end();) {
        const auto L = Leaves.find(J->first);
        if (L != Leaves.end())
          J->second.insert(L->second.begin(), L->second.end());
        if (L == Leaves.end() ||
            J->second.size() >
                ::neverd::limits::pipeline::
                    kPipelineFormattedCallsMaxJoinedFormatConstants)
          J = Joined.erase(J);
        else
          ++J;
      }
    }
    if (First)
      return std::nullopt;
    if (Pad)
      std::erase_if(Joined, [&](const auto &Entry) {
        return !familySurvivesCalls(Img, familyOfKey(Entry.first));
      });
    return Joined;
  };
  bool Stable = false;
  for (size_t Round = 0;
       Round < ::neverd::limits::pipeline::
                   kPipelineFormattedCallsMaxFormatJoinRounds &&
       !Stable;
       ++Round) {
    Stable = true;
    for (size_t I = 0; I < Blocks.size(); ++I) {
      const std::optional<FamilyConstants> Begins = In(I);
      if (!Begins)
        continue;
      FamilyConstants Leaves = scanBlock(Img, Caller, Blocks[I], *Begins);
      if (!Out[I] || *Out[I] != Leaves) {
        Out[I] = std::move(Leaves);
        Stable = false;
      }
    }
    // A block none of whose predecessors any root reaches, as one only a
    // cycle no edge enters leads to, may still be entered with anything: it
    // begins with nothing known, and the join goes on.
    if (Stable)
      for (size_t I = 0; I < Blocks.size(); ++I)
        if (!Out[I]) {
          Out[I] = scanBlock(Img, Caller, Blocks[I], {});
          Stable = false;
        }
  }
  if (!Stable)
    return;
  for (size_t I = 0; I < Blocks.size(); ++I) {
    const LowBlock &Block = Blocks[I];
    const LowOp *Unbound = nullptr;
    scanBlock(Img, Caller, Block, In(I).value_or(FamilyConstants{}),
              [&](const LowOp &Call, const PrintfCallee &Callee,
                  const std::set<uint64_t> *Formats,
                  std::optional<uint8_t> VectorCount) {
                if (Formats && !Calls.count(Call.Addr))
                  Bind(Call, Callee, *Formats, VectorCount);
                if (!Unbound && !Callee.KernelLog && !Calls.count(Call.Addr))
                  Unbound = &Call;
              });
    if (!Shared || !Unbound || (Roots && Roots->count(Block.StartAddr)))
      continue;
    // What the call passes when \p Pred leads to it.
    const auto PassedFrom = [&](int Pred) -> std::optional<FormattedCall> {
      const auto It = IndexOf.find(Pred);
      if (It == IndexOf.end() || !Out[It->second])
        return std::nullopt;
      std::optional<FormattedCall> Passed;
      scanBlock(Img, Caller, Block, *Out[It->second],
                [&](const LowOp &Call, const PrintfCallee &Callee,
                    const std::set<uint64_t> *Formats,
                    std::optional<uint8_t> VectorCount) {
                  if (&Call == Unbound && Formats)
                    Passed = Describe(Callee, *Formats, VectorCount);
                });
      return Passed;
    };
    if (auto Call =
            shareFormattedCall(Blocks, IndexOf, I, *Unbound, PassedFrom))
      Shared->push_back(std::move(*Call));
  }
}

namespace {

/// Splits block \p At of \p F before its operation \p Op, which begins an
/// instruction: the block keeps its start, and what follows is the next one.
/// A block's id is its index, so every later block moves up by one.
void splitLowBlock(LowFunc &F, size_t At, size_t Op) {
  const int Head = F.Blocks[At].Id;
  const auto Shift = [Head](int &Id) { Id += Id > Head; };
  for (LowBlock &Block : F.Blocks) {
    Shift(Block.Id);
    for (std::vector<int> *Edges : {&Block.Succs, &Block.Preds})
      llvm::for_each(*Edges, Shift);
    for (std::vector<ExceptionalEdge> *Edges :
         {&Block.ExceptionalSuccs, &Block.ExceptionalPreds})
      for (ExceptionalEdge &Edge : *Edges)
        Shift(Edge.BlockId);
  }
  LowBlock &First = F.Blocks[At];
  LowBlock Rest;
  Rest.Id = Head + 1;
  Rest.StartAddr = First.Ops[Op].Addr;
  Rest.EndAddr = std::exchange(First.EndAddr, Rest.StartAddr);
  Rest.Ops.assign(First.Ops.begin() + Op, First.Ops.end());
  First.Ops.erase(First.Ops.begin() + Op, First.Ops.end());
  const auto Moved = llvm::find_if(
      First.InstructionBoundaries,
      [&](const LowInstructionBoundary &B) { return B.FirstOp >= Op; });
  Rest.InstructionBoundaries.assign(Moved, First.InstructionBoundaries.end());
  First.InstructionBoundaries.erase(Moved, First.InstructionBoundaries.end());
  for (LowInstructionBoundary &Boundary : Rest.InstructionBoundaries)
    Boundary.FirstOp -= Op;
  Rest.Succs = std::exchange(First.Succs, {Rest.Id});
  Rest.Preds = {Head};
  for (LowBlock &Block : F.Blocks)
    if (llvm::is_contained(Rest.Succs, Block.Id))
      llvm::replace(Block.Preds, Head, Rest.Id);
  F.Blocks.insert(F.Blocks.begin() + At + 1, std::move(Rest));
}

} // namespace

std::optional<LowFunc>
projectSharedFormattedCalls(const LowFunc &Source,
                            llvm::ArrayRef<SharedFormattedCall> Shared,
                            std::map<va_t, FormattedCall> &Calls) {
  for (size_t I = 0; I < Source.Blocks.size(); ++I)
    if (Source.Blocks[I].Id != static_cast<int>(I))
      return std::nullopt;
  LowFunc F = Source;
  bool Changed = false;
  for (const SharedFormattedCall &Call : Shared) {
    // The block that makes the call, and the end of the call's instruction.
    size_t At = 0, End = 0;
    for (; At < F.Blocks.size() && !End; ++At)
      for (size_t I = 0; I < F.Blocks[At].Ops.size() && !End; ++I)
        if (const LowOp &Op = F.Blocks[At].Ops[I];
            Op.Addr == Call.Call &&
            (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)) {
          End = I + 1;
          while (End < F.Blocks[At].Ops.size() &&
                 F.Blocks[At].Ops[End].Addr == Call.Call)
            ++End;
        }
    if (!End)
      continue;
    --At;
    if (End < F.Blocks[At].Ops.size())
      splitLowBlock(F, At, End);
    LowBlock &Tail = F.Blocks[At];
    if (Tail.Succs.size() > 1)
      continue;
    LowBlock *After = Tail.Succs.empty() ? nullptr : &F.Blocks[Tail.Succs[0]];
    for (const auto &[Jump, Passed] : Call.Copies) {
      const auto From = llvm::find_if(F.Blocks, [&](const LowBlock &Block) {
        return !Block.Ops.empty() && Block.Ops.back().Addr == Jump &&
               Block.Succs == std::vector<int>{Tail.Id};
      });
      if (From == F.Blocks.end() || From->Ops.back().Opcode != NdOp::BRANCH)
        continue;
      // The path's block runs its own copy of the shared operations in place
      // of the jump to them. They take the jump's address, which no other
      // operation has: a label or a call site of the shared block names the
      // shared block alone.
      LowOp Leave = From->Ops.back();
      From->Ops.pop_back();
      const size_t First = From->Ops.size();
      int Seq = 0;
      for (LowOp Op : Tail.Ops) {
        Op.Addr = Jump;
        Op.Seq = Seq++;
        From->Ops.push_back(std::move(Op));
      }
      if (!From->InstructionBoundaries.empty()) {
        LowInstructionBoundary Left = From->InstructionBoundaries.back();
        From->InstructionBoundaries.pop_back();
        for (LowInstructionBoundary Boundary : Tail.InstructionBoundaries) {
          Boundary.Address = Jump;
          Boundary.FirstOp += First;
          From->InstructionBoundaries.push_back(std::move(Boundary));
        }
        if (After) {
          Left.FirstOp = From->Ops.size();
          Left.OpCount = 1;
          Left.Immediate = After->StartAddr;
          From->InstructionBoundaries.push_back(std::move(Left));
        }
      }
      llvm::erase(Tail.Preds, From->Id);
      From->Succs.clear();
      if (After) {
        Leave.Inputs[0].Offset = After->StartAddr;
        Leave.Seq = Seq;
        From->Ops.push_back(std::move(Leave));
        From->Succs = {After->Id};
        After->Preds.push_back(From->Id);
      }
      Calls.insert_or_assign(Jump, Passed);
      Changed = true;
    }
    if (Call.Kept)
      Calls.insert_or_assign(Call.Call, *Call.Kept);
  }
  if (!Changed)
    return std::nullopt;
  return F;
}

} // namespace neverd::pipeline_detail
