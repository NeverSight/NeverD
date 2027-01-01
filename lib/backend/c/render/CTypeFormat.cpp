//===- CTypeFormat.cpp - Type to C string formatting ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Type-to-C-string formatting implementation.
///
//===----------------------------------------------------------------------===//

#include "neverd/backend/c/render/CTypeFormat.h"

#include "../CIdentifier.h"
#include "../WindowsPrintf.h"

#include "neverd/Limits.h"
#include "neverd/backend/Limits.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/SourceFrameBytes.h"
#include "neverd/ir/SourceImageBytes.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/AArch64/AArch64SVEVector.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ReadOnlyBytes.h"
#include "neverd/loader/RelocationProvenance.h"
#include "neverd/loader/StringLiteralSymbols.h"
#include "neverd/loader/X86LinuxPatchSites.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/StringScan.h"
#include "neverd/types/LocalTypes.h"
#include "neverd/types/TypeRender.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/Type.h"
#include "llvm/Support/ConvertUTF.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/Support/MD5.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <cctype>
#include <functional>
#include <iterator>
#include <stdexcept>
#include <string>

namespace neverd {

std::string escapeCString(llvm::StringRef Str) {
  std::string Result;
  Result.reserve(Str.size());
  for (unsigned char Ch : Str) {
    switch (Ch) {
    case '\n':
      Result += "\\n";
      break;
    case '\t':
      Result += "\\t";
      break;
    case '\r':
      Result += "\\r";
      break;
    case '\\':
      Result += "\\\\";
      break;
    case '"':
      Result += "\\\"";
      break;
    case '?':
      // Avoid trigraph translation in C11 consumers of arbitrary bytes.
      Result += "\\?";
      break;
    default:
      if (Ch >= 32 && Ch < 127) {
        Result += static_cast<char>(Ch);
      } else {
        // Hex escapes consume any following hex digits, and a short NUL
        // escape consumes following octal digits. Exactly three octal
        // digits encode one byte regardless of the next byte's spelling.
        Result += '\\';
        Result += static_cast<char>('0' + (Ch >> 6));
        Result += static_cast<char>('0' + ((Ch >> 3) & 7));
        Result += static_cast<char>('0' + (Ch & 7));
      }
      break;
    }
  }
  return Result;
}

bool isStringLiteralText(llvm::StringRef Text) {
  for (llvm::StringRef Prefix : {"\"", "L\"", "u8\"", "u\"", "U\""})
    if (Text.starts_with(Prefix))
      return true;
  return false;
}

namespace {
/// Whether the image's strings end with a NUL.  Go keeps a string as a
/// pointer and a length and its linker packs their bytes without
/// terminators, so a NUL-terminated read of a Go image's data is text by
/// coincidence, or the start of another object such as a type descriptor.
bool terminatesStrings(const BinaryImage &Img) {
  return Img.ExceptionMetadata.Runtime.Runtime != SourceLanguageRuntime::Go;
}

/// The characters that end a trigraph after `??`, which C reads as one
/// other character (`??)` as `]`).
constexpr llvm::StringLiteral TrigraphEnds = "=/'()!<>-";

/// Appends the character \p Ch to a C literal's text, escaped where C needs
/// it; false for a character a literal does not show, a control or one
/// past ASCII.
bool appendLiteralCharacter(uint32_t Ch, std::string &Out) {
  if (Ch < 0x80 && TrigraphEnds.contains(static_cast<char>(Ch)) &&
      llvm::StringRef(Out).ends_with("??"))
    Out.insert(Out.size() - 1, "\\");
  switch (Ch) {
  case '\\':
    Out += "\\\\";
    return true;
  case '"':
    Out += "\\\"";
    return true;
  case '\n':
    Out += "\\n";
    return true;
  case '\t':
    Out += "\\t";
    return true;
  case '\r':
    Out += "\\r";
    return true;
  default:
    if (Ch < 0x20 || Ch > 0x7E)
      return false;
    Out += static_cast<char>(Ch);
    return true;
  }
}

/// Whether a guessed literal shows \p Ch, past ASCII, as text: a character
/// of the scripts, punctuation and symbols text commonly holds. Controls,
/// marks with nothing to combine with, characters that hide or reorder text,
/// private use and noncharacters are not text.
bool isShownTextCharacter(uint32_t Ch) {
  static constexpr std::pair<uint32_t, uint32_t> Shown[] = {
      {0x00A1, 0x00AC},  {0x00AE, 0x024F},   {0x0370, 0x03FF},
      {0x0400, 0x052F},  {0x0E00, 0x0E7F},   {0x1100, 0x11FF},
      {0x1E00, 0x1FFF},  {0x2010, 0x2027},   {0x2030, 0x205E},
      {0x2070, 0x20CF},  {0x2100, 0x27BF},   {0x2E80, 0x2FDF},
      {0x3000, 0x33FF},  {0x3400, 0x4DBF},   {0x4E00, 0x9FFF},
      {0xAC00, 0xD7A3},  {0xF900, 0xFAFF},   {0xFE30, 0xFE4F},
      {0xFF01, 0xFFEF},  {0x1F300, 0x1FAFF}, {0x20000, 0x2FA1F},
      {0x30000, 0x3134F}};
  return llvm::any_of(Shown, [&](const auto &Range) {
    return Ch >= Range.first && Ch <= Range.second;
  });
}

/// Appends the UTF-8 character \p Bytes begin with to a literal's text, as
/// its own bytes: how many it takes, or 0 for an ill-formed sequence or a
/// character a literal does not show.
size_t appendUTF8Character(const uint8_t *Bytes, size_t Size,
                           std::string &Out) {
  const uint8_t Lead = Bytes[0];
  size_t Length;
  uint32_t Ch, Least;
  if (Lead >= 0xC2 && Lead <= 0xDF) {
    Length = 2, Ch = Lead & 0x1F, Least = 0x80;
  } else if (Lead >= 0xE0 && Lead <= 0xEF) {
    Length = 3, Ch = Lead & 0x0F, Least = 0x800;
  } else if (Lead >= 0xF0 && Lead <= 0xF4) {
    Length = 4, Ch = Lead & 0x07, Least = 0x10000;
  } else {
    return 0;
  }
  if (Size < Length)
    return 0;
  for (size_t I = 1; I < Length; ++I) {
    if ((Bytes[I] & 0xC0) != 0x80)
      return 0;
    Ch = (Ch << 6) | (Bytes[I] & 0x3F);
  }
  if (Ch < Least || !isShownTextCharacter(Ch))
    return 0;
  Out.append(reinterpret_cast<const char *>(Bytes), Length);
  return Length;
}

/// UTF-16 surrogates: a high one then a low one write a character past the
/// Basic Multilingual Plane, and C names neither alone.
constexpr uint32_t HighSurrogateFirst = 0xD800, HighSurrogateLast = 0xDBFF;
constexpr uint32_t LowSurrogateFirst = 0xDC00, LowSurrogateLast = 0xDFFF;
constexpr uint32_t FirstSupplementaryCode = 0x10000;

/// Appends the character \p Ch of a literal a symbol states, which may hold
/// any character: as a guessed literal shows it where that can, else as an
/// escape.  An octal escape takes three digits, so no character after it
/// joins it.  False for what C cannot write: a lone UTF-16 surrogate, or a
/// code past Unicode.
bool appendStatedLiteralCharacter(uint32_t Ch, std::string &Out) {
  constexpr uint32_t LastByte = 0xFF, LastBMP = 0xFFFF, LastCode = 0x10FFFF;
  if (appendLiteralCharacter(Ch, Out))
    return true;
  if (Ch <= LastByte) {
    Out += '\\';
    Out += static_cast<char>('0' + (Ch >> 6));
    Out += static_cast<char>('0' + ((Ch >> 3) & 7));
    Out += static_cast<char>('0' + (Ch & 7));
    return true;
  }
  if (Ch >= HighSurrogateFirst && Ch <= LowSurrogateLast)
    return false;
  if (Ch <= LastBMP) {
    Out += "\\u" + llvm::utohexstr(Ch, /*LowerCase=*/false, 4);
    return true;
  }
  if (Ch > LastCode)
    return false;
  Out += "\\U" + llvm::utohexstr(Ch, /*LowerCase=*/false, 8);
  return true;
}
} // namespace

void CDataSymbolSizes::index(const BinaryImage &Image) {
  if (Indexed == &Image)
    return;
  Indexed = nullptr;
  Objects.clear();
  LiteralNames.clear();
  for (const Symbol &Sym : Image.Symbols) {
    if (Sym.IsFunc)
      continue;
    if (Sym.Size)
      Objects.push_back({Sym.Addr, Sym.Size, 0});
    if (Image.isCOFF() && isStringLiteralName(Sym.Name))
      LiteralNames.emplace_back(Sym.Addr, Sym.Name);
  }
  // At the same address prefer the first symbol, as stringLiteralSymbolAt.
  llvm::stable_sort(LiteralNames, [](const auto &A, const auto &B) {
    return A.first < B.first;
  });
  // Equal aliases agree. Keep different extents at the same address, even
  // though only the largest matters to the image object's storage.
  const auto Before = [](const Object &A, const Object &B) {
    return A.Start != B.Start ? A.Start < B.Start : A.Size > B.Size;
  };
  if (!llvm::is_sorted(Objects, Before))
    llvm::sort(Objects, Before);
  Objects.erase(std::unique(Objects.begin(), Objects.end(),
                            [](const Object &A, const Object &B) {
                              return A.Start == B.Start && A.Size == B.Size;
                            }),
                Objects.end());
  va_t Last = 0;
  for (auto &O : Objects) {
    // The original containment test uses subtraction and cannot wrap.
    Last = std::max(Last, O.Start + std::min(O.Size - 1, InvalidVA - O.Start));
    O.Reach = Last;
  }
  Indexed = &Image;
}

std::vector<CDataSymbolSizes::Object>::const_iterator
CDataSymbolSizes::lowerBound(const BinaryImage &Image, va_t Address) {
  index(Image);
  return llvm::lower_bound(Objects, Address, [](const Object &O, va_t Addr) {
    return O.Start < Addr;
  });
}

uint64_t CDataSymbolSizes::largestAt(const BinaryImage &Image, va_t Address) {
  const auto It = lowerBound(Image, Address);
  return It != Objects.end() && It->Start == Address ? It->Size : 0;
}

llvm::StringRef CDataSymbolSizes::literalNameAt(const BinaryImage &Image,
                                                va_t Address) {
  if (!Image.isCOFF())
    return {};
  index(Image);
  const auto It = llvm::lower_bound(
      LiteralNames, Address,
      [](const auto &Entry, va_t Addr) { return Entry.first < Addr; });
  return It != LiteralNames.end() && It->first == Address ? It->second
                                                          : llvm::StringRef();
}

bool CDataSymbolSizes::permitsLiteral(const BinaryImage &Image, va_t Address,
                                      uint64_t Size) {
  const auto It = lowerBound(Image, Address);
  // A shorter, later object can hide a containing one in address order.
  if (It != Objects.begin() && std::prev(It)->Reach >= Address)
    return false;
  if (It == Objects.end() || It->Start != Address)
    return true;
  const auto Next = std::next(It);
  return It->Size == Size && (Next == Objects.end() || Next->Start != Address);
}

static bool hasKernelLogPrefix(const BinaryImage &Img,
                               llvm::ArrayRef<uint8_t> Bytes) {
  return (Img.AArch64LinuxKernel || Img.X86LinuxSites) && Bytes.size() >= 3 &&
         Bytes[0] == 1 &&
         ((Bytes[1] >= '0' && Bytes[1] <= '7') || Bytes[1] == 'c');
}

static std::optional<std::string>
readImageLiteral(const BinaryImage *Img, va_t Addr, bool AllowEmpty,
                 bool Narrow, const RelocationProvenanceIndex *Relocations,
                 CDataSymbolSizes *Sizes, uint64_t RequiredBytes) {
  // The image's own headers describe the image that runs, not this file:
  // none of their bytes is a literal (BinaryImage::imageBaseOffset).
  if (!Img || Addr == 0 || Addr == InvalidVA || Img->imageBaseOffset(Addr))
    return std::nullopt;
  if (Img->findImportAt(Addr) || !terminatesStrings(*Img))
    return std::nullopt;
  // Data a linker placed in the code segment (`.rodata` in the R+X mapping
  // of an Android image) is still data: the finest provenance decides.
  const Segment *Seg = Img->getSegmentFor(Addr);
  if (!Seg || !Seg->isReadable() || Seg->isWritable() ||
      Img->isCodeAddress(Addr))
    return std::nullopt;
  // A file header or an alignment gap is mapped but holds no program data: a
  // small integer in an image loaded at zero lands there.
  if (!Img->hasObjectDataProvenance(Addr))
    return std::nullopt;
  const auto Escape = appendLiteralCharacter;
  const uint64_t Off = Addr - Seg->VA;
  if (Off >= Seg->Data.size())
    return std::nullopt;
  const uint8_t *Base = Seg->Data.data() + Off;
  if (!AllowEmpty && !*Base)
    return std::nullopt;
  // A mapped ELF header can follow the text. It cannot supply even
  // the terminating byte of a literal.
  const size_t Remain = Img->bytesBeforeELFHeaders(
      *Seg, Addr,
      std::min(Seg->Data.size() - static_cast<size_t>(Off),
               ::neverd::limits::backend::kCTypeFormatStringWindow));
  // A sized data object that holds the bytes must be the string itself.  A
  // literal shorter than its object would leave the bytes past it unread: a
  // struct of a short number and a null pointer reads as a one-character
  // wide string.
  auto IsOwnObject = [&](size_t Extent) {
    if (Sizes)
      return Sizes->permitsLiteral(*Img, Addr, Extent);
    for (const Symbol &Sym : Img->Symbols) {
      if (Sym.IsFunc || !Sym.Size || Addr < Sym.Addr ||
          Addr - Sym.Addr >= Sym.Size)
        continue;
      if (Sym.Addr != Addr || Sym.Size != Extent)
        return false;
    }
    return true;
  };
  auto HasStableBytes = [&](size_t Extent) {
    if ((RequiredBytes && Extent != RequiredBytes) ||
        Extent > InvalidVA - Addr || !IsOwnObject(Extent) ||
        overlapsRuntimeCallablePointerSlot(*Img, Addr, Extent, Relocations))
      return false;
    // Pointer tables can look like short ASCII/UTF-16 strings at one load
    // address. A fixup, including one beginning before this candidate, makes
    // those bytes unsuitable for replacement by a string literal. Use the
    // loader's shared storage-provenance query for every supported format.
    // The query names where a slot begins, and no data slot is wider than a
    // pointer: one that begins a pointer's width before the candidate ends
    // where it starts (the last entry of a table of 32-bit pointers to the
    // strings right after it).
    const uint32_t PointerBytes = Img->getPointerSize();
    const va_t Reach = PointerBytes ? PointerBytes - 1 : 7;
    const va_t First = Addr >= Reach ? Addr - Reach : 0;
    return !hasRelocationProvenanceIn(*Img, First, Addr + Extent, Relocations);
  };
  if (!Narrow && Remain >= 2 && Base[1] == 0) {
    // UTF-16 text: a wide literal where wchar_t is 16 bits wide (Windows),
    // else a UTF-16 literal, whose code units are the image's bytes on every
    // C11 compiler (a wide literal's would be 32 bits wide).
    const char *Prefix = Img->isCOFF() ? "L\"" : "u\"";
    std::string Body;
    unsigned N = 0;
    for (size_t I = 0; I + 1 < Remain; I += 2, ++N) {
      const uint16_t Unit = readLE<uint16_t>(Base + I);
      if (Unit == 0) {
        if (!HasStableBytes(I + 2))
          return std::nullopt;
        if (N == 0)
          return AllowEmpty
                     ? std::optional<std::string>(std::string(Prefix) + "\"")
                     : std::nullopt;
        return Prefix + Body + "\"";
      }
      if (!Escape(Unit, Body))
        return std::nullopt;
    }
  }
  // printk prefixes a log level with KERN_SOH. Three octal digits keep
  // the following level digit separate from the escape in both C views.
  const bool LogPrefix = hasKernelLogPrefix(*Img, {Base, Remain});
  // UTF-8 text keeps its bytes: the narrow execution character set C
  // compilers default to spells them as the source does.
  std::string Body = LogPrefix ? "\\001" : "";
  unsigned N = 0;
  for (size_t I = LogPrefix ? 1 : 0; I < Remain; ++N) {
    const uint8_t Ch = Base[I];
    if (Ch == 0) {
      if (!HasStableBytes(I + 1))
        return std::nullopt;
      if (LogPrefix) {
        const bool Stable = Img->X86LinuxSites
                                ? isX86LinuxLogData(*Img, Addr, I + 1)
                                : Img->readOnlyAfterRelocations(Addr, I + 1) &&
                                      !Img->hasBytePatchIn(Addr, I + 1);
        if (!Stable)
          return std::nullopt;
      }
      if (N == 0)
        return AllowEmpty ? std::optional<std::string>("\"\"") : std::nullopt;
      return "\"" + Body + "\"";
    }
    if (Ch >= 0x80) {
      const size_t Length = appendUTF8Character(Base + I, Remain - I, Body);
      if (!Length)
        return std::nullopt;
      I += Length;
      continue;
    }
    if (!Escape(Ch, Body))
      return std::nullopt;
    ++I;
  }
  return std::nullopt;
}

std::optional<std::string>
imageStringLiteral(const BinaryImage *Img, va_t Addr, bool AllowEmpty,
                   bool Narrow, const RelocationProvenanceIndex *Relocations,
                   CDataSymbolSizes *Sizes) {
  return readImageLiteral(Img, Addr, AllowEmpty, Narrow, Relocations, Sizes,
                          /*RequiredBytes=*/0);
}

bool CDataSymbolSizes::identifiesLiteral(const BinaryImage &Image,
                                         const DebugContext *Dbg,
                                         va_t Address) {
  // A debug declaration of an ordinary object cannot turn into a literal
  // just because some of its bytes read as text.
  if (Dbg)
    if (const auto Data = Dbg->resolveDataObject(Address);
        Data && !Data->Name.empty())
      return symbolStringLiteralAt(Image, Address, Data->Name).has_value();
  if (largestAt(Image, Address))
    return true;
  const llvm::StringRef Name = literalNameAt(Image, Address);
  if (!Name.empty())
    return symbolStringLiteralAt(Image, Address, Name).has_value();
  // A complete read-only section (or segment in a sectionless image)
  // also bounds an unnamed object. A suffix ending at the same terminator
  // is still an interior pointer. Use the same narrow / wide byte count
  // as the literal reader, including the terminator and empty strings.
  const auto *Section = Image.getSectionFor(Address);
  const auto *Segment = Image.getSegmentFor(Address);
  if (!Segment || (Section ? Section->VA : Segment->VA) != Address)
    return false;
  const uint64_t Size = Section ? Section->Size : Segment->Size;
  return Size && readImageLiteral(&Image, Address, /*AllowEmpty=*/true,
                                  /*Narrow=*/false, nullptr, this, Size);
}

std::optional<std::string>
stringLiteralAt(const BinaryImage *Img, const DebugContext *Dbg, va_t Addr,
                bool AllowEmpty, const RelocationProvenanceIndex *Relocations,
                CDataSymbolSizes *Sizes) {
  auto Text =
      imageStringLiteral(Img, Addr, AllowEmpty, false, Relocations, Sizes);
  if (Text && Text->front() == '"')
    return Text;
  if (!Img || Addr == 0 || Addr == InvalidVA)
    return std::nullopt;
  if (const Segment *Seg = Img->getSegmentFor(Addr); !Seg || !Seg->isReadable())
    return std::nullopt;
  // The debug information names the literals, the image's symbols merged
  // from it among them; without it, the image's own symbols do.
  std::string Name;
  if (Dbg) {
    if (const auto Data = Dbg->resolveDataObject(Addr);
        Data && isStringLiteralName(Data->Name))
      Name = Data->Name;
  } else {
    Name = (Sizes ? Sizes->literalNameAt(*Img, Addr)
                  : stringLiteralSymbolAt(*Img, Addr))
               .str();
  }
  std::optional<SymbolStringLiteral> Literal;
  if (!Name.empty())
    Literal = symbolStringLiteralAt(*Img, Addr, Name);
  else if (!Text)
    Literal = paddedWideLiteralAt(*Img, Addr, Relocations);
  // One narrow character, its terminator and the padding after them are the
  // bytes of one wide character too: only the name tells which they are.
  if (Text && !(Literal && Literal->UnitBytes == 1 &&
                Literal->Size == Literal->Bytes + 1))
    return Text;
  if (!Literal)
    return std::nullopt;
  const uint8_t *Bytes =
      Literal->Bytes ? Img->readVA(Addr, Literal->Bytes) : nullptr;
  if (Literal->Bytes && !Bytes)
    return std::nullopt;
  const unsigned Unit = Literal->UnitBytes;
  const auto CodeAt = [&](uint64_t At) {
    uint32_t Ch = 0;
    for (unsigned Byte = 0; Byte < Unit; ++Byte)
      Ch |= static_cast<uint32_t>(Bytes[At + Byte]) << (8 * Byte);
    return Ch;
  };
  std::string Spelled;
  for (uint64_t At = 0; At < Literal->Bytes; At += Unit) {
    uint32_t Ch = CodeAt(At);
    // A UTF-16 pair writes one character.
    if (Unit == 2 && Ch >= HighSurrogateFirst && Ch <= HighSurrogateLast &&
        At + Unit < Literal->Bytes)
      if (const uint32_t Low = CodeAt(At + Unit);
          Low >= LowSurrogateFirst && Low <= LowSurrogateLast) {
        Ch = FirstSupplementaryCode + ((Ch - HighSurrogateFirst) << 10) +
             (Low - LowSurrogateFirst);
        At += Unit;
      }
    if (!appendStatedLiteralCharacter(Ch, Spelled))
      return std::nullopt;
  }
  // The zeros past the terminator C adds: the literal is as large as the
  // program's (`L"%04d\0"`).
  for (uint64_t At = Literal->Bytes + Unit; At < Literal->Size; At += Unit)
    Spelled += "\\0";
  const llvm::StringRef Prefix = Unit == 2 ? "L" : Unit == 4 ? "U" : "";
  return (Prefix + "\"" + Spelled + "\"").str();
}

bool isCodeSectionData(const BinaryImage *Img, va_t Addr) {
  return Img && (Img->DataInCode.count(Addr) != 0 ||
                 (Img->AArch64LinuxKernel &&
                  Img->AArch64LinuxKernel->embeddedDataAt(Addr)));
}

namespace {
/// How a comment beside code reads a string: its encoding's name unless that
/// is ASCII or UTF-8 (`GBK "你好"`), then its text in quotes with controls
/// escaped, `*` and `/` kept apart and long text cut.
std::string
quotedStringText(strings::Encoding Kind, llvm::StringRef Text,
                 size_t MaxCharacters =
                     ::neverd::limits::backend::kCTypeFormatMaxCharacters) {
  std::string Comment;
  if (Kind != strings::Encoding::UTF8)
    if (const llvm::StringRef Name = strings::encodingSpelling(Kind);
        !Name.empty())
      Comment += Name.str() + " ";
  Comment += '"';
  size_t Characters = 0;
  for (size_t I = 0; I < Text.size(); ++I) {
    const unsigned char Ch = Text[I];
    if ((Ch & 0xC0) != 0x80 && Characters++ == MaxCharacters) {
      Comment += "\xE2\x80\xA6"; // U+2026, the ellipsis, in UTF-8
      break;
    }
    switch (Ch) {
    case '\n':
      Comment += "\\n";
      break;
    case '\t':
      Comment += "\\t";
      break;
    case '\r':
      Comment += "\\r";
      break;
    case '"':
      Comment += "\\\"";
      break;
    case '\\':
      Comment += "\\\\";
      break;
    case '/':
      // `*/` would end the comment.
      if (!Comment.empty() && Comment.back() == '*')
        Comment += ' ';
      Comment += '/';
      break;
    default:
      if (Ch < 0x20 || Ch == 0x7F) {
        Comment += "\\x";
        Comment += llvm::hexdigit(Ch >> 4, /*LowerCase=*/true);
        Comment += llvm::hexdigit(Ch & 15, /*LowerCase=*/true);
      } else {
        Comment += static_cast<char>(Ch);
      }
      break;
    }
  }
  return Comment + '"';
}

/// The first string the scan finds in \p Bytes when it starts at their first
/// byte.
std::optional<strings::FoundString>
stringAtStart(llvm::ArrayRef<uint8_t> Bytes,
              const strings::ScanOptions &Options) {
  return strings::scanAt(Bytes, Options);
}

/// The readable, non-executable bytes from \p Addr, at most \p Window of
/// them; none when the image holds no such bytes there.
std::optional<llvm::ArrayRef<uint8_t>>
readableDataBytes(const BinaryImage *Img, va_t Addr, size_t Window) {
  if (!Img || Addr == 0 || Addr == InvalidVA)
    return std::nullopt;
  const Segment *Seg = Img->getSegmentFor(Addr);
  if (!Seg || !Seg->isReadable() || Addr < Seg->VA)
    return std::nullopt;
  // A file header or an alignment gap is mapped but holds no program data: a
  // small integer in an image loaded at zero lands there.
  if (!Img->hasObjectDataProvenance(Addr))
    return std::nullopt;
  const uint64_t Off = Addr - Seg->VA;
  if (Off >= Seg->Data.size())
    return std::nullopt;
  // Data sections can share an RX mapping with code. The format's data
  // provenance, rather than the mapping's permissions, owns that distinction.
  // Do not borrow a terminator from the next section or an alignment gap.
  if (const Section *Sec = Img->getSectionFor(Addr))
    Window = std::min<uint64_t>(Window, Sec->Size - (Addr - Sec->VA));
  Window = Img->bytesBeforeELFHeaders(*Seg, Addr, Window);
  return llvm::ArrayRef<uint8_t>(
      Seg->Data.data() + Off,
      std::min<size_t>(Window, Seg->Data.size() - static_cast<size_t>(Off)));
}

/// Writes the characters of a C string literal in UTF-8 source text.
class CLiteralWriter {
public:
  explicit CLiteralWriter(std::string &Out) : Out(Out) {}

  /// The character \p Code: itself, a simple escape, or else the escapes of
  /// \p Units, its bytes or code units in the literal's element width.
  void character(uint32_t Code, llvm::ArrayRef<uint32_t> Units) {
    switch (Code) {
    case '\\':
      return text("\\\\");
    case '"':
      return text("\\\"");
    case '\n':
      return text("\\n");
    case '\t':
      return text("\\t");
    case '\r':
      return text("\\r");
    case '?':
      // `??` begins a trigraph for a consumer that still reads them.
      text(LastQuestion ? "\\?" : "?");
      LastQuestion = true;
      return;
    default:
      break;
    }
    if (Code >= 0x20 && Code < 0x7F)
      return text(std::string(1, static_cast<char>(Code)));
    if (Code >= 0xA0 && Code <= 0x10FFFF && (Code < 0xD800 || Code > 0xDFFF) &&
        strings::isShownCharacter(Code)) {
      char Encoded[UNI_MAX_UTF8_BYTES_PER_CODE_POINT];
      char *End = Encoded;
      llvm::ConvertCodePointToUTF8(Code, End);
      return text(llvm::StringRef(Encoded, End - Encoded));
    }
    for (uint32_t Unit : Units)
      escape(Unit);
  }

  /// A byte or code unit as a hexadecimal escape.
  void escape(uint32_t Unit) {
    Out += "\\x";
    Out += llvm::utohexstr(Unit);
    PendingHex = true;
    LastQuestion = false;
  }

private:
  void text(llvm::StringRef Text) {
    // A hexadecimal escape takes every hexadecimal digit after it.
    if (PendingHex && !Text.empty() && llvm::isHexDigit(Text.front()))
      Out += "\" \"";
    PendingHex = false;
    LastQuestion = false;
    Out += Text;
  }

  std::string &Out;
  bool PendingHex = false;
  bool LastQuestion = false;
};
} // namespace

static std::optional<std::string>
bytesStringComment(llvm::ArrayRef<uint8_t> Bytes) {
  strings::ScanOptions Options;
  // Comments describe the stored bytes without replacing them by a host C
  // literal. They can therefore show big-endian Unicode on a little-endian
  // target too; imageCString retains its stricter replacement contract.
  Options.Encodings |= strings::encodingBit(strings::Encoding::UTF16BE) |
                       strings::encodingBit(strings::Encoding::UTF32BE);
  const auto First = stringAtStart(Bytes, Options);
  if (!First)
    return std::nullopt;
  return quotedStringText(First->Kind, First->Text);
}

std::optional<std::string> imageStringComment(const BinaryImage *Img,
                                              va_t Addr) {
  const auto Bytes = readableDataBytes(
      Img, Addr, ::neverd::limits::backend::kCTypeFormatStringWindow);
  if (!Bytes)
    return std::nullopt;
  if (!hasKernelLogPrefix(*Img, *Bytes))
    return bytesStringComment(*Bytes);
  // An interior pointer into a shared image object must keep its address.
  // Show the stored message beside it, escaping comment delimiters too.
  strings::ScanOptions Options;
  Options.Encodings = strings::encodingBit(strings::Encoding::ASCII) |
                      strings::encodingBit(strings::Encoding::UTF8);
  const auto Text = stringAtStart(Bytes->drop_front(), Options);
  if (!Text || Text->Bytes + 1 >= Bytes->size() || (*Bytes)[Text->Bytes + 1])
    return std::nullopt;
  auto Comment = quotedStringText(Text->Kind, Text->Text);
  Comment.insert(1, "\\001");
  return Comment;
}

/// The complete format, not the escaped and possibly shortened preview.
static std::optional<strings::FoundString>
windowsFormatText(const BinaryImage &Image, va_t Addr,
                  const libc::LibCVariadicForward &Routine, bool CodeOnly) {
  const Section *Sec = Image.getSectionFor(Addr);
  if (!Sec || (CodeOnly && !Sec->isExecutable()) || Sec->isWritable())
    return std::nullopt;
  const uint64_t Offset = Addr - Sec->VA;
  if (Offset >= Sec->FileSz)
    return std::nullopt;
  const size_t Window =
      std::min<uint64_t>(std::min(Sec->Size, Sec->FileSz) - Offset,
                         limits::backend::kCTypeFormatStringWindow);
  const auto *Bytes = Image.readVA(Addr, Window);
  if (!Bytes)
    return std::nullopt;

  // This is a typed read, not string discovery. Even L"%d" is a complete
  // format, though it has too few letters for the wide-text heuristic.
  const auto Type = libc::forwardFixedType(Routine, Routine.FixedCount - 1,
                                           libc::LibCVariant::Windows);
  const bool Wide = Type == "const wchar_t *";
  if (!Wide && Type != "const char *")
    return std::nullopt;
  const unsigned Unit = Wide ? 2 : 1;
  size_t Length = 0;
  while (Length + Unit <= Window &&
         (Bytes[Length] || (Wide && Bytes[Length + 1])))
    Length += Unit;
  if (!Length || Length + Unit > Window)
    return std::nullopt;
  // Check exactly the text and terminator, not unrelated fixups later in
  // the scan window. A code section proves storage, not literal identity.
  const auto Storage =
      Sec->isExecutable() ? readImmutableCodeBytes(Image, Addr, Length + Unit)
                          : readImmutableImageBytes(Image, Addr, Length + Unit);
  if (!Storage)
    return std::nullopt;
  strings::FoundString Text;
  Text.Kind = Wide ? strings::Encoding::UTF16LE : strings::Encoding::UTF8;
  Text.Bytes = Length;
  bool Valid = true;
  strings::decode(llvm::ArrayRef(*Storage).take_front(Length), Text.Kind,
                  [&](const strings::DecodedCharacter &C) {
                    const auto Code = C.Code[0];
                    if (!C.Codes ||
                        (!strings::isShownCharacter(Code) && Code != '\t' &&
                         Code != '\n' && Code != '\r')) {
                      Valid = false;
                      return;
                    }
                    char Buffer[UNI_MAX_UTF8_BYTES_PER_CODE_POINT];
                    char *End = Buffer;
                    llvm::ConvertCodePointToUTF8(Code, End);
                    Text.Text.append(Buffer, End);
                    ++Text.Chars;
                  });
  if (!Valid)
    return std::nullopt;
  return Text;
}

std::optional<std::string> codeFormatStringComment(const BinaryImage &Image,
                                                   va_t Addr,
                                                   llvm::StringRef Callee,
                                                   size_t Index) {
  if (Image.Format != BinaryFormat::COFF || Callee.empty())
    return std::nullopt;
  const auto *Routine =
      libc::libcFormatRoutine(Callee, libc::LibCVariant::Windows);
  if (!Routine || Index + 1 != Routine->FixedCount)
    return std::nullopt;
  const auto Text = windowsFormatText(Image, Addr, *Routine, true);
  if (!Text)
    return std::nullopt;
  return quotedStringText(Text->Kind, Text->Text);
}

c_detail::WindowsPrintfCall
c_detail::windowsPrintfCall(const BinaryImage *Image, llvm::StringRef Callee,
                            size_t Count,
                            llvm::function_ref<PrintfOperand(size_t)> At) {
  WindowsPrintfCall Call{Count};
  if (!Image || Image->Format != BinaryFormat::COFF ||
      (Image->Arch != Arch::X64 && Image->Arch != Arch::X86) ||
      Image->getPointerSize() != getTargetRegInfo(Image->Arch).PointerSize ||
      Callee.empty())
    return Call;
  const auto *Routine = libc::windowsPrintfRoutine(Callee);
  if (!Routine || Count < Routine->FixedCount)
    return Call;
  const size_t Fixed = Routine->FixedCount;
  const auto Format = At(Fixed - 1);
  if (!Format.Immediate || Format.Bytes != Image->getPointerSize())
    return Call;
  const auto Text =
      windowsFormatText(*Image, *Format.Immediate, *Routine, false);
  if (!Text)
    return Call;
  auto Tail = libc::windowsPrintfArguments(
      Text->Text, Text->Kind == strings::Encoding::UTF16LE);
  if (!Tail || Tail->size() > Count - Fixed)
    return Call;
  for (size_t I = 0; I < Tail->size(); ++I) {
    const auto Operand = At(Fixed + I);
    auto &Expected = (*Tail)[I];
    if (Image->Arch == Arch::X86) {
      // The PE32 stack operands here each hold one word. A multiword
      // conversion would shift every following argument, so do not use
      // even a later %s in that case.
      if (libc::isPointerType(Expected.Type))
        Expected.Bytes = Image->getPointerSize();
      if (Expected.Bytes != Image->getPointerSize() ||
          Operand.Bytes != Expected.Bytes)
        return Call;
    }
    if (Operand.Bytes < Expected.Bytes || Operand.Bytes > 8 ||
        (Operand.Pointer && !libc::isPointerType(Expected.Type)))
      return Call;
  }
  Call.Fixed = Fixed;
  Call.Tail = std::move(*Tail);
  if (Image->Arch == Arch::X86)
    return Call;
  const size_t Read = Fixed + Call.Tail.size();
  // Initializing address-taken locals just above Win64's home space can
  // resemble a run of outgoing stack arguments. Only omit an entirely
  // redundant suffix of integer zero constants. Never drop a register,
  // a required zero, an evaluation or a nonzero extra argument.
  if (Read >= getTargetRegInfo(Image->Arch).Win64ParamRegs.size()) {
    for (size_t I = Read; I < Count; ++I) {
      const auto Operand = At(I);
      if (Operand.Pointer || Operand.Immediate != 0)
        return Call;
    }
    Call.Printed = Read;
  }
  return Call;
}

std::optional<std::string>
imageCountedStringComment(const BinaryImage *Img, va_t Addr, uint64_t Count) {
  if (!Count || Count > ::neverd::limits::backend::kCTypeFormatStringWindow)
    return std::nullopt;
  const auto Bytes = readableDataBytes(Img, Addr, Count);
  if (!Bytes || Bytes->size() != Count)
    return std::nullopt;
  const llvm::StringRef Text(reinterpret_cast<const char *>(Bytes->data()),
                             Bytes->size());
  // Text, not a record that a number follows: no zero byte, and no control
  // byte but the tab, line and escape ones text holds.
  for (const unsigned char Ch : Text)
    if ((Ch < 0x20 && Ch != '\t' && Ch != '\n' && Ch != '\r' && Ch != 0x1B) ||
        Ch == 0x7F)
      return std::nullopt;
  const auto *Cursor = reinterpret_cast<const llvm::UTF8 *>(Bytes->data());
  if (!llvm::isLegalUTF8String(&Cursor, Cursor + Bytes->size()))
    return std::nullopt;
  return quotedStringText(strings::Encoding::UTF8, Text);
}

std::optional<std::string>
sourceFrameStringComment(const SourceFrameBytes &Value) {
  const auto Text = bytesStringComment(Value.Bytes);
  return Text ? std::optional<std::string>("stack text at 0x" +
                                           llvm::utohexstr(Value.Instruction) +
                                           ": " + *Text)
              : std::nullopt;
}

void writeSourceImageStringComments(llvm::raw_ostream &OS,
                                    const SourceImageByteObservations &Values) {
  for (const auto &Value : Values.Values) {
    strings::ScanOptions Options;
    Options.MinLength = 1;
    const auto String = stringAtStart(Value.Bytes, Options);
    if (!String)
      continue;
    // Show the complete recovered text through its actual terminator. The
    // image-reference preview window does not bound transformed strings.
    OS << "    /* conditional text after 0x"
       << llvm::utohexstr(Value.Instruction) << " at 0x"
       << llvm::utohexstr(Value.Address) << ": "
       << quotedStringText(String->Kind, String->Text, String->Text.size())
       << "; requires at block 0x" << llvm::utohexstr(Value.Block) << " entry:";
    for (const auto &Input : Value.Inputs)
      OS << " [0x" << llvm::utohexstr(Input.Address) << "]=0x"
         << llvm::utohexstr(Input.Value) << " (initializer 0x"
         << llvm::utohexstr(Input.Initializer) << ")";
    for (const auto &Input : Value.EntryRegisters)
      OS << " reg[0x" << llvm::utohexstr(Input.Offset) << ":" << Input.Bytes
         << "]=0x" << llvm::utohexstr(Input.Value);
    OS << " */\n";
  }
  if (!Values.Complete)
    OS << "    /* image text observations incomplete */\n";
}

std::optional<ImageCString>
imageCString(const BinaryImage *Img, va_t Addr,
             const RelocationProvenanceIndex *Relocations) {
  if (Img && (Img->findImportAt(Addr) || !terminatesStrings(*Img)))
    return std::nullopt;
  const auto Bytes = readableDataBytes(
      Img, Addr, ::neverd::limits::backend::kCTypeFormatStringWindow);
  if (!Bytes)
    return std::nullopt;
  // The literal stands for the bytes, so a short string reads too.
  strings::ScanOptions Options;
  Options.MinLength = 1;
  const auto First = stringAtStart(*Bytes, Options);
  if (!First)
    return std::nullopt;
  const unsigned UnitBytes = strings::encodingUnitBytes(First->Kind);
  ImageCString Result;
  Result.UnitBytes = UnitBytes;
  Result.Bytes = First->Bytes + UnitBytes;
  if (!UnitBytes || Result.Bytes > Bytes->size() ||
      Result.Bytes > InvalidVA - Addr)
    return std::nullopt;
  // Neither a relocation nor runtime pointer setup preserves the text.
  if (overlapsRuntimeCallablePointerSlot(*Img, Addr, Result.Bytes,
                                         Relocations) ||
      hasRelocationProvenanceIn(*Img, Addr >= 7 ? Addr - 7 : 0,
                                Addr + Result.Bytes, Relocations))
    return std::nullopt;
  const llvm::ArrayRef<uint8_t> Text = Bytes->take_front(First->Bytes);
  std::string Body;
  CLiteralWriter Writer(Body);
  llvm::StringRef Prefix;
  auto Units = [&](const strings::DecodedCharacter &Character) {
    llvm::SmallVector<uint32_t, 4> Result;
    for (uint64_t Offset = Character.Offset;
         Offset + UnitBytes <= Character.Offset + Character.Bytes;
         Offset += UnitBytes)
      Result.push_back(UnitBytes == 1 ? Text[Offset]
                       : UnitBytes == 2
                           ? readLE<uint16_t>(Text.data() + Offset)
                           : readLE<uint32_t>(Text.data() + Offset));
    return Result;
  };
  switch (First->Kind) {
  case strings::Encoding::UTF16BE:
  case strings::Encoding::UTF32BE:
    return std::nullopt;
  case strings::Encoding::ASCII:
  case strings::Encoding::UTF8:
  case strings::Encoding::UTF16LE:
  case strings::Encoding::UTF32LE:
    Result.Element = UnitBytes == 1   ? "char"
                     : UnitBytes == 2 ? "char16_t"
                                      : "char32_t";
    Prefix = UnitBytes == 1 ? "" : UnitBytes == 2 ? "u" : "U";
    strings::decode(Text, First->Kind,
                    [&](const strings::DecodedCharacter &Character) {
                      const auto CodeUnits = Units(Character);
                      if (Character.Codes == 1)
                        Writer.character(Character.Code[0], CodeUnits);
                      else
                        for (uint32_t Unit : CodeUnits)
                          Writer.escape(Unit);
                    });
    break;
  default:
    // A legacy code page: its ASCII shows, its other bytes are escaped and
    // the comment reads them.
    Result.Element = "char";
    for (uint8_t Byte : Text) {
      const uint32_t Unit = Byte;
      if (Byte < 0x80)
        Writer.character(Byte, Unit);
      else
        Writer.escape(Byte);
    }
    Result.Note = quotedStringText(First->Kind, First->Text);
    break;
  }
  Result.Literal = (Prefix + "\"" + Body + "\"").str();
  return Result;
}

namespace {
std::string extendedIntegerType(unsigned Bytes, bool Signed) {
  if (Bytes == 32 || Bytes == 64)
    return std::string(Signed ? "int" : "uint") + std::to_string(Bytes * 8) +
           "_t";
  // C23 _BitInt also carries packed source groups and intermediate slices;
  // these scalar values are distinct from individual compiler vector types.
  if (Bytes == 0 || Bytes > limits::kMaxCSourceIntegerBytes)
    throw std::invalid_argument("C integer of " + std::to_string(Bytes) +
                                " bytes exceeds the supported bit width");
  return std::string(Signed ? "" : "unsigned ") + "_BitInt(" +
         std::to_string(Bytes * 8) + ")";
}

/// A fixed compiler vector has scalar lanes and power-of-two storage. Its
/// declaration is not evidence that the source call ABI accepts that vector.
bool spellsAsVector(const TypeRef &Type) {
  if (!Type->ElemType || !llvm::isPowerOf2_64(Type->ArrayCount) ||
      uint64_t(Type->ArrayCount) * Type->ElemType->Size != Type->Size)
    return false;
  const auto &Element = Type->ElemType;
  return (Element->Kind == NdTypeKind::Int &&
          (Element->Size == 1 || Element->Size == 2 || Element->Size == 4 ||
           Element->Size == 8)) ||
         (Element->Kind == NdTypeKind::Float &&
          (Element->Size == 2 || Element->Size == 4 || Element->Size == 8));
}

/// Whether \p Type spells as a compound C declarator: each
/// function returns what C can and takes what C passes. A named record can
/// appear in a prototype without its layout; this declaration evidence does
/// not authorize a by-value call ABI. Unnamed types need a source layout.
bool spellsAsDeclarator(const TypeRef &Type, unsigned Depth,
                        unsigned &Remaining) {
  if (!Remaining || !Type || Depth > limits::kMaxCPointerNesting)
    return false;
  --Remaining;
  switch (Type->Kind) {
  case NdTypeKind::Int:
    return Type->Size && Type->Size <= limits::kMaxCSourceIntegerBytes;
  case NdTypeKind::Float:
#define NEVERD_C_FLOAT_TYPE(Bytes, Spelling, FusedMultiplyAdd, ComputesWider)  \
  if (Type->Size == Bytes)                                                     \
    return true;
#include "neverd/backend/c/render/CFloatTypes.def"
    return false;
  case NdTypeKind::Struct:
    return !Type->SourceName.empty() || equalSourceTypes(Type, Type);
  case NdTypeKind::Vector:
    return spellsAsVector(Type);
  case NdTypeKind::Ptr:
    return (Type->Size == 4 || Type->Size == 8) &&
           spellsAsDeclarator(Type->Pointee, Depth + 1, Remaining);
  case NdTypeKind::Array:
    return Type->ElemType && Type->ElemType->Kind != NdTypeKind::Void &&
           Type->ElemType->Kind != NdTypeKind::Func &&
           spellsAsDeclarator(Type->ElemType, Depth + 1, Remaining);
  case NdTypeKind::Func:
    if (!Type->FunctionConvention || Type->Size != 0 || !Type->RetType ||
        Type->RetType->Kind == NdTypeKind::Func ||
        Type->RetType->Kind == NdTypeKind::Array ||
        (Type->FunctionVariadic && Type->ParamTypes.empty()) ||
        !spellsAsDeclarator(Type->RetType, Depth + 1, Remaining))
      return false;
    for (const TypeRef &Param : Type->ParamTypes)
      if (!Param || Param->Kind == NdTypeKind::Void ||
          Param->Kind == NdTypeKind::Func ||
          !spellsAsDeclarator(Param, Depth + 1, Remaining))
        return false;
    return true;
  default:
    return equalSourceTypes(Type, Type);
  }
}

std::string functionConventionSpelling(types::CallingConvention Convention) {
  llvm::StringRef Spelling;
  switch (Convention) {
#define NEVERD_CALLING_CONVENTION(Name, C, Rust, IDA, Wide, Pops)              \
  case types::CallingConvention::Name:                                         \
    Spelling = C;                                                              \
    break;
#include "neverd/types/CallingConventions.def"
  default:
    throw std::invalid_argument("C callback has an unknown calling convention");
  }
  if (Spelling.empty())
    return {};
  // The declaration table owns the convention. Use GNU attributes so the
  // emitted C also compiles without Microsoft keyword extensions.
  if (Spelling.starts_with("__attribute__"))
    return Spelling.str() + " ";
  if (Spelling.consume_front("__"))
    return "__attribute__((" + Spelling.str() + ")) ";
  throw std::invalid_argument(
      "C callback has an unsupported calling convention");
}

bool needsCompoundDeclarator(const TypeRef &Type) {
  auto Current = Type;
  for (unsigned Depth = 0; Current && Depth <= limits::kMaxCPointerNesting;
       ++Depth) {
    if (Current->Kind == NdTypeKind::Func || Current->Kind == NdTypeKind::Array)
      return true;
    if (Current->Kind != NdTypeKind::Ptr)
      return false;
    Current = Current->Pointee;
  }
  if (Current)
    throw std::invalid_argument("C type exceeds the pointer nesting limit");
  return false;
}
std::string declarationToCImpl(const TypeRef &Ty, llvm::StringRef Declarator,
                               bool ConventionPlaced, bool SourceNames) {
  if (Ty && Ty->Kind == NdTypeKind::Array && Ty->ElemType) {
    std::string Inner = Declarator.str();
    Inner += Ty->ArrayCount ? "[" + std::to_string(Ty->ArrayCount) + "]" : "[]";
    return declarationToCImpl(Ty->ElemType, Inner, false, SourceNames);
  }
  if (!needsCompoundDeclarator(Ty))
    return typeToC(Ty, SourceNames) +
           (Declarator.empty() ? "" : " " + Declarator.str());
  if (Ty->Kind == NdTypeKind::Ptr) {
    std::string Pointer = "*" + Declarator.str();
    const bool Function = Ty->Pointee->Kind == NdTypeKind::Func;
    if (Function)
      Pointer = "(" +
                functionConventionSpelling(*Ty->Pointee->FunctionConvention) +
                Pointer + ")";
    else if (Ty->Pointee->Kind == NdTypeKind::Array)
      Pointer = "(" + Pointer + ")";
    return declarationToCImpl(Ty->Pointee, Pointer, Function, SourceNames);
  }
  std::string Function =
      (ConventionPlaced ? ""
                        : functionConventionSpelling(*Ty->FunctionConvention)) +
      Declarator.str() + "(";
  for (size_t I = 0; I < Ty->ParamTypes.size(); ++I) {
    if (I)
      Function += ", ";
    // A projected callback can retain a validated abstract pointer
    // declarator, including qualifiers that its ABI carrier does not have.
    const auto &Param = Ty->ParamTypes[I];
    Function += !SourceNames && Param->Kind == NdTypeKind::Ptr &&
                        !Param->SourceName.empty()
                    ? Param->SourceName
                    : typeToC(Param, SourceNames);
  }
  if (Ty->FunctionVariadic)
    Function += ", ...";
  if (Ty->ParamTypes.empty())
    Function += "void";
  return declarationToCImpl(Ty->RetType, Function + ")", false, SourceNames);
}
} // namespace

std::string declarationToC(const TypeRef &Ty, llvm::StringRef Declarator,
                           bool SourceNames) {
  // Validate once before descending, including an outer array. Recursive
  // array graphs must fail here rather than recurse before the function leaf.
  if (needsCompoundDeclarator(Ty)) {
    unsigned Remaining =
        ::neverd::limits::backend::kCTypeFormatDeclarationToCRemaining;
    if (!spellsAsDeclarator(Ty, 0, Remaining))
      throw std::invalid_argument("C callback type has no supported signature");
  }
  return declarationToCImpl(Ty, Declarator, false, SourceNames);
}

namespace {

#define NEVERD_C_RECORD_TEXT(Name, Text) inline constexpr char Name[] = Text;
#include "../CRecordCall.def"

/// The keywords of the records the unit being written spells by their tags
/// (CRecordTagSpelling).
thread_local llvm::function_ref<const char *(llvm::StringRef)> RecordTags;
thread_local llvm::function_ref<std::string(llvm::StringRef)> RecordNames;

/// The C spelling of source name \p Name: a scoped or template C++ name is
/// the identifier the unit declares its record or typedef under, as
/// cNamedTypeSpelling projects it (`std::__ndk1::__sp_mut` is `__sp_mut`,
/// `(anonymous namespace)::Node` is `Node`), which the C++ view names back,
/// and so is a name a package path qualifies (Go's `internal/abi.Type` is
/// `internal_abi_Type`), which no C spelling is. Any other name is C's own
/// spelling (`size_t`, `unsigned int`,
/// `uint8_t __attribute__((vector_size(16)))`).
std::string sourceNameToC(llvm::StringRef Name) {
  if (std::string Mapped = mappedCRecordName(Name); !Mapped.empty())
    return Mapped;
  return Name.contains("::") || Name.contains('<') || Name.contains('/') ||
                 Name.contains('.')
             ? cNamedTypeSpelling(Name)
             : Name.str();
}

} // namespace

CRecordNameSpelling::CRecordNameSpelling(
    llvm::function_ref<std::string(llvm::StringRef)> Name)
    : Outer(RecordNames) {
  RecordNames = Name;
}

CRecordNameSpelling::~CRecordNameSpelling() { RecordNames = Outer; }

std::string mappedCRecordName(llvm::StringRef SourceName) {
  return RecordNames ? RecordNames(SourceName) : std::string();
}

CRecordTagSpelling::CRecordTagSpelling(
    llvm::function_ref<const char *(llvm::StringRef)> Keyword)
    : Outer(RecordTags) {
  RecordTags = Keyword;
}

CRecordTagSpelling::~CRecordTagSpelling() { RecordTags = Outer; }

std::string typeToC(const TypeRef &Ty, bool SourceNames) {
  if (!Ty)
    return "uint32_t";
  // A type used as a parameter decays an array once. Its element may itself
  // be a function pointer or another array, which needs a full declarator.
  if (Ty->Kind == NdTypeKind::Array)
    return declarationToC(NdType::makePtr(Ty->ElemType), {}, SourceNames);
  if (needsCompoundDeclarator(Ty))
    return declarationToC(Ty, {}, SourceNames);
  switch (Ty->Kind) {
  case NdTypeKind::Void:
    return "void";
  case NdTypeKind::Int:
    if (!SourceNames && Ty->SourceName == "HRESULT" && Ty->IsSigned &&
        Ty->Size == sizeof(int32_t)) {
      // The SDK typedef is signed long on Windows. Standalone C also
      // compiles on LP64, where long would change the return and pointee ABI.
      static const std::string Spelling = [] {
        types::RenderOptions Options;
        Options.Spelling = types::BuiltinSpelling::Portable;
        Options.PrototypeIntegerIdentity = true;
        return types::spellType(types::TypeLibrary(types::DataModel::LLP64),
                                *types::makeBuiltin(types::Builtin::Long), {},
                                Options);
      }();
      return Spelling;
    }
    if (!Ty->SourceName.empty())
      return SourceNames ? Ty->SourceName : sourceNameToC(Ty->SourceName);
    if (Ty->IsSigned) {
      switch (Ty->Size) {
      case 1:
        return "int8_t";
      case 2:
        return "int16_t";
      case 4:
        return "int32_t";
      case 8:
        return "int64_t";
      case 16:
        return "__int128";
      default:
        return extendedIntegerType(Ty->Size, true);
      }
    } else {
      switch (Ty->Size) {
      case 1:
        return "uint8_t";
      case 2:
        return "uint16_t";
      case 4:
        return "uint32_t";
      case 8:
        return "uint64_t";
      case 16:
        return "unsigned __int128";
      default:
        return extendedIntegerType(Ty->Size, false);
      }
    }
  case NdTypeKind::Float:
    if (!Ty->SourceName.empty())
      return SourceNames ? Ty->SourceName : sourceNameToC(Ty->SourceName);
#define NEVERD_C_FLOAT_TYPE(Bytes, Spelling, FusedMultiplyAdd, ComputesWider)  \
  if (Ty->Size == Bytes)                                                       \
    return Spelling;
#include "neverd/backend/c/render/CFloatTypes.def"
    return "double";
  case NdTypeKind::Ptr:
    if (!Ty->Pointee || Ty->Pointee->Kind == NdTypeKind::Void)
      return "void*";
    return typeToC(Ty->Pointee, SourceNames) + "*";
  case NdTypeKind::Struct: {
    if (Ty->Passing == NdRecordPassing::Complex) {
      const unsigned Bytes = sourceComplexComponentBytes(Ty);
      if (!Bytes)
        throw std::invalid_argument("C complex value has no supported layout");
      return types::builtinInfo(Bytes == 4 ? types::Builtin::ComplexFloat
                                           : types::Builtin::ComplexDouble)
          .Keywords;
    }
    if (!Ty->SourceName.empty()) {
      if (SourceNames)
        return Ty->SourceName;
      const std::string Name = sourceNameToC(Ty->SourceName);
      if (Name.find(' ') != std::string::npos)
        return Name;
      // A record a function shares the name of has no typedef beside the
      // function, a C library one (`struct stat` and `stat()`) or one of the
      // unit's (CRecordTagSpelling): C spells its tag.
      const char *Keyword = RecordTags ? RecordTags(Name) : nullptr;
      if (!Keyword && libc::isKnownFunction(Name))
        Keyword = "struct";
      if (Keyword)
        return std::string(Ty->IsEnum ? "enum" : Keyword) + " " + Name;
      return Name;
    }
    // A complete natural record can be named behind an ABI pointer even
    // when its members have no supported direct-value call convention.
    // hasCValueLayout separately owns that stronger value requirement.
    if (!equalSourceTypes(Ty, Ty))
      throw std::invalid_argument("C record has no supported source layout");
    std::function<std::string(const TypeRef &)> Code = [&](const TypeRef &T) {
      if (isSourceBooleanType(T))
        return std::string("b1");
      if (isSourceAArch64VectorType(T))
        return llvm::formatv(kSourceVectorRecordCode, T->Size).str();
      if (T->Kind == NdTypeKind::Array)
        return llvm::formatv(kSourceArrayRecordCode, T->ArrayCount,
                             Code(T->ElemType))
            .str();
      if (T->Kind == NdTypeKind::Float)
        return std::string(T->Size == 4 ? "f" : "d");
      // Record declarations share a translation unit. Equal storage widths
      // do not make signed integers, unsigned integers and pointers the same
      // C field type; the tag must be independent of which function is first.
      if (T->Kind == NdTypeKind::Int)
        return std::string(T->IsSigned ? "i" : "u") +
               std::to_string(T->Size * 8);
      if (T->Kind == NdTypeKind::Ptr || !T->SourceName.empty()) {
        if (T->Kind == NdTypeKind::Ptr && T->Pointee->Kind == NdTypeKind::Void)
          return std::string("pv");
        // Include typed pointees, callback signatures and named nested
        // records without embedding their C declarator syntax in a tag.
        llvm::MD5 Hash;
        Hash.update(typeToC(T));
        return "t" + Hash.final().digest().str().str();
      }
      std::string Result = "r" + std::to_string(T->Fields.size());
      for (const auto &Field : T->Fields)
        Result += "_" + Code(Field);
      return Result + "_e";
    };
    return "struct nd_record_" + Code(Ty);
  }
  case NdTypeKind::Vector:
    if (!spellsAsVector(Ty))
      throw std::invalid_argument("C vector has unsupported lanes or extent");
    return typeToC(Ty->ElemType, SourceNames) + " __attribute__((vector_size(" +
           std::to_string(Ty->Size) + ")))";
  case NdTypeKind::Array:
    llvm_unreachable("array declarations are handled before scalar types");
  case NdTypeKind::Unknown:
    if (Ty->Size > 0) {
      switch (Ty->Size) {
      case 1:
        return "uint8_t";
      case 2:
        return "uint16_t";
      case 4:
        return "uint32_t";
      case 8:
        return "uint64_t";
      case 16:
        return "unsigned __int128";
      default:
        return extendedIntegerType(Ty->Size, false);
      }
    }
    return "uint32_t";
  default:
    return "uint32_t";
  }
}

bool hasCSpelling(const TypeRef &Ty) {
  // typeToC is the authority on what C spells; ask it rather than restate
  // its rules.
  try {
    (void)typeToC(Ty);
    return true;
  } catch (const std::invalid_argument &) {
    return false;
  }
}

bool hasCValueLayout(const TypeRef &Ty) {
  if (Ty && Ty->Kind == NdTypeKind::Struct && !Ty->IsEnum &&
      sourceAggregateMembers(Ty).empty())
    return false;
  if (Ty && Ty->Kind == NdTypeKind::Array)
    return hasCValueLayout(Ty->ElemType);
  return hasCSpelling(Ty);
}

static std::string anonymousAggregateName(llvm::Type *Ty) {
  std::string Text;
  llvm::raw_string_ostream Stream(Text);
  Ty->print(Stream);
  llvm::MD5 Hash;
  Hash.update(Text);
  return "struct neverd_aggregate_" + Hash.final().digest().str().str();
}

std::string llvmStructName(llvm::StructType *ST) {
  if (ST->hasName()) {
    std::string Raw = ST->getName().str();
    std::string Clean;
    for (char Ch : Raw) {
      if (std::isalnum(static_cast<unsigned char>(Ch)) || Ch == '_')
        Clean += Ch;
      else
        Clean += '_';
    }
    if (Clean.empty() || std::isdigit(static_cast<unsigned char>(Clean[0])))
      Clean = "nd_" + Clean;
    return "struct " + Clean;
  }
  return anonymousAggregateName(ST);
}

bool isCIntegerVectorType(llvm::Type *Ty) {
  const auto *Vector = llvm::dyn_cast<llvm::FixedVectorType>(Ty);
  if (!Vector || !Vector->getElementType()->isIntegerTy() ||
      !llvm::isPowerOf2_32(Vector->getNumElements()))
    return false;
  const unsigned Bits = Vector->getElementType()->getIntegerBitWidth();
  return (Bits == 8 || Bits == 16 || Bits == 32 || Bits == 64) &&
         uint64_t(Vector->getNumElements()) * (Bits / 8) <=
             limits::kMaxCIntegerVectorBytes;
}

bool isCVectorType(llvm::Type *Ty) {
  if (isCIntegerVectorType(Ty))
    return true;
  const auto *Vector = llvm::dyn_cast<llvm::FixedVectorType>(Ty);
  if (!Vector || !llvm::isPowerOf2_32(Vector->getNumElements()))
    return false;
  auto *Element = Vector->getElementType();
  return (Element->isHalfTy() || Element->isFloatTy() ||
          Element->isDoubleTy() || Element->isBFloatTy()) &&
         Vector->getPrimitiveSizeInBits() / 8 <=
             limits::kMaxCIntegerVectorBytes;
}

std::string typeToCLLVM(llvm::Type *Ty) {
  if (!Ty)
    return "void";

  if (Ty->isVoidTy())
    return "void";
  if (Ty->isIntegerTy(1))
    return "uint8_t";
  if (Ty->isIntegerTy(8))
    return "uint8_t";
  if (Ty->isIntegerTy(16))
    return "uint16_t";
  if (Ty->isIntegerTy(32))
    return "uint32_t";
  if (Ty->isIntegerTy(64))
    return "uint64_t";
  if (Ty->isIntegerTy()) {
    unsigned Bits = Ty->getIntegerBitWidth();
    if (Bits <= 8)
      return "uint8_t";
    if (Bits <= 16)
      return "uint16_t";
    if (Bits <= 32)
      return "uint32_t";
    if (Bits <= 64)
      return "uint64_t";
    if (Bits <= 128)
      return "__uint128_t";
    if (Bits <= limits::kMaxCSourceIntegerBytes * 8)
      return "unsigned _BitInt(" + std::to_string(Bits) + ")";
    throw std::invalid_argument(
        "LLVM C integer exceeds supported source carrier width");
  }
  if (Ty->isBFloatTy())
    return "__bf16";
  if (Ty->isHalfTy())
    return "_Float16";
  if (Ty->isFloatTy())
    return "float";
  if (Ty->isDoubleTy())
    return "double";
  if (Ty->isX86_FP80Ty())
    return "long double";
  if (Ty->isPointerTy())
    return "void*";

  if (auto *ST = llvm::dyn_cast<llvm::StructType>(Ty))
    return llvmStructName(ST);

  if (llvm::isa<llvm::ScalableVectorType>(Ty))
    throw std::invalid_argument(aarch64_sve::kUnsupportedLLVMVectorC);

  if (auto *VT = llvm::dyn_cast<llvm::FixedVectorType>(Ty)) {
    if (!isCVectorType(VT))
      throw std::invalid_argument(
          "C vector has no supported lane type or size");
    const unsigned Bytes = VT->getPrimitiveSizeInBits() / 8;
    return typeToCLLVM(VT->getElementType()) + " __attribute__((vector_size(" +
           std::to_string(Bytes) + ")))";
  }

  if (auto *AT = llvm::dyn_cast<llvm::ArrayType>(Ty)) {
    if (auto *IT = llvm::dyn_cast<llvm::IntegerType>(AT->getElementType()))
      return "struct neverd_array_" + std::to_string(AT->getNumElements()) +
             "_i" + std::to_string(IT->getBitWidth());
    return anonymousAggregateName(AT);
  }

  if (Ty->isFunctionTy())
    return "void*";

  return "void";
}

llvm::SmallVector<const char *, 3> getArchIntrinsicHeaders(Arch TheArch) {
  if (TheArch == Arch::X86 || TheArch == Arch::X64)
    return getX86IntrinsicHeaders();
  if (TheArch != Arch::ARM && TheArch != Arch::AArch64)
    return {};
  auto Headers = getARMIntrinsicHeaders();
  if (TheArch == Arch::AArch64) {
    // arm_neon.h leaves the scalar half-precision intrinsics (vmulxh_f16) to
    // arm_fp16.h.
    Headers.push_back("arm_fp16.h");
    Headers.push_back("arm_sve.h");
  }
  return Headers;
}

void emitTargetCHeader(llvm::raw_ostream &OS, Arch TheArch,
                       llvm::StringRef Header) {
  // The ARM header set also serves scalar ACLE calls on Cortex-M. GCC
  // rejects even an unused NEON include on a soft-float target.
  const bool Neon = TheArch == Arch::ARM && Header == "arm_neon.h";
  if (Neon)
    OS << "#if defined(__ARM_NEON)\n";
  OS << "#include <" << Header << ">\n";
  if (Neon)
    OS << "#endif\n";
  if (TheArch != Arch::ARM || Header != "arm_acle.h")
    return;
  // GCC's ARM ACLE header can omit the barrier macros. Keep each original
  // immediate and the compiler memory barrier, including on Thumb targets.
  OS << "#if defined(__GNUC__) && !defined(__clang__)\n";
  for (const char *Mnemonic : {"dmb", "dsb", "isb"})
    OS << "#ifndef __" << Mnemonic << "\n#define __" << Mnemonic
       << "(option) __asm__ volatile(\"" << Mnemonic
       << " %0\" :: \"i\"(option) : \"memory\")\n#endif\n";
  // ARM32 uses the same typed exclusive expressions as Clang. GCC lacks
  // the builtins. Keep the two instructions separate: a CAS retry loop
  // would hide an observed store failure. Capture each operand once and
  // prevent the status register from aliasing the input or the address.
  OS << R"c(#if defined(__ARM_FEATURE_LDREX) && !defined(__cplusplus)
#define __neverd_arm_exclusive(op, ptr, instruction) __extension__ ({ \
    unsigned int __neverd_arm_out; \
    _Static_assert(sizeof(*(ptr)) == 1 || sizeof(*(ptr)) == 2 || sizeof(*(ptr)) == 4, "exclusive width"); \
    if (sizeof(*(ptr)) == 1) { instruction(op "b"); } \
    else if (sizeof(*(ptr)) == 2) { instruction(op "h"); } \
    else { instruction(op); } \
    __neverd_arm_out; })
#define __neverd_arm_load_exclusive(op) __asm__ volatile(op " %0, [%1]" : "=&r"(__neverd_arm_out) : "r"(__neverd_arm_ptr) : "memory")
#define __neverd_arm_store_exclusive(op) __asm__ volatile(op " %0, %1, [%2]" : "=&r"(__neverd_arm_out) : "r"(__neverd_arm_in), "r"(__neverd_arm_ptr) : "memory")
#define __neverd_arm_load_x(op, ptr) __extension__ ({ __auto_type __neverd_arm_ptr = (ptr); \
    (__typeof__(*__neverd_arm_ptr))__neverd_arm_exclusive(op, __neverd_arm_ptr, __neverd_arm_load_exclusive); })
#define __neverd_arm_store_x(op, value, ptr) __extension__ ({ unsigned int __neverd_arm_in = (value); __auto_type __neverd_arm_ptr = (ptr); \
    __neverd_arm_exclusive(op, __neverd_arm_ptr, __neverd_arm_store_exclusive); })
#define __builtin_arm_ldrex(ptr) __neverd_arm_load_x("ldrex", ptr)
#define __builtin_arm_strex(value, ptr) __neverd_arm_store_x("strex", value, ptr)
#define __builtin_arm_ldaex(ptr) __neverd_arm_load_x("ldaex", ptr)
#define __builtin_arm_stlex(value, ptr) __neverd_arm_store_x("stlex", value, ptr)
#define __builtin_arm_clrex __neverd_arm_clrex
#define __neverd_arm_clrex() __asm__ volatile("clrex" ::: "memory")
#endif
)c";
  OS << "#endif\n";
}

bool isIntrinsicVectorName(llvm::StringRef Name) {
#define NEVERD_C_HEADER_VECTOR(HeaderName, Bits)                               \
  if (Name == HeaderName)                                                      \
    return true;
#include "neverd/backend/c/dialect/CHeaderNames.def"
  return false;
}

void emitCIndent(llvm::raw_ostream &OS, int Level) {
  for (int I = 0; I < Level; ++I)
    OS << "    ";
}

void writeCIndentedSnippet(llvm::raw_ostream &OS, llvm::StringRef Text,
                           int Level) {
  while (!Text.empty()) {
    const size_t Nl = Text.find('\n');
    const llvm::StringRef Line =
        Nl == llvm::StringRef::npos ? Text : Text.take_front(Nl);
    if (!Line.empty())
      emitCIndent(OS, Level);
    OS << Line;
    if (Nl == llvm::StringRef::npos)
      return;
    OS << '\n';
    Text = Text.drop_front(Nl + 1);
  }
}

} // namespace neverd
