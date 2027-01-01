//===- CortexM.cpp - Binary files a Cortex-M vector table opens -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/Raw/CortexM.h"

#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <array>
#include <limits>

namespace neverd {
namespace {

#define NEVERD_CORTEX_M_LIMIT(Id, Value)                                       \
  constexpr uint64_t kCortexM##Id = Value;
#include "neverd/loader/Raw/RawFingerprints.def"

struct StackRange {
  uint64_t Low, High;
};

constexpr StackRange CortexMStacks[] = {
#define NEVERD_CORTEX_M_STACK(Low, High) {Low, High},
#include "neverd/loader/Raw/RawFingerprints.def"
};

constexpr size_t ResetVector = 1, HardFaultVector = 3;
constexpr uint16_t ErasedHalfword = 0xffff;

uint32_t wordAt(llvm::ArrayRef<uint8_t> Bytes, uint64_t Offset) {
  return llvm::support::endian::read32le(Bytes.data() + Offset);
}

uint16_t halfwordAt(llvm::ArrayRef<uint8_t> Bytes, uint64_t Offset) {
  return llvm::support::endian::read16le(Bytes.data() + Offset);
}

/// Whether the image, mapped at \p Base, starts code at \p Handler: a
/// halfword past the architectural exceptions' words that neither erased
/// nor blank flash holds.
bool startsCode(llvm::ArrayRef<uint8_t> Bytes, va_t Base, va_t Handler) {
  if (Handler < Base || Handler % 2)
    return false;
  const uint64_t Offset = Handler - Base;
  if (Offset < kCortexMArchitecturalWords * 4 || Offset > Bytes.size() - 2)
    return false;
  const uint16_t First = halfwordAt(Bytes, Offset);
  return First != 0 && First != ErasedHalfword;
}

/// The handlers of the architectural exceptions, without the Thumb bit.
std::vector<va_t> architecturalHandlers(llvm::ArrayRef<uint8_t> Bytes) {
  std::vector<va_t> Handlers;
  const size_t Words =
      std::min<size_t>(kCortexMArchitecturalWords, Bytes.size() / 4);
  const uint32_t Reset = wordAt(Bytes, ResetVector * 4);
  for (size_t I = ResetVector; I < Words; ++I) {
    // Erased flash in a word the table check does not read is no handler,
    // nor is anything far from the others.
    const uint32_t Word = wordAt(Bytes, I * 4);
    const uint32_t Distance = Word > Reset ? Word - Reset : Reset - Word;
    if ((Word & 1) && Distance <= kCortexMHandlerSpread)
      Handlers.push_back(Word & ~uint32_t(1));
  }
  llvm::sort(Handlers);
  Handlers.erase(std::unique(Handlers.begin(), Handlers.end()), Handlers.end());
  return Handlers;
}

/// Offsets of the image's strings: runs of printable bytes, as long as a
/// string must be, that end in a NUL and do not continue one before them.
std::vector<uint64_t> stringStarts(llvm::ArrayRef<uint8_t> Bytes) {
  const auto Printable = [](uint8_t Byte) {
    return (Byte >= 0x20 && Byte < 0x7f) || Byte == '\t' || Byte == '\n' ||
           Byte == '\r';
  };
  std::vector<uint64_t> Starts;
  uint64_t Run = 0;
  for (uint64_t I = 0; I < Bytes.size(); ++I) {
    if (Printable(Bytes[I])) {
      ++Run;
      continue;
    }
    if (Bytes[I] == 0 && Run >= kCortexMMinStringBytes)
      Starts.push_back(I - Run);
    Run = 0;
  }
  return Starts;
}

/// Offsets the image's Thumb-2 BL instructions call, wherever an aligned
/// halfword pair encodes one; relative branches read the same at any base.
std::vector<uint64_t> callTargets(llvm::ArrayRef<uint8_t> Bytes) {
  std::vector<uint64_t> Targets;
  for (uint64_t I = 0; I + 4 <= Bytes.size(); I += 2) {
    const uint16_t High = halfwordAt(Bytes, I);
    const uint16_t Low = halfwordAt(Bytes, I + 2);
    if ((High & 0xf800) != 0xf000 || (Low & 0xd000) != 0xd000)
      continue;
    const uint32_t S = (High >> 10) & 1;
    const uint32_t I1 = ~(((Low >> 13) & 1) ^ S) & 1;
    const uint32_t I2 = ~(((Low >> 11) & 1) ^ S) & 1;
    const uint32_t Offset = (S << 24) | (I1 << 23) | (I2 << 22) |
                            ((High & 0x3ffu) << 12) | ((Low & 0x7ffu) << 1);
    const int64_t Target =
        static_cast<int64_t>(I) + 4 + llvm::SignExtend64<25>(Offset);
    if (Target >= 0 && static_cast<uint64_t>(Target) + 2 <= Bytes.size())
      Targets.push_back(static_cast<uint64_t>(Target));
  }
  llvm::sort(Targets);
  Targets.erase(std::unique(Targets.begin(), Targets.end()), Targets.end());
  return Targets;
}

/// For each base Low + k * kCortexMTableAlignment up to High, how many of
/// \p Values land on one of \p Offsets.  Offsets are grouped by their
/// residue modulo the alignment, which a value's residue selects.
void countLandings(llvm::ArrayRef<uint64_t> Values,
                   llvm::ArrayRef<uint64_t> Offsets, va_t Low, va_t High,
                   std::vector<unsigned> &Votes) {
  std::array<std::vector<uint64_t>, kCortexMTableAlignment> ByResidue;
  for (const uint64_t Offset : Offsets)
    ByResidue[Offset % kCortexMTableAlignment].push_back(Offset);
  for (const uint64_t Value : Values) {
    if (Value < Low)
      continue;
    // Value = Base + Offset with Low <= Base <= High.
    const auto &Group = ByResidue[(Value - Low) % kCortexMTableAlignment];
    const uint64_t Least = Value > High ? Value - High : 0;
    const uint64_t Most = Value - Low;
    for (auto It = llvm::lower_bound(Group, Least);
         It != Group.end() && *It <= Most; ++It)
      ++Votes[(Value - *It - Low) / kCortexMTableAlignment];
  }
}

} // namespace

bool isCortexMVectorTable(llvm::ArrayRef<uint8_t> Bytes) {
  if (Bytes.size() < kCortexMWords * 4)
    return false;
  std::array<uint32_t, kCortexMWords> Word;
  for (size_t I = 0; I < kCortexMWords; ++I)
    Word[I] = wordAt(Bytes, I * 4);
  const uint32_t Stack = Word[0];
  if (Stack % 4 != 0 || llvm::none_of(CortexMStacks, [&](StackRange R) {
        return Stack >= R.Low && Stack < R.High;
      }))
    return false;
  if (!(Word[ResetVector] & 1) || !(Word[HardFaultVector] & 1))
    return false;
  uint32_t Low = Word[ResetVector], High = Word[ResetVector];
  for (size_t I = 1; I < kCortexMWords; ++I) {
    const bool Reserved = I >= kCortexMFirstReserved &&
                          I < kCortexMFirstReserved + kCortexMReserved;
    if (Reserved ? Word[I] != 0 : Word[I] != 0 && !(Word[I] & 1))
      return false;
    if (Word[I] != 0) {
      Low = std::min(Low, Word[I]);
      High = std::max(High, Word[I]);
    }
  }
  return High - Low <= kCortexMHandlerSpread;
}

std::optional<CortexMPlacement>
placeCortexMImage(llvm::ArrayRef<uint8_t> Bytes) {
  if (!isCortexMVectorTable(Bytes))
    return std::nullopt;
  CortexMPlacement Placement;
  Placement.Entry = wordAt(Bytes, ResetVector * 4) & ~uint32_t(1);
  // Without other evidence: the lowest boundary of the image's size.
  Placement.Base = Placement.Entry & ~(llvm::PowerOf2Ceil(Bytes.size()) - 1);

  // The table sits at an aligned address before every handler, and every
  // handler lies in the image: those bases are the candidates.
  const std::vector<va_t> Handlers = architecturalHandlers(Bytes);
  const uint64_t Size = Bytes.size();
  const va_t Lowest = Handlers.front(), Highest = Handlers.back();
  if (Lowest < kCortexMArchitecturalWords * 4)
    return Placement;
  const va_t Least = Highest + 2 > Size ? llvm::alignTo(Highest + 2 - Size,
                                                        kCortexMTableAlignment)
                                        : 0;
  const va_t Most = llvm::alignDown(Lowest - kCortexMArchitecturalWords * 4,
                                    kCortexMTableAlignment);
  if (Least > Most)
    return Placement;
  const uint64_t Count = (Most - Least) / kCortexMTableAlignment + 1;

  // The image's absolute addresses: every aligned word, once each.
  std::vector<uint64_t> Values;
  Values.reserve(Size / 4);
  for (uint64_t Offset = kCortexMArchitecturalWords * 4; Offset + 4 <= Size;
       Offset += 4)
    Values.push_back(wordAt(Bytes, Offset));
  llvm::sort(Values);
  Values.erase(std::unique(Values.begin(), Values.end()), Values.end());
  std::vector<uint64_t> Code;
  for (const uint64_t Value : Values)
    if (Value & 1)
      Code.push_back(Value - 1);

  std::vector<unsigned> Votes(Count, 0);
  countLandings(Values, stringStarts(Bytes), Least, Most, Votes);
  countLandings(Code, callTargets(Bytes), Least, Most, Votes);

  std::optional<uint64_t> Best, PowerOfTwo;
  unsigned RunnerUp = 0;
  for (uint64_t K = 0; K < Count; ++K) {
    const va_t Base = Least + K * kCortexMTableAlignment;
    if (!llvm::all_of(Handlers, [&](va_t Handler) {
          return startsCode(Bytes, Base, Handler);
        }))
      continue;
    if (Base == Placement.Base)
      PowerOfTwo = K;
    if (!Best || Votes[K] > Votes[*Best]) {
      if (Best)
        RunnerUp = std::max(RunnerUp, Votes[*Best]);
      Best = K;
    } else {
      RunnerUp = std::max(RunnerUp, Votes[K]);
    }
  }
  if (!Best)
    return Placement;
  Placement.Votes = Votes[*Best];
  Placement.RunnerUpVotes = RunnerUp;
  Placement.Confirmed = Placement.Votes >= kCortexMMinPlacementVotes &&
                        Placement.Votes >= kCortexMPlacementMargin * RunnerUp;
  if (Placement.Confirmed)
    Placement.Base = Least + *Best * kCortexMTableAlignment;
  else if (!PowerOfTwo)
    // The size's boundary puts a handler on no code; the lowest base that
    // does not is the nearest reading of the table alone.
    for (uint64_t K = 0; K < Count; ++K) {
      const va_t Base = Least + K * kCortexMTableAlignment;
      if (llvm::all_of(Handlers, [&](va_t Handler) {
            return startsCode(Bytes, Base, Handler);
          })) {
        Placement.Base = Base;
        break;
      }
    }
  return Placement;
}

std::vector<CortexMVector> readCortexMVectors(llvm::ArrayRef<uint8_t> Bytes,
                                              va_t Base) {
  std::vector<CortexMVector> Vectors;
  if (!isCortexMVectorTable(Bytes))
    return Vectors;
  // The table ends before the first code a handler starts.
  uint64_t End = std::min<uint64_t>(kCortexMMaxWords * 4, Bytes.size() & ~3u);
  for (uint64_t Offset = ResetVector * 4; Offset + 4 <= End; Offset += 4) {
    const uint32_t Word = wordAt(Bytes, Offset);
    const unsigned Exception = static_cast<unsigned>(Offset / 4);
    if (Word == 0)
      continue;
    const va_t Handler = Word & ~uint32_t(1);
    if (!(Word & 1) || !startsCode(Bytes, Base, Handler) ||
        Handler - Base < Offset + 4) {
      // An architectural word is a handler or unused; an interrupt's word
      // that is neither ends the table.
      if (Exception < kCortexMArchitecturalWords)
        continue;
      break;
    }
    End = std::min<uint64_t>(End, Handler - Base);
    Vectors.push_back({Exception, Handler});
  }
  return Vectors;
}

std::vector<std::pair<va_t, va_t>>
cortexMVectorTables(const BinaryImage &Image) {
  std::vector<std::pair<va_t, va_t>> Tables;
  if (Image.Arch != Arch::ARM || !Image.ARMMicrocontrollerProfile)
    return Tables;
  std::vector<va_t> Starts;
  for (const Segment &Seg : Image.Segments)
    Starts.push_back(Seg.VA);
  for (const Section &Sec : Image.Sections)
    Starts.push_back(Sec.VA);
  llvm::sort(Starts);
  Starts.erase(std::unique(Starts.begin(), Starts.end()), Starts.end());
  for (const va_t At : Starts) {
    const Segment *Seg = Image.getSegmentFor(At);
    if (!Seg || At - Seg->VA >= Seg->Data.size())
      continue;
    const llvm::ArrayRef<uint8_t> Bytes =
        llvm::ArrayRef(Seg->Data).drop_front(At - Seg->VA);
    if (!isCortexMVectorTable(Bytes))
      continue;
    // It ends before the first code a handler starts, and before an
    // interrupt's word that is neither a handler nor unused.
    uint64_t End =
        std::min<uint64_t>(kCortexMMaxWords * sizeof(uint32_t), Bytes.size());
    va_t Last = At;
    for (uint64_t Offset = ResetVector * sizeof(uint32_t);
         Offset + sizeof(uint32_t) <= End; Offset += sizeof(uint32_t)) {
      const uint32_t Word = wordAt(Bytes, Offset);
      if (Word == 0)
        continue;
      const va_t Handler = Word & ~uint32_t(1);
      if ((Word & 1) && Image.isCodeRange(Handler, sizeof(uint16_t))) {
        Last = At + Offset + sizeof(uint32_t);
        if (Handler > At)
          End = std::min<uint64_t>(End, Handler - At);
      } else if (Offset >= kCortexMArchitecturalWords * sizeof(uint32_t)) {
        break;
      }
    }
    if (Last != At)
      Tables.emplace_back(At, Last);
  }
  return Tables;
}

bool isCortexMResetEntry(const BinaryImage &Image) {
  for (const auto &Table : cortexMVectorTables(Image)) {
    const auto *Reset = Image.readVA(Table.first + ResetVector * 4, 4);
    if (Reset &&
        (llvm::support::endian::read32le(Reset) & ~uint32_t(1)) ==
            Image.Entry &&
        Image.isCodeRange(Image.Entry, sizeof(uint16_t)))
      return true;
  }
  return false;
}

std::vector<va_t> readCortexMCodePointers(llvm::ArrayRef<uint8_t> Bytes,
                                          va_t Base) {
  std::vector<va_t> Targets;
  if (!isCortexMVectorTable(Bytes))
    return Targets;
  const uint64_t Size = Bytes.size() & ~uint64_t(3);
  // The literals the code loads: LDR (literal), 16- and 32-bit.
  std::vector<bool> Loaded(Size / 4, false);
  for (uint64_t I = 0; I + 2 <= Size; I += 2) {
    const uint16_t High = halfwordAt(Bytes, I);
    const uint64_t PC = (I + 4) & ~uint64_t(3);
    std::optional<uint64_t> Literal;
    if ((High & 0xf800) == 0x4800) {
      Literal = PC + (High & 0xffu) * 4;
    } else if ((High & 0xff7f) == 0xf85f && I + 4 <= Size) {
      const uint64_t Offset = halfwordAt(Bytes, I + 2) & 0xfffu;
      if (High & 0x80)
        Literal = PC + Offset;
      else if (Offset <= PC)
        Literal = PC - Offset;
    }
    if (Literal && *Literal % 4 == 0 && *Literal + 4 <= Size)
      Loaded[*Literal / 4] = true;
  }
  const auto Points = [&](uint64_t Slot) -> std::optional<va_t> {
    const uint32_t Word = wordAt(Bytes, Slot);
    if (!(Word & 1) || !startsCode(Bytes, Base, Word & ~uint32_t(1)))
      return std::nullopt;
    return Word & ~uint32_t(1);
  };
  // What a function follows: the end of other code, a literal pool, or
  // padding.
  const auto FollowsEnd = [&](uint64_t Offset) {
    const uint16_t Last = halfwordAt(Bytes, Offset - 2);
    if (Last == 0x4770 || (Last & 0xff87) == 0x4700 ||
        (Last & 0xff00) == 0xbd00 || (Last & 0xf800) == 0xe000 ||
        Last == 0xbf00 || Last == 0)
      return true;
    if (Offset < 4)
      return false;
    const uint16_t First = halfwordAt(Bytes, Offset - 4);
    return (First == 0xe8bd && (Last & 0x8000)) ||
           (First == 0xf85d && Last == 0xfb04) ||
           ((First & 0xf800) == 0xf000 && (Last & 0xd000) == 0x9000) ||
           (Offset % 4 == 0 && Loaded[Offset / 4 - 1]);
  };
  const uint64_t TableEnd = kCortexMArchitecturalWords * 4;
  for (uint64_t Slot = TableEnd; Slot + 4 <= Size; Slot += 4) {
    const auto Target = Points(Slot);
    if (!Target)
      continue;
    const bool InTable = (Slot >= TableEnd + 4 && Points(Slot - 4)) ||
                         (Slot + 8 <= Size && Points(Slot + 4));
    if ((!Loaded[Slot / 4] && !InTable) || !FollowsEnd(*Target - Base))
      continue;
    Targets.push_back(*Target);
  }
  llvm::sort(Targets);
  Targets.erase(std::unique(Targets.begin(), Targets.end()), Targets.end());
  return Targets;
}

std::string cortexMHandlerName(unsigned Exception) {
  switch (Exception) {
#define NEVERD_CORTEX_M_EXCEPTION(Number, Handler)                             \
  case Number:                                                                 \
    return Handler;
#include "neverd/loader/Raw/RawFingerprints.def"
  default:
    break;
  }
  if (Exception >= kCortexMArchitecturalWords)
    return "IRQ" + std::to_string(Exception - kCortexMArchitecturalWords) +
           "_Handler";
  return "Exception" + std::to_string(Exception) + "_Handler";
}

} // namespace neverd
