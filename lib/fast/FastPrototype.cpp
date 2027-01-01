//===- FastPrototype.cpp - What is stated of functions --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "FastPrototype.h"

#include "FastKeys.h"

#include "neverd/fast/Limits.h"
#include "neverd/ir/AArch64/LinuxRoutineSignature.h"
#include "neverd/ir/SourceParameterPlacement.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/AArch64/AArch64SVEState.h"
#include "neverd/libc/LibCArityPrototype.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ELF/MIPSInstructionRelocation.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/bit.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <limits>
#include <string_view>
#include <utility>

using namespace neverd;
using namespace neverd::fast;

namespace {
using Place = StatedArgument::Place;
using Returned = StatedFunction::Result;

/// Whether \p Type is a record a register of \p Word bytes can hold.
bool isSmallRecord(const NdType &Type, unsigned Word) {
  return Type.Kind == NdTypeKind::Struct && !Type.IsEnum && Type.Size <= Word &&
         llvm::isPowerOf2_32(Type.Size);
}

/// What a function that returns \p Type leaves, where its caller keeps no
/// room for it.
std::pair<Returned, unsigned> returned(Arch A, BinaryFormat F,
                                       const TypeRef &Type, unsigned Word) {
  if (!Type)
    return {Returned::Unknown, 0};
  const unsigned Bytes = Type->Size;
  switch (Type->Kind) {
  case NdTypeKind::Void:
    return {Returned::Nothing, 0};
  case NdTypeKind::Float:
    if (Bytes == sizeof(float) || Bytes == sizeof(double))
      return {Returned::Floating, Bytes};
    break;
  case NdTypeKind::Int:
  case NdTypeKind::Ptr:
    if (Bytes && Bytes <= Word)
      return {Returned::Integer, Bytes};
    break;
  case NdTypeKind::Struct:
    if (Type->IsEnum && Bytes && Bytes <= Word)
      return {Returned::Integer, Bytes};
    // Other conventions pick the register by what the record holds.
    if (A == Arch::X64 && F == BinaryFormat::COFF && isSmallRecord(*Type, Word))
      return {Returned::Integer, Bytes};
    break;
  default:
    break;
  }
  return {Returned::Unknown, 0};
}

/// What \p At of a call holds, \p Bytes of an argument. None for a part of a
/// register or a stack word that does not start it.
std::optional<StatedArgument> argumentAt(const SourceABIValueLocation &At,
                                         unsigned Bytes) {
  if (Bytes == 0 || Bytes > std::numeric_limits<uint8_t>::max() ||
      At.RegisterByteOffset != 0)
    return std::nullopt;
  StatedArgument Argument;
  Argument.Bytes = static_cast<uint8_t>(Bytes);
  switch (At.Kind) {
  case SourceABICarrierKind::IntegerRegister:
    Argument.In = Place::IntegerRegister;
    Argument.At = static_cast<uint32_t>(At.RegisterOffset);
    return Argument;
  case SourceABICarrierKind::FloatingRegister:
    Argument.In = Place::FloatingRegister;
    Argument.At = static_cast<uint32_t>(At.RegisterOffset);
    return Argument;
  case SourceABICarrierKind::Stack:
    if (At.EntryStackOffset < 0)
      return std::nullopt;
    Argument.In = Place::Stack;
    Argument.At = static_cast<uint32_t>(At.EntryStackOffset);
    return Argument;
  default:
    return std::nullopt;
  }
}
} // namespace

std::optional<StatedFunction>
fast::statedFunction(Arch A, BinaryFormat F, const TypeRef &Result,
                     llvm::ArrayRef<TypeRef> Parameters, bool Variadic) {
  const auto Placement = placeSourceParameters(A, F, Result, Parameters);
  if (!Placement || Placement->Parameters.size() != Parameters.size())
    return std::nullopt;
  const unsigned Word = getTargetRegInfo(A).PointerSize;
  // The register for the address of a result is apart from the parameters on
  // AArch64: they are placed whether or not it is known to be passed.
  if (A == Arch::AArch64 && !Placement->ResultPointer && Result &&
      Result->Kind == NdTypeKind::Struct && Result->Size > 2 * Word &&
      !aapcs64FloatingAggregate(Result))
    return std::nullopt;
  StatedFunction Function;
  Function.Variadic = Variadic;
  if (Placement->ResultPointer) {
    const auto Room = argumentAt(*Placement->ResultPointer, Word);
    if (!Room)
      return std::nullopt;
    Function.Arguments.push_back(*Room);
  }
  for (size_t I = 0; I < Parameters.size(); ++I)
    for (const SourceParameterPiece &Piece : Placement->Parameters[I]) {
      // What passes in place of a class that may have a copy constructor is
      // its bytes or the address of a copy: the argument is the whole word.
      const bool Whole = !Piece.Indirect &&
                         Parameters[I]->Passing == NdRecordPassing::Microsoft &&
                         isSmallRecord(*Parameters[I], Word);
      const auto Argument =
          argumentAt(Piece.Location, Whole ? Word : Piece.Location.ValueBytes);
      if (!Argument)
        return std::nullopt;
      Function.Arguments.push_back(*Argument);
    }
  std::pair Leaves{Returned::Unknown, 0u};
  if (!Placement->ResultPointer)
    Leaves = returned(A, F, Result, Word);
  else if (A == Arch::X64)
    // Both conventions return the address the caller passed.
    Leaves = {Returned::Integer, Word};
  else if (A == Arch::AArch64)
    Leaves = {Returned::Nothing, 0};
  Function.Returns = Leaves.first;
  Function.ResultBytes = static_cast<uint8_t>(Leaves.second);
  return Function;
}

StatedFunction fast::statedOfBoth(StatedFunction A, StatedFunction B) {
  // One with a variable argument list can take what the other is given.
  if (A.Variadic && !B.Variadic)
    std::swap(A, B);
  llvm::erase_if(A.Arguments, [&](StatedArgument &Argument) {
    const auto *Same = llvm::find_if(B.Arguments, [&](const auto &Other) {
      return Other.In == Argument.In && Other.At == Argument.At;
    });
    if (Same == B.Arguments.end())
      return !B.Variadic || A.Variadic;
    Argument.Pointer &= Same->Pointer && Argument.Bytes == Same->Bytes;
    Argument.Signed &= Same->Signed && Argument.Bytes == Same->Bytes;
    Argument.Bytes = std::max(Argument.Bytes, Same->Bytes);
    if (Argument.Name != Same->Name)
      Argument.Name = {};
    return false;
  });
  if (A.Returns == Returned::Nothing) {
    A.Returns = B.Returns;
    A.ResultBytes = B.ResultBytes;
    A.ResultPointer = B.ResultPointer;
    A.ResultSigned = B.ResultSigned;
  } else if (B.Returns == A.Returns) {
    A.ResultPointer &= B.ResultPointer && A.ResultBytes == B.ResultBytes;
    A.ResultSigned &= B.ResultSigned && A.ResultBytes == B.ResultBytes;
    A.ResultBytes = std::max(A.ResultBytes, B.ResultBytes);
  } else if (B.Returns != Returned::Nothing) {
    A.Returns = Returned::Unknown;
    A.ResultBytes = 0;
    A.ResultPointer = false;
    A.ResultSigned = false;
  }
  return A;
}

// Both batch and bounded reads use the same register projection.
static bool projectScalar(const types::BTFScalarDefinition &D,
                          const IntegerArgumentLayout &Layout,
                          StatedFunction &Function) {
  if (D.Parameters.size() > Layout.Registers.size())
    return false;
  Function.Returns = D.Result.Bytes ? StatedFunction::Result::Integer
                                    : StatedFunction::Result::Nothing;
  Function.ResultBytes = D.Result.Bytes;
  Function.ResultPointer = D.Result.Pointer;
  Function.ResultSigned = D.Result.Signed;
  Function.Arguments.reserve(D.Parameters.size());
  for (const auto &[I, P] : llvm::enumerate(D.Parameters))
    Function.Arguments.push_back({StatedArgument::Place::IntegerRegister,
                                  P.Type.Bytes,
                                  static_cast<uint32_t>(Layout.Registers[I]),
                                  P.Name, P.Type.Pointer, P.Type.Signed});
  return true;
}

const CalleeFacts *KernelViewPrototypes::lookup(const BinaryImage &Image,
                                                const RegisterModel &Registers,
                                                va_t Entry) const {
  const auto &Kernel = *Image.AArch64LinuxKernel;
  const auto &Defs = Kernel.ScalarDefinitions;
  const auto Before = [](const auto &P, va_t At) { return P.first < At; };
  auto It = llvm::lower_bound(Defs, Entry, Before);
  if (It == Defs.end() || It->first != Entry) {
    const auto &Aliases = Kernel.ScalarForwarders;
    const auto Alias = llvm::lower_bound(Aliases, Entry, Before);
    if (Alias == Aliases.end() || Alias->first != Entry)
      return nullptr;
    Entry = Alias->second;
    It = llvm::lower_bound(Defs, Entry, Before);
    if (It == Defs.end() || It->first != Entry)
      return nullptr;
  }

  std::lock_guard Guard(Lock);
  const auto [Pos, Inserted] = Entries.try_emplace(Entry);
  auto &P = Pos->second;
  if (Inserted) {
    const auto Layout =
        getTargetRegInfo(Image.Arch).integerArgumentLayout(Image.abiFormat());
    // The reader borrows the image, including the parameter names.
    if (projectScalar(It->second, Layout, P.Function))
      P.Facts = statedFacts(Registers, P.Function);
  }
  return P.Facts ? &*P.Facts : nullptr;
}

bool KernelViewPrototypes::declares(va_t Entry,
                                    const StatedFunction *Function) const {
  std::lock_guard Guard(Lock);
  const auto It = Entries.find(Entry);
  return It != Entries.end() && Function == &It->second.Function;
}

void fast::addLinuxKernelPrototypes(const BinaryImage &Image,
                                    StatedFunctions &Out, bool IncludeScalars) {
  const auto Layout =
      getTargetRegInfo(Image.Arch).integerArgumentLayout(Image.abiFormat());
  for (const auto &[Entry, ABI] : Image.AArch64LinuxKernel->RoutineABIs) {
    if (aarch64LinuxHasPhysicalEntry(ABI) || aarch64LinuxNeedsBody(ABI) ||
        !linuxKernelSignatureIsCurrent(Image, Entry, ABI))
      continue;
    // linux/printk.h states the return type and the format pointer. The
    // saved argument bank is not a list of fixed parameters. Leave the
    // remaining operands to the ordinary variadic call analysis.
    if ((ABI == AArch64LinuxRoutineABI::Printk ||
         ABI == AArch64LinuxRoutineABI::WarnPrintk) &&
        !Layout.Registers.empty()) {
      StatedFunction Logger;
      if (ABI == AArch64LinuxRoutineABI::Printk) {
        Logger.Returns = StatedFunction::Result::Integer;
        Logger.ResultBytes = 4;
        Logger.ResultSigned = true;
      } else {
        Logger.Returns = StatedFunction::Result::Nothing;
      }
      Logger.Variadic = true;
      Logger.Arguments.push_back({StatedArgument::Place::IntegerRegister, 8,
                                  static_cast<uint32_t>(Layout.Registers[0]),
                                  "fmt", /*Pointer=*/true});
      Out.add(Entry, std::move(Logger));
      continue;
    }
    const auto Hint = aarch64LinuxSVEContext(ABI)
                          ? linuxSVEBankSignature(Image, Entry, ABI)
                          : linuxKernelRoutineSignature(ABI);
    if (!Hint || !Hint->ReturnComponents.empty())
      continue;
    StatedFunction Function;
    if (Hint->ReturnType->Kind == NdTypeKind::Void)
      Function.Returns = StatedFunction::Result::Nothing;
    else if (Hint->ReturnLocation.Kind ==
             SourceABICarrierKind::IntegerRegister) {
      Function.Returns = StatedFunction::Result::Integer;
      Function.ResultBytes = Hint->ReturnLocation.ValueBytes;
      Function.ResultPointer = Hint->ReturnType->Kind == NdTypeKind::Ptr;
      Function.ResultSigned = Hint->ReturnType->Kind == NdTypeKind::Int &&
                              Hint->ReturnType->IsSigned;
    } else
      continue;
    for (const auto &Param : Hint->Parameters) {
      const auto &Loc = Param.Location;
      if (Loc.Kind != SourceABICarrierKind::IntegerRegister ||
          !Param.Components.empty())
        break;
      Function.Arguments.push_back(
          {StatedArgument::Place::IntegerRegister,
           static_cast<uint8_t>(Loc.ValueBytes),
           static_cast<uint32_t>(Loc.RegisterOffset), Param.Name,
           Param.Type && Param.Type->Kind == NdTypeKind::Ptr,
           Param.Type && Param.Type->Kind == NdTypeKind::Int &&
               Param.Type->IsSigned});
    }
    if (Function.Arguments.size() == Hint->Parameters.size())
      Out.add(Entry, std::move(Function));
  }
  if (!IncludeScalars || !Image.BytePatchRanges.empty())
    return;
  Out.reserve(Out.size() + Image.AArch64LinuxKernel->ScalarDefinitions.size());
  // These are complete scalar declarations. No hidden result pointer,
  // split aggregate, FP argument or stack slot can displace an x register.
  for (const auto &[Entry, D] : Image.AArch64LinuxKernel->ScalarDefinitions) {
    StatedFunction Function;
    if (projectScalar(D, Layout, Function))
      Out.add(Entry, std::move(Function));
  }
}

void StatedFunctions::add(va_t Entry, StatedFunction Function) {
  if (!isAddressKey(Entry))
    return;
  for (StatedArgument &Argument : Function.Arguments)
    Argument.Name = Argument.Name.copy(Names);
  const auto [Known, New] = Index.try_emplace(Entry);
  if (New || Known->second.Shared) {
    Known->second = {static_cast<uint32_t>(Functions.size())};
    Functions.push_back(std::move(Function));
  } else {
    Functions[Known->second.Slot] = std::move(Function);
  }
}

bool StatedFunctions::share(va_t Entry, va_t Source) {
  if (!isAddressKey(Entry) || !isAddressKey(Source))
    return false;
  const auto Known = Index.find(Source);
  if (Known == Index.end() || Index.contains(Entry))
    return false;
  // Growing the index can invalidate Known.
  Known->second.Shared = true;
  const Location From = Known->second;
  Index.try_emplace(Entry, From);
  return true;
}

const StatedFunction *StatedFunctions::find(va_t Entry) const {
  if (!isAddressKey(Entry))
    return nullptr;
  const auto Known = Index.find(Entry);
  return Known == Index.end() ? nullptr : &Functions[Known->second.Slot];
}

unsigned fast::statedStackInset(const RegisterModel &Registers,
                                const StatedFunction &Function, unsigned K,
                                unsigned Bytes) {
  const unsigned Inset = Registers.lowStackInset(Bytes);
  if (!Inset)
    return 0;
  const uint64_t At = Registers.StackArgumentsAtEntry +
                      uint64_t(K) * Registers.stackWord() + Inset;
  for (const auto &Argument : Function.Arguments)
    if (Argument.In == Place::Stack && Argument.At == At &&
        Argument.Bytes == Bytes)
      return Inset;
  return 0;
}

std::optional<ArgumentShape>
fast::statedArguments(const RegisterModel &Registers,
                      const StatedFunction &Function, ParameterFacts &Facts) {
  // Where a callee may take its arguments off the stack, how many words they
  // are is what its returns take: the route reads that from the code.
  if (Registers.ArgumentsOnStack)
    return std::nullopt;
  ArgumentShape Shape;
  uint32_t Integers = 0, Floats = 0, Words = 0;
  unsigned Registered = 0;
  const unsigned Word = Registers.stackWord();
  for (const StatedArgument &Argument : Function.Arguments) {
    if (Argument.In == StatedArgument::Place::Stack) {
      // One word of the caller's, all of the argument that lies on the stack
      // or a word of it.
      if (!Registers.ListsStackArguments ||
          Argument.At < Registers.StackArgumentsAtEntry)
        return std::nullopt;
      const uint32_t From = Argument.At - Registers.StackArgumentsAtEntry;
      const uint32_t K = From / Word;
      if ((From % Word != 0 &&
           (!llvm::isPowerOf2_32(Argument.Bytes) ||
            From % Word != Registers.lowStackInset(Argument.Bytes))) ||
          Argument.Bytes > Word || K >= 32 ||
          K >= fast::limits::kMaxStackArguments || ((Words >> K) & 1))
        return std::nullopt;
      Words |= uint32_t(1) << K;
      setStackArgumentBytes(Shape, K, Argument.Bytes, Word);
      continue;
    }
    uint32_t Cell;
    unsigned Within;
    if (!Registers.locate(Argument.At, Cell, Within) || Within != 0 ||
        Argument.Bytes > Registers.cellBytes(Cell))
      return std::nullopt;
    if (Argument.In == StatedArgument::Place::IntegerRegister) {
      if (Cell == Registers.ResultAddress &&
          !llvm::is_contained(Registers.IntegerArguments, Cell)) {
        Shape.ResultAddress = true;
        continue;
      }
      const auto *At = llvm::find(Registers.IntegerArguments, Cell);
      const size_t P = At - Registers.IntegerArguments.begin();
      if (At == Registers.IntegerArguments.end() || P >= 8 ||
          ((Integers >> P) & 1))
        return std::nullopt;
      Integers |= uint32_t(1) << P;
      ++Registered;
      // An argument as wide as the register leaves nothing unspecified.
      if (P < Shape.RegisterBytes.size() && Argument.Bytes &&
          Argument.Bytes < Registers.cellBytes(Cell))
        Shape.RegisterBytes[P] = Argument.Bytes;
      if (P < Facts.size())
        Facts[P] = ParameterFact(Shape.RegisterBytes[P],
                                 Argument.Pointer && Argument.Bytes ==
                                                         Registers.AddressBytes
                                     ? ParameterFact::IsPointer
                                     : 0);
      continue;
    }
    const auto *At = llvm::find(Registers.FloatArguments, Cell);
    const size_t P = At - Registers.FloatArguments.begin();
    if (At == Registers.FloatArguments.end() || P >= 8 || ((Floats >> P) & 1) ||
        Registered >= 16)
      return std::nullopt;
    Floats |= uint32_t(1) << P;
    Shape.FloatingAt |= static_cast<uint16_t>(1u << Registered++);
  }
  // The counts reach the last cell taken; the ones before it that are not
  // are named apart.
  Shape.Integers = llvm::bit_width(Integers);
  Shape.Skipped = static_cast<uint8_t>(~Integers & lowWords(Shape.Integers));
  Shape.Floats = llvm::bit_width(Floats);
  Shape.FloatSkipped = static_cast<uint8_t>(~Floats & lowWords(Shape.Floats));
  Shape.Stack = static_cast<uint8_t>(llvm::bit_width(Words));
  Shape.StackSkipped = ~Words & lowWords(Shape.Stack);
  // Without a place of its own for what it skips, a shape cannot say it.
  if (Shape.StackSkipped != 0 && !Registers.LeavesOutUntakenStackWords)
    return std::nullopt;
  return Shape;
}

static std::optional<FunctionSym> scalarImport(const BinaryImage &Image,
                                               llvm::StringRef Name) {
  if (!isMIPS(Image.Arch) || !Image.isELF())
    return std::nullopt;
  return libc::gnuImportPrototype(std::string_view(Name.data(), Name.size()),
                                  libc::libcVariantOf(Image), Image.Arch);
}

bool fast::typedVoidImport(const BinaryImage &Image, va_t Slot,
                           llvm::StringRef Name) {
  const auto Prototype = scalarImport(Image, Name);
  if (!Prototype || Prototype->ReturnType->Kind != NdTypeKind::Void ||
      Image.IsRelocatable || Image.hasBytePatchIn(Slot, Image.getPointerSize()))
    return false;
  const Import *Bound = Image.findImportAt(Slot);
  return Bound && Bound->IATAddr == Slot && Bound->Name == Name;
}

bool fast::isGlobalPointerHigh(const BinaryImage &Image, va_t Entry,
                               uint64_t Value) {
  if (!Value || !Image.MIPS || !Image.MIPS->PICGP || !Image.isELF() ||
      Image.IsRelocatable)
    return false;
  const uint64_t Delta = *Image.MIPS->PICGP - Entry;
  if (!llvm::isInt<32>(int64_t(Delta)))
    return false;
  constexpr auto High = extractionOf(MIPSImmediatePart::Hi16);
  const uint32_t Upper = uint32_t(High.apply(Delta)) << High.Shift;
  return Value == (isMIPS64(Image.Arch) ? uint64_t(int32_t(Upper)) : Upper);
}

std::optional<ArgumentShape>
fast::typedImportArguments(const BinaryImage &Image,
                           const RegisterModel &Registers,
                           llvm::StringRef Name) {
  if (!isMIPSO32(Image.Arch) || !Registers.ListsStackArguments)
    return std::nullopt;
  const auto Prototype = scalarImport(Image, Name);
  if (!Prototype)
    return std::nullopt;
  llvm::SmallVector<TypeRef> Types;
  for (const auto &Param : Prototype->Params)
    Types.push_back(Param.second);
  const auto Placement = placeSourceParameters(Image.Arch, Image.abiFormat(),
                                               Prototype->ReturnType, Types);
  if (!Placement || Placement->Parameters.size() != Types.size() ||
      Placement->ResultPointer)
    return std::nullopt;
  const auto Layout =
      getTargetRegInfo(Image.Arch).integerArgumentLayout(Image.abiFormat());
  StatedFunction Function;
  uint8_t Pairs = 0;
  for (const auto &Pieces : Placement->Parameters) {
    // Keep every physical word for liveness. Only the text of the call
    // puts the two halves of an integer back together.
    if (Pieces.size() == 2) {
      const auto &A = Pieces.front().Location;
      const auto &B = Pieces.back().Location;
      const int First = Layout.registerIndex(A.RegisterOffset);
      if (A.Kind != SourceABICarrierKind::IntegerRegister || B.Kind != A.Kind ||
          A.ValueBytes != sizeof(uint32_t) || B.ValueBytes != A.ValueBytes ||
          First < 0 ||
          First + 1 >= std::numeric_limits<decltype(Pairs)>::digits ||
          Layout.registerIndex(B.RegisterOffset) != First + 1)
        return std::nullopt;
      Pairs |= uint8_t(1) << First;
    } else if (Pieces.size() != 1)
      return std::nullopt;
    for (const auto &Piece : Pieces) {
      const auto Argument =
          argumentAt(Piece.Location, Piece.Location.ValueBytes);
      if (!Argument || Piece.Indirect)
        return std::nullopt;
      Function.Arguments.push_back(*Argument);
    }
  }
  ParameterFacts Parameters{};
  auto Shape = statedArguments(Registers, Function, Parameters);
  if (Shape)
    Shape->IntegerPairs = Pairs;
  return Shape;
}

std::optional<CalleeFacts> fast::statedFacts(const RegisterModel &Registers,
                                             const StatedFunction &Function) {
  CalleeFacts Known;
  const std::optional<ArgumentShape> Shape =
      statedArguments(Registers, Function, Known.Parameters);
  if (!Shape)
    return std::nullopt;
  Known.Arguments = *Shape;
  Known.ResultAddressKnown = true;
  Known.Variadic = Function.Variadic;
  Known.Declared = true;
  Known.Stated = &Function;
  return Known;
}

bool fast::readsUnstated(const RegisterModel &Registers,
                         const CalleeFacts &Known, uint8_t IntegerReads,
                         const ArgumentShape &Reads) {
  // One with a variable argument list may read any of them.
  if (Known.Variadic)
    return false;
  const ArgumentShape &Told = Known.Arguments;
  const uint32_t Integers = lowWords(Told.Integers) & ~uint32_t(Told.Skipped);
  if (IntegerReads & ~Integers)
    return true;
  // The floating ones are counted up to the last it reads.
  if (Reads.Floats == 0)
    return false;
  const unsigned Last = Reads.Floats - 1;
  if (Registers.StackCellBegin != UINT32_MAX &&
      Last < Registers.FloatArguments.size() &&
      Registers.FloatArguments[Last] == Registers.StackCellBegin)
    return false;
  return Last >= Told.Floats || ((Told.FloatSkipped >> Last) & 1);
}
