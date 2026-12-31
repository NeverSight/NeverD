//===- LLVMCFrameStorage.cpp - Declaration of a function's frame ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The record a frame prints as when it must stay one object.  Its members are
/// the slots the body names.  Other bytes the function uses are byte arrays
/// named by their place in the original frame, and what is left of the object
/// some address leads to is a gap.
///
//===----------------------------------------------------------------------===//

#include "../CDisplayFieldPath.h"
#include "../CDisplayFrameRecord.h"
#include "../CFrameRecord.h"
#include "../COFFSEHTransfer.h"
#include "LLVMCFrameLayout.h"
#include "LLVMCStorage.h"
#include "LLVMCWriter.h"

#include "neverd/ArchSupport.h"
#include "neverd/backend/Limits.h"
#include "neverd/ir/FrameRegion.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/IR/Instructions.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <iterator>
#include <map>
#include <set>
#include <tuple>

namespace neverd {
uint64_t llvmc::frameMemberSize(const TypeRef &Ty) {
  if (!Ty)
    return 8;
  switch (Ty->Kind) {
  case NdTypeKind::Int:
    return llvm::is_contained({1, 2, 4, 8, 16}, Ty->Size) ? Ty->Size : 0;
  case NdTypeKind::Array: {
    const uint64_t Element = frameMemberSize(Ty->ElemType);
    return Element && Element * Ty->ArrayCount == Ty->Size ? Ty->Size : 0;
  }
  case NdTypeKind::Struct:
    return isCDisplayFrameRecord(Ty) ? Ty->Size : 0;
  default:
    return 0;
  }
}

uint64_t llvmc::frameMemberAlignment(const TypeRef &Ty) {
  if (!Ty)
    return 8;
  if (Ty->Kind == NdTypeKind::Struct)
    return cDisplayFrameRecordAlignment(Ty);
  if (Ty->Kind == NdTypeKind::Array)
    return frameMemberAlignment(Ty->ElemType);
  return Ty->Size;
}

uint64_t LLVMCWriter::frameRecordBegin() const {
  return FrameRecordBounds ? FrameRecordBounds->first : 0;
}

bool LLVMCWriter::frameRecordAdmits(uint64_t Off, const TypeRef &Ty) const {
  const uint64_t Size = llvmc::frameMemberSize(Ty);
  if (!Size || (Off - frameRecordBegin()) % llvmc::frameMemberAlignment(Ty) ||
      Size > frameBytesFrom(Off))
    return false;
  for (const auto &[Other, Slot] : FrameSlots)
    if (Other != Off && !Slot.Name.empty() && Other < Off + Size &&
        Off < Other + llvmc::frameMemberSize(Slot.MemberType))
      return false;
  return true;
}

std::optional<uint64_t> LLVMCWriter::debugObjectEnd(uint64_t Off) const {
  const int64_t Disp = frameDisplacement(Off);
  const uint64_t Farthest =
      std::min<uint64_t>(Off, limits::backend::kLLVMCExprWriterMaxInterior);
  for (uint64_t Below = 0; Below <= Farthest; ++Below) {
    // A region of the frame ends the objects in it.
    if (Below && Below >= frameBytesFrom(Off - Below))
      break;
    if (const auto Var = debugFrameVariable(Disp - static_cast<int64_t>(Below));
        Var && Var->Type && Var->Type->Size > Below)
      return Off - Below + Var->Type->Size;
  }
  return std::nullopt;
}

bool LLVMCWriter::inHandedObject(uint64_t Off) const {
  const auto After = HandedObjects.upper_bound(Off);
  if (After == HandedObjects.begin())
    return false;
  const auto &[Begin, Type] = *std::prev(After);
  return Off - Begin < Type->Size;
}

void LLVMCWriter::placeAnalystVariables() {
  // They count from the stack pointer at the entry of a frame that is whole.
  if (!Opts.FrameVariables || !FramePieces.empty())
    return;
  for (const auto &[Disp, Variable] : *Opts.FrameVariables) {
    const uint64_t Begin = FrameBaseOffset + static_cast<uint64_t>(Disp);
    if (!Variable.Type || !Variable.Type->Size ||
        llvm::none_of(FrameAccessExtents, [&](const auto &Access) {
          return Access.first < Begin + Variable.Type->Size &&
                 Access.second > Begin;
        }))
      continue;
    if (FrameRecord) {
      if (frameRecordAdmits(Begin, Variable.Type))
        (void)accessedSlot(Begin, Variable.Type);
      continue;
    }
    TypeRef &Known = HandedObjects[Begin];
    if (!Known || Known->Size <= Variable.Type->Size)
      Known = Variable.Type;
  }
}

bool LLVMCWriter::keepsToOneObject(uint64_t Begin, uint64_t End) const {
  // What a callee gets holds its bytes, whatever another scope keeps there.
  if (const auto After = HandedObjects.lower_bound(End);
      After != HandedObjects.begin())
    if (const auto &[First, Type] = *std::prev(After);
        First + Type->Size > Begin)
      return First <= Begin && End <= First + Type->Size;
  // LLVM merges the stores to two locals that lie side by side.
  for (uint64_t At = Begin + 1; At < End; ++At)
    if (debugFrameVariable(frameDisplacement(At)))
      return false;
  const auto Object = debugObjectEnd(Begin);
  return !Object || End <= *Object;
}

TypeRef LLVMCWriter::debugTypeAt(int64_t Disp) const {
  if (const auto Var = debugFrameVariable(Disp); Var && Var->Type)
    return Var->Type;
  if (!Dbg || !FunctionEntry)
    return nullptr;
  auto Var = Dbg->resolveFrameVariable(*FunctionEntry, Disp);
  if (!Var || !Var->Type)
    return nullptr;
  Dbg->completeType(Var->Type);
  return Var->Type;
}

std::set<uint64_t>
LLVMCWriter::takenFrameAddresses(const llvm::AllocaInst &Frame) const {
  std::set<const llvm::Use *> Counted;
  for (const auto &Escape : Analysis.FrameEscapes)
    if (Escape.BorrowedBytes)
      Counted.insert(&llvm::cast<llvm::CallBase>(Escape.User)
                          ->getArgOperandUse(Escape.Operand));
  const auto Accessed = [](const llvm::Instruction &Inst) -> const llvm::Use * {
    if (llvm::isa<llvm::LoadInst>(Inst))
      return &Inst.getOperandUse(llvm::LoadInst::getPointerOperandIndex());
    if (llvm::isa<llvm::StoreInst>(Inst))
      return &Inst.getOperandUse(llvm::StoreInst::getPointerOperandIndex());
    if (llvm::isa<llvm::AtomicRMWInst>(Inst))
      return &Inst.getOperandUse(llvm::AtomicRMWInst::getPointerOperandIndex());
    if (llvm::isa<llvm::AtomicCmpXchgInst>(Inst))
      return &Inst.getOperandUse(
          llvm::AtomicCmpXchgInst::getPointerOperandIndex());
    return nullptr;
  };
  // Before optimization a register is a local. One that hands every reader an
  // address in the frame uses none itself: its readers do.
  std::map<const llvm::Value *, bool> Carriers;
  const auto IsCarrier = [&](const llvm::Value *Local) {
    const auto [Known, New] = Carriers.try_emplace(Local, false);
    if (New)
      Known->second =
          llvm::isa<llvm::AllocaInst>(Local) &&
          llvm::all_of(Local->users(), [&](const llvm::User *User) {
            if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(User))
              return Store->getPointerOperand() == Local;
            const auto At = peelPointerOffset(User);
            return At && At->first == &Frame;
          });
    return Known->second;
  };
  std::set<uint64_t> Taken;
  for (const llvm::BasicBlock &Block : *Frame.getFunction())
    for (const llvm::Instruction &Inst : Block) {
      // An address in the frame computed from another one is taken where it is
      // used itself.
      if (const auto Step = peelPointerOffset(&Inst);
          Inst.isLifetimeStartOrEnd() || (Step && Step->first == &Frame))
        continue;
      if (const auto *Store = llvm::dyn_cast<llvm::StoreInst>(&Inst);
          Store && IsCarrier(Store->getPointerOperand()))
        continue;
      const llvm::Use *Reads = Accessed(Inst);
      for (const llvm::Use &Operand : Inst.operands()) {
        if (&Operand == Reads || Counted.count(&Operand))
          continue;
        if (const auto At = peelPointerOffset(Operand);
            At && At->first == &Frame)
          Taken.insert(At->second);
      }
    }
  return Taken;
}

bool LLVMCWriter::endsWhereNextBegins(uint64_t Begin, uint64_t End) const {
  // Behind the objects of a whole frame lie saved registers as well, which the
  // function does not name.
  if (FramePieces.empty())
    return true;
  const uint64_t Limit = Begin + frameBytesFrom(Begin);
  for (uint64_t At = End; At < Limit && At - End < kSyntheticStackAlignment;
       ++At) {
    const int64_t Disp = frameDisplacement(At);
    uint64_t Alignment = 0;
    // Compilers align a record or an array to as much as the stack, however
    // small what it holds. A variable of unknown type may be either.
    if (const TypeRef Type = debugTypeAt(Disp);
        Type || debugFrameVariable(Disp))
      Alignment = Type && Type->accessClass() != NdAccessClass::Unknown
                      ? Type->Size
                      : kSyntheticStackAlignment;
    for (auto Access =
             llvm::lower_bound(FrameAccessExtents, std::pair{At, uint64_t{0}});
         Access != FrameAccessExtents.end() && Access->first == At; ++Access)
      Alignment = std::max(Alignment, Access->second - At);
    if (Alignment)
      return At - End < Alignment;
  }
  return Limit <= End || Limit - End < kSyntheticStackAlignment;
}

bool LLVMCWriter::separateFrameObjects() {
  if (HandedObjects.empty())
    return true;
  // A pointer that can lead to several places needs them where they are.
  if (!Analysis.RawFrameLocations.empty())
    return false;
  uint64_t Past = 0;
  for (const auto &[Begin, Type] : HandedObjects) {
    if (Begin < Past)
      return false;
    Past = Begin + Type->Size;
  }
  const std::set<uint64_t> Taken = takenFrameAddresses(*SyntheticFrame);
  for (const uint64_t At : Taken) {
    // Outside those objects it is the address past one, as a loop over an
    // array compares its cursor with, and among separate locals nothing is
    // there. Where one of them begins it can be that of the one before, too.
    if (!inHandedObject(At))
      return false;
    if (const auto Next = HandedObjects.lower_bound(At);
        Next != HandedObjects.begin())
      if (const auto &[Begin, Type] = *std::prev(Next);
          Begin + Type->Size == At && frameBytesFrom(Begin) > Type->Size)
        return false;
  }
  for (const auto &[Begin, Type] : HandedObjects)
    if (!endsWhereNextBegins(Begin, Begin + Type->Size))
      return false;
  for (const auto &[Begin, End] : FrameAccessExtents) {
    if (inHandedObject(Begin) || debugObjectEnd(Begin))
      continue;
    // Accesses that share bytes need one object, and C has no scalar of more
    // than sixteen.
    const uint64_t Size = End - Begin;
    if (OverlappingFrameAccessOffsets.count(Begin) || Size > 16 ||
        !llvm::isPowerOf2_64(Size))
      return false;
    FrameScalarWidths[Begin] = static_cast<uint16_t>(Size);
  }
  for (const auto &[Begin, Type] : HandedObjects) {
    (void)accessedSlot(Begin, Type);
    FrameSlots[Begin].DebugType = true;
  }
  return true;
}

void LLVMCWriter::placeFrameTransfers(
    const std::map<uint64_t, uint64_t> &Borrows) {
  // Both lists are in address order. Like the anonymous ranges left to
  // frameRecordDeclaration, a disjoint range is a byte array, not a
  // scalar of whatever width the pointer happens to have.
  auto Access = FrameAccessExtents.begin();
  uint64_t PreviousEnd = 0;
  for (auto It = Borrows.begin(); It != Borrows.end();) {
    const auto [Begin, Bytes] = *It++;
    const uint64_t End = llvm::SaturatingAdd(Begin, Bytes);
    const bool Separate =
        PreviousEnd <= Begin && (It == Borrows.end() || End <= It->first);
    PreviousEnd = std::max(PreviousEnd, End);
    if (FrameScalarWidths.count(Begin))
      continue;
    while (Access != FrameAccessExtents.end() && Access->second <= Begin)
      ++Access;
    if (Separate &&
        (Access == FrameAccessExtents.end() || End <= Access->first) &&
        llvm::isUInt<16>(Bytes) && Bytes <= frameBytesFrom(Begin) &&
        !debugFrameVariable(frameDisplacement(Begin))) {
      const auto Size = static_cast<uint16_t>(Bytes);
      (void)accessedSlot(
          Begin, NdType::makeArray(NdType::makeInt(1, false), Size, Size));
    } else {
      // A partial read does not make this a pointer-sized field either.
      OverlappingFrameAccessOffsets.insert(Begin);
    }
  }
}

std::optional<LLVMCWriter::TypedAccess>
LLVMCWriter::frameRecordField(const NamedFrameSlot &Slot, uint64_t Rel,
                              uint16_t Bytes, bool AddressOf) const {
  const TypeRef &Member = Slot.MemberType;
  if (!Member)
    return std::nullopt;
  llvmc::completeDisplayRecord(Dbg, Member);
  // Of the fields that share the bytes, the one an integer is.
  constexpr auto Class = NdAccessClass::Integer;
  std::optional<std::string> Field;
  TypeRef Type;
  if (Member->Kind == NdTypeKind::Array) {
    Field =
        NdType::displayElementPathAt(Slot.Name, *Member, Rel, Bytes,
                                     /*EnterNestedAtZero=*/!AddressOf, Class);
    Type = NdType::displayElementTypeAt(*Member, Rel, Bytes, Class);
  } else if (Member->Kind == NdTypeKind::Struct) {
    Field = Member->displayFieldPathAt(Rel, Bytes,
                                       /*EnterNestedAtZero=*/!AddressOf,
                                       /*ArrayElements=*/true, Class);
    if (Field)
      Field = Slot.Name + "." + *Field;
    Type =
        Member->displayFieldTypeAt(Rel, Bytes, /*ArrayElements=*/true, Class);
  }
  if (Field)
    Field = canonicalizeDisplayPath(*Field);
  if (!Field || !Type)
    return std::nullopt;
  const std::string Text =
      FrameRecordName + (IndirectFrameRecord ? "->" : ".") + *Field;
  if (AddressOf)
    return TypedAccess{"&" + Text, NdType::makePtr(Type)};
  if (Type->Size != Bytes || Type->accessClass() == NdAccessClass::Unknown)
    return std::nullopt;
  return TypedAccess{Text, Type};
}

void LLVMCWriter::collectFrameArgumentRecords(const llvm::Function &Fn) {
  // Whether the fields of \p Record name what the function accesses at
  // \p Begin, where the debug information describes no local. A move of more
  // than a word covers several fields.
  const auto Fits = [&](uint64_t Begin, const TypeRef &Record) {
    if (localRecordIsBytes(Record) || !frameRecordAdmits(Begin, Record))
      return false;
    const int64_t Disp = frameDisplacement(Begin);
    for (int64_t Byte = 0; Byte < Record->Size; ++Byte)
      if (debugFrameVariable(Disp + Byte))
        return false;
    NamedFrameSlot Slot;
    Slot.Name = "record";
    Slot.MemberType = Record;
    const uint64_t End = Begin + Record->Size;
    return llvm::all_of(FrameAccessExtents, [&](const auto &Access) {
      const auto [First, Past] = Access;
      if (Past <= Begin || First >= End || Past - First > sizeof(uint64_t))
        return true;
      return First >= Begin && Past <= End &&
             (Past - First == Record->Size ||
              frameRecordField(Slot, First - Begin,
                               static_cast<uint16_t>(Past - First),
                               /*AddressOf=*/false));
    });
  };
  for (const llvm::BasicBlock &Block : Fn)
    for (const llvm::Instruction &Inst : Block) {
      const auto *Call = llvm::dyn_cast<llvm::CallBase>(&Inst);
      if (!Call)
        continue;
      for (unsigned I = 0, E = Call->arg_size(); I < E; ++I) {
        const auto At = peelPointerOffset(Call->getArgOperand(I));
        if (!At || At->first != SyntheticFrame)
          continue;
        const TypeRef Parameter = expectedCallArgType(*Call, I);
        const TypeRef Record = Parameter ? Parameter->Pointee : nullptr;
        if (!Record)
          continue;
        llvmc::completeDisplayRecord(Dbg, Record);
        if (!Fits(At->second, Record))
          continue;
        TypeRef &Known = FrameArgumentRecords[At->second];
        if (!Known ||
            Known->FieldDisplayNames.size() < Record->FieldDisplayNames.size())
          Known = Record;
      }
    }
  // One that begins inside another is a part of it.
  uint64_t End = 0;
  for (auto It = FrameArgumentRecords.begin();
       It != FrameArgumentRecords.end();) {
    if (It->first < End) {
      It = FrameArgumentRecords.erase(It);
      continue;
    }
    End = It->first + It->second->Size;
    ++It;
  }
}

std::string LLVMCWriter::frameRecordByteAddress(uint64_t Off) const {
  return "((uint8_t *)" +
         (IndirectFrameRecord ? FrameRecordName : "&" + FrameRecordName) +
         " + " + std::to_string(Off - frameRecordBegin()) + ")";
}

std::string
LLVMCWriter::frameRecordDeclaration(const llvm::AllocaInst &Frame) const {
  const uint64_t Begin = frameRecordBegin();
  const uint64_t Size =
      FrameRecordBounds ? FrameRecordBounds->second - Begin
                        : llvm::cast<llvm::ArrayType>(Frame.getAllocatedType())
                              ->getNumElements();
  // What an access covers, and what the addresses the function takes lead to.
  FrameByteSet Used, Reached;
  for (size_t First = 0, Next = 0; First < FrameAccessExtents.size();
       First = Next) {
    uint64_t End = FrameAccessExtents[First].second;
    for (Next = First + 1; Next < FrameAccessExtents.size() &&
                           FrameAccessExtents[Next].first < End;
         ++Next)
      End = std::max(End, FrameAccessExtents[Next].second);
    Used.add(FrameAccessExtents[First].first, End);
  }
  // What a call fills or copies by a count it is passed as a constant is all
  // its address is for.
  for (const auto &Escape : Analysis.FrameEscapes)
    if (Escape.BorrowedBytes)
      if (const auto &[Local, Offset] = *Escape.Locations.begin();
          Local == &Frame && Offset >= 0)
        Used.add(Offset, Offset + static_cast<int64_t>(Escape.BorrowedBytes));
  std::set<int64_t> Addresses;
  for (const uint64_t At : takenFrameAddresses(Frame))
    if (frameBytesFrom(At))
      Addresses.insert(static_cast<int64_t>(At));
  // An address leads to its object's end. A whole frame does not tell that:
  // there it leads up to the next thing behind the first unused bytes.
  for (const int64_t At : Addresses) {
    int64_t End = At + static_cast<int64_t>(frameBytesFrom(At));
    if (FramePieces.empty()) {
      auto [Held, Until] = Used.from(At, End);
      while (Held && Until < End)
        std::tie(Held, Until) = Used.from(Until, End);
      End = Until;
    }
    Reached.add(At, End);
  }

  std::set<std::string> Names;
  for (const auto &[Offset, Slot] : FrameSlots)
    if (!Slot.Name.empty())
      Names.insert(Slot.Name);
  CFrameRecordMembers Record(
      Opts.TheArch, Opts.Format, std::move(Names),
      [&](uint64_t At, uint64_t End) -> CFrameBytes {
        const int64_t Here = At + Begin;
        auto [Held, Until] = Used.from(Here, End + Begin);
        bool Leads = false;
        if (!Held) {
          std::tie(Leads, Until) = Reached.from(Here, Until);
          // An address splits what an earlier one leads to.
          Held = Addresses.count(Here);
          if (const auto Next = Addresses.upper_bound(Here);
              Next != Addresses.end())
            Until = std::min(Until, *Next);
        }
        return {Held, Leads, static_cast<uint64_t>(Until) - Begin};
      },
      [&](uint64_t At) {
        return frameSlotName(frameDisplacement(At + Begin));
      });
  for (const auto &[Original, Slot] : FrameSlots) {
    if (Slot.Name.empty())
      continue;
    noteRecordValue(Slot.MemberType);
    Record.add(Original - Begin,
               Slot.MemberType ? Slot.MemberType : NdType::makeInt(8, false),
               llvmc::frameMemberSize(Slot.MemberType),
               Slot.MemberType ? declarationToC(Slot.MemberType, Slot.Name)
                               : "uint64_t " + Slot.Name);
  }
  const std::string Indent(8, ' ');
  if (IndirectFrameRecord) {
    Record.finish(Size);
    const std::string Tag = "struct __neverd_" + FrameRecordName;
    return "    " + Tag + " {\n" + Record.text(Indent) + "    };\n" +
           c_stub::win32AlignedRecord(Tag, FrameRecordName);
  }
  const uint64_t Alignment = Frame.getAlign().value();
  // No slot became a member: the frame stays the byte array it is.
  if (Record.empty())
    return "    " + Record.alignedTo(Alignment) + "uint8_t " + FrameRecordName +
           "[" + std::to_string(Size) + "];\n";
  Record.finish(Size);
  return "    " + Record.alignedTo(Alignment) + "struct {\n" +
         Record.text(Indent) + "    } " + FrameRecordName + ";\n";
}

} // namespace neverd
