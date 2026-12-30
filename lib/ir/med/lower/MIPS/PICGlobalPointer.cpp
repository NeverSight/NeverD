//===- PICGlobalPointer.cpp - MIPS PIC entry GP projection ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "PICGlobalPointer.h"

#include "neverd/ir/FloatingCallArguments.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/ImportCallee.h"
#include "neverd/ir/low/MIPS/MIPSPICGlobalPointer.h"
#include "neverd/ir/med/LowToMedError.h"
#include "neverd/libc/LibCArityPrototype.h"
#include "neverd/libc/LibCLibintl.h"
#include "neverd/libc/LibCNoWrite.h"
#include "neverd/libc/LibCVariant.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/SmallVector.h"

#include <algorithm>

namespace neverd {
namespace {

// A declaration can supersede the library's argument count or widths.
// Only the original carriers justify using the library contract.
std::optional<FunctionSym>
matchingGNUPrototype(const BinaryImage &Image, const Import &Bound,
                     const FloatingCallArguments &Signature) {
  auto Prototype = libc::gnuImportPrototype(
      Bound.Name, libc::libcVariantOf(Image), Image.Arch);
  if (!Prototype)
    return std::nullopt;
  llvm::SmallVector<TypeRef, 4> Parameters;
  for (const auto &Param : Prototype->Params)
    Parameters.push_back(Param.second);
  if (floatingCallArguments(Image.Arch, Image.abiFormat(),
                            Prototype->ReturnType, Parameters) != Signature)
    return std::nullopt;
  return Prototype;
}

// These fixed o32 calls take only register arguments and cannot write
// through a caller-supplied pointer. They may still write their home area.
bool preservesO32Frame(
    const BinaryImage &Image, va_t Slot,
    llvm::function_ref<const FloatingCallArguments *(va_t)> OriginalSignature) {
  const auto *Signature = OriginalSignature(Slot);
  const auto *Bound = Image.findImportAt(Slot);
  if (!Signature || !Bound || Bound->IATAddr != Slot ||
      importCalleeName(Image, Slot) != Bound->Name)
    return false;
  const auto &Name = Bound->Name;
  // The scalar queries may set errno. None receives a caller address.
  if (!libc::writesNoMemory(Name) && Name != "getpid" && Name != "getppid" &&
      Name != "getpgrp" && Name != "sysconf" && Name != "isatty" &&
      Name != "__ctype_get_mb_cur_max" &&
      !libc::isGNUThreadStorageAccessor(Name))
    return false;
  return matchingGNUPrototype(Image, *Bound, *Signature).has_value() &&
         std::ranges::all_of(Signature->Scalars, [](const auto &Arg) {
           return Arg.Kind == SourceABICarrierKind::IntegerRegister;
         });
}

} // namespace

std::optional<LowFunc> projectMIPSPICGlobalPointer(
    const LowFunc &Function, const BinaryImage &Image,
    llvm::function_ref<bool(va_t)> StaticSlot,
    llvm::function_ref<const FloatingCallArguments *(va_t)> OriginalSignature,
    llvm::function_ref<void(int, size_t, va_t)> RecordCall) {
  const auto PreservesFrame = [&](va_t Slot) {
    return preservesO32Frame(Image, Slot, OriginalSignature);
  };
  llvm::function_ref<bool(va_t)> Frame = nullptr;
  if (OriginalSignature)
    Frame = PreservesFrame;
  const auto Select = [&](va_t Slot, bool) { return StaticSlot(Slot); };
  llvm::function_ref<bool(va_t, bool)> Typed = nullptr;
  if (StaticSlot)
    Typed = Select;
  std::optional<LowFunc> Projected;
  if (mips::analyzePICGlobalPointer(Function, Image, Typed, Frame, RecordCall,
                                    &Projected) ==
      mips::PICStatus::UnmappedGOTPage)
    throw LowToMedConversionError(
        "MIPS static GOT page load requires a relocatable page and offset");
  return Projected;
}

static const Import *originalImport(const BinaryImage &Image, va_t Entry,
                                    va_t Target,
                                    const std::map<va_t, va_t> *Sources,
                                    const std::set<va_t> *Overrides) {
  if (!Image.isELF() || Image.IsRelocatable ||
      Image.functionHasBytePatch(Entry) ||
      importOwnRoutine(Image, Sources, Target))
    return nullptr;
  const Import *Bound = Image.findImportAt(Target);
  if (!Bound)
    Bound = Image.findImportStubAt(Target);
  if (!Bound || !Bound->IATAddr ||
      Image.hasBytePatchIn(Bound->IATAddr, Image.getPointerSize()) ||
      (Overrides &&
       (Overrides->contains(Target) || Overrides->contains(Bound->IATAddr))) ||
      importCalleeName(Image, Target) != Bound->Name)
    return nullptr;
  return Bound;
}

static std::optional<unsigned>
mipsImportedGPRCount(const BinaryImage &Image, va_t Entry, va_t Slot,
                     const FloatingCallArguments &Signature) {
  const auto *Bound = originalImport(Image, Entry, Slot, nullptr, nullptr);
  if (!Bound || Bound->IATAddr != Slot || Signature.FixedCount)
    return std::nullopt;
  const auto Prototype = matchingGNUPrototype(Image, *Bound, Signature);
  if (!Prototype || Prototype->IsVariadic ||
      Prototype->Params.size() != Signature.Scalars.size())
    return std::nullopt;
  const auto Regs =
      getTargetRegInfo(Image.Arch).integerParamRegs(Image.abiFormat());
  unsigned Count = 0;
  for (const auto &P : Signature.Scalars) {
    if (Count >= Regs.size() ||
        P.Kind != SourceABICarrierKind::IntegerRegister ||
        P.Register != Regs[Count])
      return std::nullopt;
    ++Count;
  }
  return Count;
}

llvm::DenseMap<const LowOp *, unsigned> mipsImportedGPRCounts(
    const LowFunc &Low, const BinaryImage &Image,
    llvm::function_ref<const FloatingCallArguments *(va_t)> OriginalSignature) {
  llvm::DenseMap<const LowOp *, unsigned> Reads;
  if (!OriginalSignature || Image.Imports.empty() || !Image.MIPS ||
      !Image.MIPS->PICGP)
    return Reads;
  // An earlier store or call may have replaced a writable slot.
  const auto Select = [&](va_t Slot, bool OnlyFrameWrites) {
    return (OnlyFrameWrites ||
            Image.readOnlyAfterRelocations(Slot, Image.getPointerSize())) &&
           Image.findImportAt(Slot);
  };
  const auto Record = [&](int Id, size_t Index, va_t Slot) {
    const auto *Signature = OriginalSignature(Slot);
    if (!Signature)
      return;
    if (auto Count = mipsImportedGPRCount(Image, Low.Entry, Slot, *Signature))
      Reads.try_emplace(&Low.Blocks[Id].Ops[Index], *Count);
  };
  if (mips::analyzePICGlobalPointer(Low, Image, Select, nullptr, Record) !=
      mips::PICStatus::OK)
    Reads.clear();
  return Reads;
}

std::optional<MIPSImportedBuffer>
mipsImportedBuffer(const BinaryImage &Image, va_t Entry, va_t Target,
                   uint32_t CallSiteId, const FloatingCallArguments &Signature,
                   const std::map<va_t, va_t> *Sources,
                   const std::set<va_t> *Overrides) {
  const auto *Bound = originalImport(Image, Entry, Target, Sources, Overrides);
  if (!Bound)
    return std::nullopt;
  const auto &Name = Bound->Name;
  const bool Mask = Name == "sigprocmask" || Name == "pthread_sigmask";
  if (!Mask && Name != "sigemptyset" && Name != "sigfillset" &&
      Name != "sigpending" && Name != "sigaddset" && Name != "sigdelset" &&
      Name != "sigismember")
    return std::nullopt;
  if (!matchingGNUPrototype(Image, *Bound, Signature))
    return std::nullopt;
  // The GNU user-space sigset_t is 1024 bits of unsigned long words on
  // o32, n32 and n64. The smaller kernel mask is not the caller's object.
  constexpr uint16_t SignalSetBytes = 128;
  const auto Alignment = static_cast<uint16_t>(Image.getPointerSize());
  if (Mask)
    return MIPSImportedBuffer{CallSiteId, 2, 2, 3, SignalSetBytes, Alignment};
  const uint8_t Writable = Name == "sigismember" ? 0 : 1;
  return MIPSImportedBuffer{CallSiteId,     1,        1, Writable,
                            SignalSetBytes, Alignment};
}

std::optional<MIPSImportedPointer::Kind>
mipsImportedPointerOrigin(const BinaryImage &Image, va_t Entry, va_t Target,
                          const FloatingCallArguments &Signature,
                          const std::map<va_t, va_t> *Sources,
                          const std::set<va_t> *Overrides) {
  const auto *Bound = originalImport(Image, Entry, Target, Sources, Overrides);
  if (!Bound)
    return std::nullopt;
  const auto Prototype = matchingGNUPrototype(Image, *Bound, Signature);
  if (!Prototype)
    return std::nullopt;
  if (Prototype->ReturnedParameter == 0)
    return MIPSImportedPointer::Destination;
  if (libc::libintlFormatArguments(Bound->Name))
    return MIPSImportedPointer::Message;
  if (libc::byteSearchArguments(Bound->Name))
    return MIPSImportedPointer::Match;
  if (libc::isGNUThreadStorageAccessor(Bound->Name))
    return MIPSImportedPointer::LibraryStorage;
  if (libc::isStandardAllocation(Bound->Name))
    return MIPSImportedPointer::Allocation;
  return std::nullopt;
}

} // namespace neverd
