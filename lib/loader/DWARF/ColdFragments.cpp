//===- ColdFragments.cpp - Frames split from their function ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// GCC's hot/cold partitioning (`-freorder-blocks-and-partition`, on at -O2)
/// moves a function's unlikely code to `.text.unlikely` as `foo.cold`, with
/// its own FDE.  Nothing in DWARF links that FDE back to `foo`: it only
/// describes a frame that begins inside an established one, entered by a
/// jump from `foo` with `foo`'s frame rather than by a call.  As a function
/// of its own, the fragment reads its parent's registers and frame as
/// unknown values.
/// A fragment whose first code is a landing pad begins with a `nop`, and its
/// frame's rules after that.
///
/// A fragment is bound to its parent the way an x64 chained unwind record is
/// (COFFUnwind.cpp): the parent owns its range, its start continues the
/// parent rather than beginning a function, and no symbol makes it one.  The
/// parent is the one function whose direct branches enter the fragment with
/// the frame the fragment's rules describe there.
///
/// A fragment's own call-site table, which GCC gives a cold part that holds
/// calls a landing pad takes, becomes its parent's: the parent's lowering
/// reads one table for the code it owns, so the fragment's rows join the
/// parent's. A pad's code compares the selector with the filters of its own
/// table, so the filters stay, and only a parent whose table gives the same
/// types and specifications those filters name, with the same personality,
/// takes them; another fragment with landing pads stays a function of its
/// own exceptional flow.
///
/// A frameless function's part has no frame to begin inside: its FDE starts
/// with the entry rule, like a function's.  GCC moves such a function's
/// isolated trap path there (a null dereference it proved, ending in `ud2`).
/// That part is bound only when nothing else makes it a function: no name of
/// its own, no direct call, no RIP-relative address and no relocated code
/// pointer.  An entry-like region that returns is a function tail-called
/// once, and stays one.
///
//===----------------------------------------------------------------------===//

#include "neverd/Limits.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/CodePointerSources.h"
#include "neverd/loader/DWARF/ItaniumEH.h"
#include "neverd/support/ByteScan.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringRef.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace neverd::dwarf_eh {
namespace {

/// The unwind rules in effect at one address of a frame: where the CFA is,
/// and the CFA offset of each register saved in the frame.
struct CFIRow {
  uint64_t CFARegister = 0;
  int64_t CFAOffset = 0;
  std::map<uint64_t, int64_t> Saved;

  bool operator==(const CFIRow &Other) const {
    return CFARegister == Other.CFARegister && CFAOffset == Other.CFAOffset &&
           Saved == Other.Saved;
  }
};

/// Apply \p Program's rules that take effect at or before \p Offset to
/// \p Row; a CIE's initial program applies whole.  Fails on a rule a row
/// cannot hold, such as a CFA expression.
bool applyCFI(const std::vector<CFIInstruction> &Program,
              std::optional<uint64_t> Offset, const CFIRow &Initial,
              CFIRow &Row) {
  std::vector<CFIRow> Remembered;
  for (const CFIInstruction &I : Program) {
    if (Offset && I.CodeOffset > *Offset)
      break;
    switch (I.Kind) {
    case CFIOpKind::DefCFA:
      Row.CFARegister = I.Register;
      Row.CFAOffset = I.Offset;
      break;
    case CFIOpKind::DefCFARegister:
      Row.CFARegister = I.Register;
      break;
    case CFIOpKind::DefCFAOffset:
      Row.CFAOffset = I.Offset;
      break;
    case CFIOpKind::Offset:
      Row.Saved[I.Register] = I.Offset;
      break;
    case CFIOpKind::Restore:
      if (const auto It = Initial.Saved.find(I.Register);
          It != Initial.Saved.end())
        Row.Saved[I.Register] = It->second;
      else
        Row.Saved.erase(I.Register);
      break;
    case CFIOpKind::SameValue:
    case CFIOpKind::Undefined:
      Row.Saved.erase(I.Register);
      break;
    case CFIOpKind::RememberState:
      Remembered.push_back(Row);
      break;
    case CFIOpKind::RestoreState:
      if (Remembered.empty())
        return false;
      Row = Remembered.back();
      Remembered.pop_back();
      break;
    case CFIOpKind::Nop:
    case CFIOpKind::SetLoc:
    case CFIOpKind::AdvanceLoc:
    case CFIOpKind::GnuArgsSize:
      break;
    default:
      return false;
    }
  }
  return true;
}

/// A DWARF frame and the rules its CIE starts every row from.
struct Frame {
  size_t Index = 0;
  const ExceptionFunction *Function = nullptr;
  const DwarfCIE *CIE = nullptr;
  /// What the CIE's own rules make, which all its frames share.
  const CFIRow *Initial = nullptr;

  /// The rules in effect at \p Address of this frame.
  std::optional<CFIRow> rowAt(va_t Address) const {
    CFIRow Row = *Initial;
    if (!applyCFI(Function->Dwarf->Instructions,
                  Address - Function->CodeRange.Begin, *Initial, Row))
      return std::nullopt;
    return Row;
  }

  /// Whether no rule of the frame's own takes effect by \p Address.
  bool startsAsItsCIE(va_t Address) const {
    for (const CFIInstruction &I : Function->Dwarf->Instructions) {
      if (I.CodeOffset > Address - Function->CodeRange.Begin)
        break;
      if (I.Kind != CFIOpKind::Nop && I.Kind != CFIOpKind::SetLoc &&
          I.Kind != CFIOpKind::AdvanceLoc && I.Kind != CFIOpKind::GnuArgsSize)
        return false;
    }
    return true;
  }
};

/// The frame of \p Sorted, ordered by start, whose code holds \p Address.
const Frame *frameContaining(const std::vector<const Frame *> &Sorted,
                             va_t Address) {
  const auto It = std::upper_bound(
      Sorted.begin(), Sorted.end(), Address,
      [](va_t A, const Frame *F) { return A < F->Function->CodeRange.Begin; });
  if (It == Sorted.begin())
    return nullptr;
  const Frame *F = *std::prev(It);
  return F->Function->CodeRange.contains(Address) ? F : nullptr;
}

/// Where the code of \p F's first row begins.  A landing pad that starts a
/// cold part would have offset zero from its table's base, which says there is
/// none, so GCC puts a `nop` ahead of it, and the frame's rules take effect
/// after that.
va_t firstRuledAddress(const BinaryImage &Img, const Frame &F) {
  constexpr uint8_t X86Nop = 0x90;
  const ExceptionAddressRange &Code = F.Function->CodeRange;
  const uint8_t *First = Img.readVA(Code.Begin, 1);
  const bool Padded = First && *First == X86Nop && Code.End - Code.Begin > 1;
  return Code.Begin + (Padded ? 1 : 0);
}

/// Whether \p F begins inside an established frame: its first row puts the
/// CFA elsewhere than its CIE's entry rules do, or saves a register they do
/// not (other than the return address).  `_start`'s rule that the return
/// address is undefined is no frame.
bool beginsMidFrame(const BinaryImage &Img, const Frame &F) {
  const va_t Start = firstRuledAddress(Img, F);
  if (F.CIE->IsSignalFrame || F.startsAsItsCIE(Start))
    return false;
  const std::optional<CFIRow> First = F.rowAt(Start);
  if (!First)
    return false;
  if (First->CFARegister != F.Initial->CFARegister ||
      First->CFAOffset != F.Initial->CFAOffset)
    return true;
  return llvm::any_of(First->Saved, [&](const auto &Rule) {
    return Rule.first != F.CIE->ReturnAddressRegister &&
           !F.Initial->Saved.count(Rule.first);
  });
}

/// Whether a landing pad of \p F's call sites would make it a function of
/// its own exceptional flow: binding moves its code into the parent, whose
/// call-site table does not hold its pads.
bool hasLandingPads(const ExceptionFunction &F) {
  return F.Itanium &&
         llvm::any_of(F.Itanium->CallSites, [](const ItaniumCallSite &Site) {
           return Site.LandingPadVA != 0;
         });
}

/// Whether \p Parent can take \p Fragment's call-site rows as its own: both
/// read address-form tables by one personality, and every type entry and
/// exception specification the two tables number alike is the same one. A
/// landing pad's code compares the selector with the filters its own table
/// gives, which the merged table must keep.
bool takesCallSites(const ExceptionFunction &Parent,
                    const ExceptionFunction &Fragment) {
  if (!Fragment.Itanium)
    return true;
  if (!Parent.Itanium || !Parent.Itanium->IsCallSiteAddressForm ||
      !Fragment.Itanium->IsCallSiteAddressForm ||
      Parent.Personality != Fragment.Personality ||
      Parent.PersonalityVA != Fragment.PersonalityVA ||
      Parent.Itanium->TypeTableEntryKind !=
          Fragment.Itanium->TypeTableEntryKind)
    return false;
  const auto SameType = [](const ItaniumTypeEntry &A,
                           const ItaniumTypeEntry &B) {
    return A.TypeInfoVA == B.TypeInfoVA &&
           A.TypeInfoSlotVA == B.TypeInfoSlotVA &&
           A.IsCatchAll == B.IsCatchAll && A.TypeName == B.TypeName;
  };
  for (const ItaniumTypeEntry &Type : Fragment.Itanium->TypeTable)
    for (const ItaniumTypeEntry &Known : Parent.Itanium->TypeTable)
      if (Known.Index == Type.Index && !SameType(Known, Type))
        return false;
  for (const ItaniumExceptionSpec &Spec : Fragment.Itanium->ExceptionSpecs)
    for (const ItaniumExceptionSpec &Known : Parent.Itanium->ExceptionSpecs)
      if (Known.Index == Spec.Index && Known.TypeIndices != Spec.TypeIndices)
        return false;
  return true;
}

/// Appends \p From's rows to \p To (takesCallSites holds): its type
/// entries and exception specifications by their own numbers, which the
/// filters keep, and its action records past \p To's, whose offsets only
/// name them.
void appendCallSites(ItaniumEHInfo &To, const ItaniumEHInfo &From) {
  for (const ItaniumTypeEntry &Type : From.TypeTable)
    if (llvm::none_of(To.TypeTable, [&](const ItaniumTypeEntry &Known) {
          return Known.Index == Type.Index;
        }))
      To.TypeTable.push_back(Type);
  for (const ItaniumExceptionSpec &Spec : From.ExceptionSpecs)
    if (llvm::none_of(To.ExceptionSpecs,
                      [&](const ItaniumExceptionSpec &Known) {
                        return Known.Index == Spec.Index;
                      }))
      To.ExceptionSpecs.push_back(Spec);
  uint64_t ActionShift = 0;
  for (const ItaniumAction &Action : To.Actions)
    ActionShift = std::max(ActionShift, Action.TableOffset + 1);
  for (ItaniumAction Action : From.Actions) {
    Action.TableOffset += ActionShift;
    if (Action.NextActionOffset)
      *Action.NextActionOffset += ActionShift;
    To.Actions.push_back(Action);
  }
  for (ItaniumCallSite Site : From.CallSites) {
    if (Site.FirstActionOffset)
      *Site.FirstActionOffset += ActionShift;
    To.CallSites.push_back(Site);
  }
  llvm::stable_sort(To.CallSites,
                    [](const ItaniumCallSite &A, const ItaniumCallSite &B) {
                      return A.GuardedRange.Begin < B.GuardedRange.Begin;
                    });
  if (From.ParseStatus != ExceptionParseStatus::Complete)
    To.ParseStatus = From.ParseStatus;
}

/// Whether \p F's code ends in x86 `ud2`, the trap that ends a path GCC
/// isolated.
bool endsInTrap(const BinaryImage &Img, const Frame &F) {
  const ExceptionAddressRange &Code = F.Function->CodeRange;
  if (Code.End - Code.Begin < 2)
    return false;
  const uint8_t *Bytes = Img.readVA(Code.End - 2, 2);
  return Bytes && Bytes[0] == 0x0F && Bytes[1] == 0x0B;
}

/// Whether \p Name is GCC's name for a part of a function: `foo.cold`, or
/// `foo.cold.N` when one function has several.
bool isColdPartName(llvm::StringRef Name) {
  return Name.ends_with(".cold") || Name.contains(".cold.");
}

/// Visit the offset of each byte \p Opcode of \p Seg's data that a byte with
/// \p Value under \p Mask follows and at least \p Size bytes start at.
template <typename VisitT>
void forEachOpcode(const Segment &Seg, uint8_t Opcode, uint8_t Mask,
                   uint8_t Value, size_t Size, VisitT Visit) {
  if (Seg.Data.size() < Size)
    return;
  const size_t Count = Seg.Data.size() - Size + 1;
  std::array<uint64_t, 64> Found;
  constexpr size_t Bits = 64;
  for (size_t Start = 0; Start < Count; Start += Found.size() * Bits) {
    const size_t Now = std::min(Count - Start, Found.size() * Bits);
    strings::detail::bytePairMasks(Seg.Data.data() + Start, Now, Opcode, Mask,
                                   Value, Found.data());
    for (size_t W = 0; W * Bits < Now; ++W)
      for (uint64_t Left = Found[W]; Left; Left &= Left - 1)
        Visit(Start + W * Bits + std::countr_zero(Left));
  }
}

/// The address the four bytes at \p At name relative to \p Next.
va_t relativeTarget(const uint8_t *At, va_t Next) {
  int32_t Rel;
  std::memcpy(&Rel, At, sizeof(Rel));
  return static_cast<va_t>(Next + static_cast<int64_t>(Rel));
}

/// Visit each code address \p Img's executable code names other than as a
/// jump target: x86 `call rel32` and a RIP-relative `lea`, matched at every
/// offset.  A misaligned match can only add an address, and an address keeps
/// its region a function.
template <typename VisitT>
void forEachNamedCodeAddress(const BinaryImage &Img, VisitT Visit) {
  for (const Segment &Seg : Img.Segments) {
    if (!Seg.isExecutable())
      continue;
    const uint8_t *D = Seg.Data.data();
    forEachOpcode(Seg, 0xE8, 0, 0, 5, [&](size_t I) {
      Visit(relativeTarget(D + I + 1, Seg.VA + I + 5));
    });
    // `lea disp32(%rip), r` ends after its displacement, with or without
    // the REX prefix before the opcode.
    forEachOpcode(Seg, 0x8D, 0xC7, 0x05, 6, [&](size_t I) {
      Visit(relativeTarget(D + I + 2, Seg.VA + I + 6));
    });
  }
}

/// Visit each direct branch encoded in \p Img's executable code as
/// (source, target): x86 `jmp rel32` and `jcc rel32`, matched at every
/// offset; the caller's frame check rejects what is not an instruction.
template <typename VisitT>
void forEachDirectBranch(const BinaryImage &Img, VisitT Visit) {
  for (const Segment &Seg : Img.Segments) {
    if (!Seg.isExecutable())
      continue;
    const uint8_t *D = Seg.Data.data();
    forEachOpcode(Seg, 0xE9, 0, 0, 5, [&](size_t I) {
      Visit(Seg.VA + I, relativeTarget(D + I + 1, Seg.VA + I + 5));
    });
    forEachOpcode(Seg, 0x0F, 0xF0, 0x80, 6, [&](size_t I) {
      Visit(Seg.VA + I, relativeTarget(D + I + 2, Seg.VA + I + 6));
    });
  }
}

/// A jump table \p Img's x86-64 code reads, as an instruction names it.
struct TableRead {
  /// The instruction that names the table.
  va_t Source = 0;
  va_t Table = 0;
  /// Whether its slots are 8-byte code addresses, read by the jump itself
  /// (`jmp *table(,%rax,8)`), or 4-byte distances from the table, which a
  /// later `jmp *%rax` of the function adds to its address.
  bool Absolute = false;
};

/// Visit what may be such a read in \p Img's code, matched at every offset.
template <typename VisitT>
void forEachTableRead(const BinaryImage &Img, VisitT Visit) {
  for (const Segment &Seg : Img.Segments) {
    if (!Seg.isExecutable())
      continue;
    const uint8_t *D = Seg.Data.data();
    forEachOpcode(Seg, 0x8D, 0xC7, 0x05, 7, [&](size_t I) {
      Visit(TableRead{Seg.VA + I, relativeTarget(D + I + 2, Seg.VA + I + 6),
                      false});
    });
    forEachOpcode(Seg, 0xFF, 0xFF, 0x24, 7, [&](size_t I) {
      if ((D[I + 2] & 0xC7) == 0xC5)
        Visit(TableRead{Seg.VA + I, relativeTarget(D + I + 3, 0), true});
    });
  }
}

/// The code slot \p Index of \p Read's table names; none where the table's
/// bytes end or lie in code or in memory a program may write.
std::optional<va_t> tableTarget(const BinaryImage &Img, const TableRead &Read,
                                uint32_t Index) {
  const uint64_t Bytes = Read.Absolute ? sizeof(uint64_t) : sizeof(int32_t);
  const va_t Slot = Read.Table + Index * Bytes;
  const Segment *Seg = Img.getSegmentFor(Slot);
  if (!Seg || Seg->isExecutable() || Seg->isWritable())
    return std::nullopt;
  const uint8_t *Data = Img.readVA(Slot, Bytes);
  if (!Data)
    return std::nullopt;
  if (Read.Absolute) {
    uint64_t Target;
    std::memcpy(&Target, Data, sizeof(Target));
    return Target;
  }
  int32_t Distance;
  std::memcpy(&Distance, Data, sizeof(Distance));
  return static_cast<va_t>(Read.Table + static_cast<int64_t>(Distance));
}

/// Whether \p F's code holds `jmp *%reg` where the rules in effect are
/// \p Row, matched at every offset.
bool jumpsThroughRegisterWith(const BinaryImage &Img, const Frame &F,
                              const CFIRow &Row) {
  const ExceptionAddressRange &Code = F.Function->CodeRange;
  const uint8_t *D = Img.readVA(Code.Begin, Code.End - Code.Begin);
  if (!D)
    return false;
  for (uint64_t I = 0; I + 2 <= Code.End - Code.Begin; ++I)
    if (D[I] == 0xFF && (D[I + 1] & 0xF8) == 0xE0)
      if (const std::optional<CFIRow> At = F.rowAt(Code.Begin + I);
          At && *At == Row)
        return true;
  return false;
}

} // namespace

void bindColdFragments(BinaryImage &Img) {
  // The x86 targets are the ones GCC partitions by default; an AArch64 or
  // ARM image's fragments stay functions of their own until one shows them.
  if (Img.IsRelocatable || (Img.Arch != Arch::X86 && Img.Arch != Arch::X64))
    return;
  ExceptionInfo &Info = Img.ExceptionMetadata;
  std::vector<Frame> Frames;
  std::map<const DwarfCIE *, std::optional<CFIRow>> Initial;
  for (size_t Index = 0; Index < Info.Functions.size(); ++Index) {
    const ExceptionFunction &F = Info.Functions[Index];
    if (F.Encoding != ExceptionEncoding::DwarfFDE ||
        F.Kind != RuntimeFunctionKind::Primary || !F.Dwarf ||
        !F.CodeRange.isValid())
      continue;
    const DwarfCIE *CIE = Info.findCIE(F.Dwarf->CIESectionOffset);
    if (!CIE)
      continue;
    const auto [Row, New] = Initial.try_emplace(CIE);
    if (New) {
      CFIRow &Rules = Row->second.emplace();
      if (!applyCFI(CIE->InitialInstructions, std::nullopt, Rules, Rules))
        Row->second.reset();
    }
    if (Row->second)
      Frames.push_back({Index, &F, CIE, &*Row->second});
  }
  llvm::sort(Frames, [](const Frame &A, const Frame &B) {
    return A.Function->CodeRange.Begin < B.Function->CodeRange.Begin;
  });
  // A part that begins with the entry rule is a candidate only when it ends
  // in a trap and nothing names it as a function: a symbol of its own, a
  // direct call, a RIP-relative address or a relocated code pointer.
  std::set<va_t> TrapParts;
  for (const Frame &F : Frames)
    if (!beginsMidFrame(Img, F) && !hasLandingPads(*F.Function) &&
        endsInTrap(Img, F))
      TrapParts.insert(F.Function->CodeRange.Begin);
  if (!TrapParts.empty()) {
    const va_t First = *TrapParts.begin(), Last = *TrapParts.rbegin();
    for (const Symbol &Sym : Img.Symbols)
      if (Sym.IsFunc && Sym.Addr >= First && Sym.Addr <= Last &&
          TrapParts.count(Sym.Addr) &&
          Sym.Name != Symbol::makeFunc(Sym.Addr).Name &&
          !isColdPartName(Sym.Name))
        TrapParts.erase(Sym.Addr);
    if (!TrapParts.empty()) {
      forEachNamedCodeAddress(Img, [&](va_t Target) {
        if (Target >= First && Target <= Last)
          TrapParts.erase(Target);
      });
    }
    for (va_t Slot : Img.CodePtrRelocSlots)
      if (const std::optional<va_t> Target =
              normalizedRelocatedCodeTarget(Img, Slot))
        TrapParts.erase(*Target);
  }
  // Fragments whose code a parent can take as its own: one with landing
  // pads only when the parent takes its call sites too (below).
  std::vector<const Frame *> Fragments;
  for (const Frame &F : Frames)
    if (beginsMidFrame(Img, F) || TrapParts.count(F.Function->CodeRange.Begin))
      Fragments.push_back(&F);
  if (Fragments.empty())
    return;

  std::vector<const Frame *> AllFrames;
  AllFrames.reserve(Frames.size());
  for (const Frame &F : Frames)
    AllFrames.push_back(&F);
  const std::set<const Frame *> FragmentSet(Fragments.begin(), Fragments.end());
  // Each fragment's parents: the frames a direct branch enters it from with
  // the frame the fragment's rules describe at the target.
  std::map<const Frame *, std::set<const Frame *>> Parents;
  const va_t FirstPart = Fragments.front()->Function->CodeRange.Begin;
  const va_t LastPart = Fragments.back()->Function->CodeRange.Begin;
  const va_t LastPartEnd = Fragments.back()->Function->CodeRange.End;
  forEachDirectBranch(Img, [&](va_t Source, va_t Target) {
    // GCC puts the parts it splits off together, far from most targets.
    if (Target < FirstPart || (Target >= LastPart && Target >= LastPartEnd))
      return;
    const Frame *Fragment = frameContaining(Fragments, Target);
    if (!Fragment)
      return;
    const Frame *From = frameContaining(AllFrames, Source);
    if (!From || From == Fragment || FragmentSet.count(From))
      return;
    const std::optional<CFIRow> AtBranch = From->rowAt(Source);
    const std::optional<CFIRow> AtTarget = Fragment->rowAt(Target);
    if (AtBranch && AtTarget && *AtBranch == *AtTarget)
      Parents[Fragment].insert(From);
  });
  // A part that is a whole case of a switch (`case 0: abort();`) is entered
  // through the switch's table alone. Its parent reads a table that names
  // the part among its own code, and jumps through it with the frame the
  // part's rules describe.
  if (Img.Arch == Arch::X64 && llvm::any_of(Fragments, [&](const Frame *F) {
        return !Parents.count(F);
      })) {
    std::map<const Frame *, std::set<const Frame *>> Cases;
    forEachTableRead(Img, [&](const TableRead &Read) {
      const std::optional<va_t> First = tableTarget(Img, Read, 0);
      const Frame *From =
          First ? frameContaining(AllFrames, Read.Source) : nullptr;
      if (!From || FragmentSet.count(From))
        return;
      bool NamesOwnCode = false;
      std::set<std::pair<const Frame *, va_t>> Entered;
      for (uint32_t I = 0; I < limits::kMaxJumpTableEntries; ++I) {
        const std::optional<va_t> Target = tableTarget(Img, Read, I);
        if (!Target)
          break;
        if (From->Function->CodeRange.contains(*Target)) {
          NamesOwnCode = true;
          continue;
        }
        const Frame *Fragment = frameContaining(Fragments, *Target);
        if (!Fragment)
          break;
        Entered.emplace(Fragment, *Target);
      }
      if (!NamesOwnCode)
        return;
      for (const auto &[Fragment, Target] : Entered) {
        if (Parents.count(Fragment))
          continue;
        const std::optional<CFIRow> AtTarget = Fragment->rowAt(Target);
        if (!AtTarget)
          continue;
        const std::optional<CFIRow> AtJump =
            Read.Absolute ? From->rowAt(Read.Source) : std::nullopt;
        if (Read.Absolute ? AtJump && *AtJump == *AtTarget
                          : jumpsThroughRegisterWith(Img, *From, *AtTarget))
          Cases[Fragment].insert(From);
      }
    });
    Parents.merge(Cases);
  }

  std::set<va_t> Bound;
  for (const auto &[Fragment, From] : Parents) {
    if (From.size() != 1)
      continue;
    const Frame &Parent = **From.begin();
    ExceptionFunction &Child = Info.Functions[Fragment->Index];
    ExceptionFunction &Owner = Info.Functions[Parent.Index];
    if (takesCallSites(Owner, Child)) {
      if (Child.Itanium)
        appendCallSites(*Owner.Itanium, *Child.Itanium);
    } else if (hasLandingPads(Child)) {
      continue;
    }
    Child.Kind = RuntimeFunctionKind::Fragment;
    Child.PrimaryFunctionIndex = Parent.Index;
    Info.Functions[Parent.Index].FragmentRanges.push_back(Child.CodeRange);
    Img.ContinuationCodeStarts.insert(Child.CodeRange.Begin);
    Bound.insert(Child.CodeRange.Begin);
  }
  for (ExceptionFunction &F : Info.Functions)
    llvm::sort(F.FragmentRanges, [](const ExceptionAddressRange &A,
                                    const ExceptionAddressRange &B) {
      return A.Begin < B.Begin;
    });
  // A fragment begins no function: the automatic names the frame index and
  // the FDEs gave its start go.  A name the image gives it (`foo.cold`)
  // stays, for the code it labels.
  llvm::erase_if(Img.Symbols, [&](const Symbol &Sym) {
    return Sym.IsFunc && Bound.count(Sym.Addr) &&
           Sym.Name == Symbol::makeFunc(Sym.Addr).Name;
  });
}

} // namespace neverd::dwarf_eh
