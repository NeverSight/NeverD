//===- PEResources.cpp - The resources of a PE image ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "PEResources.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/Object/COFF.h"
#include "llvm/Support/ConvertUTF.h"
#include "llvm/Support/Endian.h"

#include <set>

namespace neverd::coff_loader {

namespace {

using llvm::support::endian::read16le;
using llvm::support::endian::read32le;

llvm::Error malformed(const llvm::Twine &Why) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "pe resources: " + Why);
}

/// UTF-16 text, \p Chars code units at \p At, as UTF-8; unpaired
/// surrogates become U+FFFD.
std::string utf16(llvm::ArrayRef<uint8_t> Bytes, size_t At, size_t Chars) {
  llvm::SmallVector<llvm::UTF16, 64> Units;
  Units.reserve(Chars);
  for (size_t K = 0; K < Chars; ++K)
    Units.push_back(read16le(Bytes.data() + At + 2 * K));
  std::string Out;
  if (!llvm::convertUTF16ToUTF8String(Units, Out)) {
    Out.clear();
    for (llvm::UTF16 U : Units) {
      if (U < 0x80) {
        Out.push_back(static_cast<char>(U));
        continue;
      }
      const llvm::UTF32 C = (U >= 0xD800 && U <= 0xDFFF) ? 0xFFFD : U;
      char Buffer[4];
      char *End = Buffer;
      llvm::ConvertCodePointToUTF8(C, End);
      Out.append(Buffer, End);
    }
  }
  return Out;
}

/// The NUL-terminated UTF-16 text at \p At, before \p End; its length in
/// code units, without the NUL, or none where no NUL ends it.
std::optional<size_t> utf16Length(llvm::ArrayRef<uint8_t> Bytes, size_t At,
                                  size_t End) {
  for (size_t K = At; K + 2 <= End; K += 2)
    if (read16le(Bytes.data() + K) == 0)
      return (K - At) / 2;
  return std::nullopt;
}

size_t align4(size_t Offset) { return (Offset + 3) & ~size_t(3); }

/// Bytes ANSI text holds, read as Latin-1 for want of its code page.
std::string latin1(llvm::ArrayRef<uint8_t> Bytes) {
  std::string Out;
  for (uint8_t B : Bytes) {
    if (B < 0x80) {
      Out.push_back(static_cast<char>(B));
      continue;
    }
    Out.push_back(static_cast<char>(0xC0 | (B >> 6)));
    Out.push_back(static_cast<char>(0x80 | (B & 0x3F)));
  }
  return Out;
}

void trimNuls(std::string &Text) {
  while (!Text.empty() && Text.back() == '\0')
    Text.pop_back();
}

class TreeReader {
public:
  TreeReader(llvm::ArrayRef<uint8_t> Tree, unsigned Budget)
      : Tree(Tree), Budget(Budget) {}

  llvm::Error table(uint32_t Offset, unsigned Level,
                    std::vector<ResourceLeaf> &Out, ResourceLeaf Path) {
    if (!Visited.insert(Offset).second)
      return malformed("its tree names the directory at 0x" +
                       llvm::utohexstr(Offset) + " twice");
    if (uint64_t(Offset) + 16 > Tree.size())
      return malformed("a directory lies past the resource directory");
    const uint32_t Count = uint32_t(read16le(Tree.data() + Offset + 12)) +
                           read16le(Tree.data() + Offset + 14);
    if (uint64_t(Offset) + 16 + uint64_t(Count) * 8 > Tree.size())
      return malformed("a directory's entries run past the resource "
                       "directory");
    for (uint32_t K = 0; K < Count; ++K) {
      if (!Budget--)
        return malformed("its tree has more entries than are read");
      const uint8_t *Entry = Tree.data() + Offset + 16 + K * 8;
      const uint32_t NameOrId = read32le(Entry);
      const uint32_t Data = read32le(Entry + 4);
      auto Key = key(NameOrId);
      if (!Key)
        return Key.takeError();
      ResourceLeaf Next = Path;
      (Level == 0   ? Next.Type
       : Level == 1 ? Next.Name
                    : Next.Language) = std::move(*Key);
      const bool Subdirectory = Data & 0x80000000u;
      if (Level < 2) {
        if (!Subdirectory)
          return malformed("a resource's data stands where its tree names a "
                           "directory");
        if (llvm::Error Failure =
                table(Data & 0x7FFFFFFFu, Level + 1, Out, std::move(Next)))
          return Failure;
        continue;
      }
      if (Subdirectory)
        return malformed("its tree nests deeper than type, name and "
                         "language");
      if (uint64_t(Data) + 16 > Tree.size())
        return malformed("a resource's data entry lies past the resource "
                         "directory");
      Next.DataRVA = read32le(Tree.data() + Data);
      Next.Size = read32le(Tree.data() + Data + 4);
      Next.CodePage = read32le(Tree.data() + Data + 8);
      Out.push_back(std::move(Next));
    }
    return llvm::Error::success();
  }

private:
  llvm::Expected<ResourceKey> key(uint32_t NameOrId) {
    ResourceKey Key;
    if (!(NameOrId & 0x80000000u)) {
      Key.Id = NameOrId;
      return Key;
    }
    const uint32_t At = NameOrId & 0x7FFFFFFFu;
    if (uint64_t(At) + 2 > Tree.size())
      return malformed("a resource name lies past the resource directory");
    const uint16_t Chars = read16le(Tree.data() + At);
    if (uint64_t(At) + 2 + uint64_t(Chars) * 2 > Tree.size())
      return malformed("a resource name runs past the resource directory");
    Key.Name = utf16(Tree, At + 2, Chars);
    return Key;
  }

  llvm::ArrayRef<uint8_t> Tree;
  unsigned Budget;
  std::set<uint32_t> Visited;
};

/// A block of version information: its key, value and children.
struct VersionBlock {
  std::string Key;
  uint16_t Type = 0;
  uint16_t ValueLength = 0;
  size_t ValueAt = 0, ChildrenAt = 0, End = 0;
};

llvm::Expected<VersionBlock> versionBlock(llvm::ArrayRef<uint8_t> Bytes,
                                          size_t At, size_t ParentEnd) {
  if (At + 6 > ParentEnd)
    return malformed("a version block's header leaves its parent");
  VersionBlock B;
  const uint16_t Length = read16le(Bytes.data() + At);
  B.ValueLength = read16le(Bytes.data() + At + 2);
  B.Type = read16le(Bytes.data() + At + 4);
  if (Length < 6 || At + Length > ParentEnd)
    return malformed("a version block leaves its parent");
  B.End = At + Length;
  const auto Chars = utf16Length(Bytes, At + 6, B.End);
  if (!Chars)
    return malformed("a version block's key has no end");
  B.Key = utf16(Bytes, At + 6, *Chars);
  B.ValueAt = std::min(align4(At + 6 + (*Chars + 1) * 2), B.End);
  // A text value counts UTF-16 code units, a binary one bytes.
  const size_t ValueBytes =
      B.Type == 1 ? size_t(B.ValueLength) * 2 : size_t(B.ValueLength);
  B.ChildrenAt = std::min(align4(B.ValueAt + ValueBytes), B.End);
  return B;
}

/// The children of \p Parent, each with \p Visit.
template <typename Fn>
llvm::Error forEachChild(llvm::ArrayRef<uint8_t> Bytes,
                         const VersionBlock &Parent, Fn Visit) {
  for (size_t At = Parent.ChildrenAt; At + 6 <= Parent.End;) {
    // Padding of zero words may close the children.
    if (read16le(Bytes.data() + At) == 0)
      break;
    auto Child = versionBlock(Bytes, At, Parent.End);
    if (!Child)
      return Child.takeError();
    if (llvm::Error Failure = Visit(*Child))
      return Failure;
    At = align4(Child->End);
  }
  return llvm::Error::success();
}

} // namespace

std::string ResourceKey::text() const {
  return Id ? std::to_string(*Id) : Name;
}

llvm::StringRef resourceTypeName(uint32_t Id) {
  switch (Id) {
  case 1:
    return "CURSOR";
  case 2:
    return "BITMAP";
  case 3:
    return "ICON";
  case 4:
    return "MENU";
  case 5:
    return "DIALOG";
  case 6:
    return "STRING";
  case 7:
    return "FONTDIR";
  case 8:
    return "FONT";
  case 9:
    return "ACCELERATOR";
  case 10:
    return "RCDATA";
  case 11:
    return "MESSAGETABLE";
  case 12:
    return "GROUP_CURSOR";
  case 14:
    return "GROUP_ICON";
  case 16:
    return "VERSION";
  case 17:
    return "DLGINCLUDE";
  case 19:
    return "PLUGPLAY";
  case 20:
    return "VXD";
  case 21:
    return "ANICURSOR";
  case 22:
    return "ANIICON";
  case 23:
    return "HTML";
  case 24:
    return "MANIFEST";
  default:
    return {};
  }
}

llvm::Expected<std::vector<ResourceLeaf>>
readResources(const llvm::object::COFFObjectFile &Obj, unsigned MaxEntries) {
  std::vector<ResourceLeaf> Leaves;
  const llvm::object::data_directory *Dir =
      Obj.getDataDirectory(llvm::COFF::RESOURCE_TABLE);
  if (!Dir || !Dir->RelativeVirtualAddress || !Dir->Size)
    return Leaves;
  llvm::ArrayRef<uint8_t> Tree;
  if (llvm::Error Failure = Obj.getRvaAndSizeAsBytes(
          Dir->RelativeVirtualAddress, Dir->Size, Tree, "resource directory"))
    return std::move(Failure);
  TreeReader Reader(Tree, MaxEntries);
  if (llvm::Error Failure = Reader.table(0, 0, Leaves, ResourceLeaf{}))
    return std::move(Failure);
  return Leaves;
}

llvm::Expected<VersionInfo> decodeVersionInfo(llvm::ArrayRef<uint8_t> Bytes) {
  VersionInfo Info;
  auto Root = versionBlock(Bytes, 0, Bytes.size());
  if (!Root)
    return Root.takeError();
  if (Root->Key != "VS_VERSION_INFO")
    return malformed("version information is keyed " + Root->Key);
  // VS_FIXEDFILEINFO: its signature, then thirteen words in all.
  if (Root->ValueLength >= 52 && Root->ValueAt + 52 <= Root->End) {
    const uint8_t *F = Bytes.data() + Root->ValueAt;
    if (read32le(F) != 0xFEEF04BDu)
      return malformed("its fixed file information has no known signature");
    FixedFileInfo Fixed;
    Fixed.FileVersionOffset = Root->ValueAt + 8;
    Fixed.ProductVersionOffset = Root->ValueAt + 16;
    Fixed.FileVersionMS = read32le(F + 8);
    Fixed.FileVersionLS = read32le(F + 12);
    Fixed.ProductVersionMS = read32le(F + 16);
    Fixed.ProductVersionLS = read32le(F + 20);
    Fixed.FileFlagsMask = read32le(F + 24);
    Fixed.FileFlags = read32le(F + 28);
    Fixed.FileOS = read32le(F + 32);
    Fixed.FileType = read32le(F + 36);
    Fixed.FileSubtype = read32le(F + 40);
    Info.Fixed = Fixed;
  }
  llvm::Error Failure =
      forEachChild(Bytes, *Root, [&](const VersionBlock &Child) -> llvm::Error {
        if (Child.Key == "StringFileInfo")
          return forEachChild(
              Bytes, Child, [&](const VersionBlock &Table) -> llvm::Error {
                return forEachChild(
                    Bytes, Table,
                    [&](const VersionBlock &String) -> llvm::Error {
                      // The value is UTF-16 text to the first NUL, whatever
                      // the block's type says.
                      const size_t End = String.ChildrenAt > String.ValueAt
                                             ? String.ChildrenAt
                                             : String.End;
                      const auto Chars =
                          utf16Length(Bytes, String.ValueAt, End);
                      Info.Strings.push_back(
                          {Table.Key, String.Key,
                           utf16(Bytes, String.ValueAt,
                                 Chars ? *Chars : (End - String.ValueAt) / 2)});
                      return llvm::Error::success();
                    });
              });
        if (Child.Key == "VarFileInfo")
          return forEachChild(
              Bytes, Child, [&](const VersionBlock &Var) -> llvm::Error {
                if (Var.Key != "Translation")
                  return llvm::Error::success();
                const size_t End =
                    std::min(Var.ValueAt + Var.ValueLength, Var.End);
                for (size_t At = Var.ValueAt; At + 4 <= End; At += 4)
                  Info.Translations.push_back(
                      {read16le(Bytes.data() + At),
                       read16le(Bytes.data() + At + 2)});
                return llvm::Error::success();
              });
        return llvm::Error::success();
      });
  if (Failure)
    return std::move(Failure);
  return Info;
}

llvm::Expected<std::vector<std::pair<uint32_t, std::string>>>
decodeStringTable(uint32_t Block, llvm::ArrayRef<uint8_t> Bytes) {
  if (Block == 0 || Block > 0x1000)
    return malformed("string table block " + llvm::Twine(Block) +
                     " is none a string id can name");
  std::vector<std::pair<uint32_t, std::string>> Strings;
  size_t At = 0;
  for (uint32_t K = 0; K < 16; ++K) {
    if (At + 2 > Bytes.size())
      return malformed("string table block " + llvm::Twine(Block) +
                       " ends before its sixteenth string");
    const uint16_t Chars = read16le(Bytes.data() + At);
    if (At + 2 + size_t(Chars) * 2 > Bytes.size())
      return malformed("a string of block " + llvm::Twine(Block) +
                       " runs past its data");
    if (Chars)
      Strings.push_back({(Block - 1) * 16 + K, utf16(Bytes, At + 2, Chars)});
    At += 2 + size_t(Chars) * 2;
  }
  return Strings;
}

llvm::Expected<std::vector<std::pair<uint32_t, std::string>>>
decodeMessageTable(llvm::ArrayRef<uint8_t> Bytes, unsigned MaxEntries) {
  std::vector<std::pair<uint32_t, std::string>> Messages;
  if (Bytes.size() < 4)
    return malformed("a message table holds no block count");
  const uint32_t Blocks = read32le(Bytes.data());
  if (4 + uint64_t(Blocks) * 12 > Bytes.size())
    return malformed("a message table's blocks run past its data");
  for (uint32_t B = 0; B < Blocks; ++B) {
    const uint8_t *Header = Bytes.data() + 4 + B * 12;
    const uint32_t Low = read32le(Header), High = read32le(Header + 4);
    uint64_t At = read32le(Header + 8);
    if (High < Low)
      return malformed("a message table block's ids run backwards");
    for (uint64_t Id = Low; Id <= High; ++Id) {
      if (Messages.size() >= MaxEntries)
        return malformed("a message table holds more messages than are read");
      if (At + 4 > Bytes.size())
        return malformed("a message lies past its table");
      const uint16_t Length = read16le(Bytes.data() + At);
      const uint16_t Flags = read16le(Bytes.data() + At + 2);
      if (Length < 4 || At + Length > Bytes.size())
        return malformed("a message runs past its table");
      const auto Text = Bytes.slice(At + 4, Length - 4);
      std::string Message =
          Flags & 1   ? utf16(Text, 0, Text.size() / 2)
          : Flags & 2 ? std::string(reinterpret_cast<const char *>(Text.data()),
                                    Text.size())
                      : latin1(Text);
      trimNuls(Message);
      Messages.push_back({static_cast<uint32_t>(Id), std::move(Message)});
      At += Length;
    }
  }
  return Messages;
}

namespace {

/// Reads a resource's fields at offsets checked against its data.
class Fields {
public:
  explicit Fields(llvm::ArrayRef<uint8_t> Bytes) : Bytes(Bytes) {}

  bool fits(size_t At, size_t Size) const {
    return At <= Bytes.size() && Bytes.size() - At >= Size;
  }
  uint16_t u16(size_t At) const { return read16le(Bytes.data() + At); }
  uint32_t u32(size_t At) const { return read32le(Bytes.data() + At); }

  /// The NUL-terminated UTF-16 text at \p At; \p At moves past its NUL.
  llvm::Expected<std::string> text(size_t &At) const {
    const auto Chars = utf16Length(Bytes, At, Bytes.size());
    if (!Chars)
      return malformed("a resource's text has no end");
    std::string Out = utf16(Bytes, At, *Chars);
    At += (*Chars + 1) * 2;
    return Out;
  }

  /// A name or an ordinal (sz_Or_Ord): none, 0xFFFF and a number, or text.
  llvm::Expected<std::pair<std::string, std::optional<uint16_t>>>
  nameOrOrdinal(size_t &At) const {
    if (!fits(At, 2))
      return malformed("a resource's name runs past its data");
    const uint16_t First = u16(At);
    if (First == 0) {
      At += 2;
      return std::pair<std::string, std::optional<uint16_t>>{"", std::nullopt};
    }
    if (First == 0xFFFF) {
      if (!fits(At, 4))
        return malformed("a resource's ordinal runs past its data");
      const uint16_t Ordinal = u16(At + 2);
      At += 4;
      return std::pair<std::string, std::optional<uint16_t>>{"", Ordinal};
    }
    auto Text = text(At);
    if (!Text)
      return Text.takeError();
    return std::pair<std::string, std::optional<uint16_t>>{std::move(*Text),
                                                           std::nullopt};
  }

private:
  llvm::ArrayRef<uint8_t> Bytes;
};

/// The window class a dialog's control names by ordinal or by name.
std::string
controlClass(const std::pair<std::string, std::optional<uint16_t>> &Name) {
  if (!Name.second)
    return Name.first;
  switch (*Name.second) {
  case 0x80:
    return "Button";
  case 0x81:
    return "Edit";
  case 0x82:
    return "Static";
  case 0x83:
    return "ListBox";
  case 0x84:
    return "ScrollBar";
  case 0x85:
    return "ComboBox";
  default:
    return "#" + std::to_string(*Name.second);
  }
}

std::string
nameText(const std::pair<std::string, std::optional<uint16_t>> &Name) {
  return Name.second ? "#" + std::to_string(*Name.second) : Name.first;
}

} // namespace

llvm::Expected<Dialog> decodeDialog(llvm::ArrayRef<uint8_t> Bytes,
                                    unsigned MaxControls) {
  const Fields F(Bytes);
  Dialog D;
  size_t At = 0;
  uint16_t Count = 0;
  if (F.fits(0, 4) && F.u16(0) == 1 && F.u16(2) == 0xFFFF) {
    // DLGTEMPLATEEX: version, signature, help id, extended and plain
    // styles, the count of its controls and its place.
    if (!F.fits(0, 26))
      return malformed("a dialog template is shorter than its header");
    D.Extended = true;
    D.Style = F.u32(12);
    Count = F.u16(16);
    D.X = int16_t(F.u16(18));
    D.Y = int16_t(F.u16(20));
    D.Width = int16_t(F.u16(22));
    D.Height = int16_t(F.u16(24));
    At = 26;
  } else {
    // DLGTEMPLATE: style, extended style, the count of its controls and
    // its place.
    if (!F.fits(0, 18))
      return malformed("a dialog template is shorter than its header");
    D.Style = F.u32(0);
    Count = F.u16(8);
    D.X = int16_t(F.u16(10));
    D.Y = int16_t(F.u16(12));
    D.Width = int16_t(F.u16(14));
    D.Height = int16_t(F.u16(16));
    At = 18;
  }
  auto Menu = F.nameOrOrdinal(At);
  if (!Menu)
    return Menu.takeError();
  D.Menu = nameText(*Menu);
  auto Class = F.nameOrOrdinal(At);
  if (!Class)
    return Class.takeError();
  D.Class = nameText(*Class);
  auto Title = F.text(At);
  if (!Title)
    return Title.takeError();
  D.Title = std::move(*Title);
  // DS_SETFONT: its point size (and an extended one's weight, italic and
  // character set), then its typeface.
  if (D.Style & 0x40) {
    const size_t Skip = D.Extended ? 6 : 2;
    if (!F.fits(At, Skip))
      return malformed("a dialog's font runs past its data");
    At += Skip;
    auto Font = F.text(At);
    if (!Font)
      return Font.takeError();
    D.Font = std::move(*Font);
  }
  for (uint16_t K = 0; K < Count; ++K) {
    if (D.Controls.size() >= MaxControls)
      return malformed("a dialog has more controls than are read");
    At = align4(At);
    DialogControl C;
    if (D.Extended) {
      if (!F.fits(At, 24))
        return malformed("a dialog's control runs past its data");
      C.Style = F.u32(At + 8);
      C.X = int16_t(F.u16(At + 12));
      C.Y = int16_t(F.u16(At + 14));
      C.Width = int16_t(F.u16(At + 16));
      C.Height = int16_t(F.u16(At + 18));
      C.Id = F.u32(At + 20);
      At += 24;
    } else {
      if (!F.fits(At, 18))
        return malformed("a dialog's control runs past its data");
      C.Style = F.u32(At);
      C.X = int16_t(F.u16(At + 8));
      C.Y = int16_t(F.u16(At + 10));
      C.Width = int16_t(F.u16(At + 12));
      C.Height = int16_t(F.u16(At + 14));
      C.Id = F.u16(At + 16);
      At += 18;
    }
    auto ControlClass = F.nameOrOrdinal(At);
    if (!ControlClass)
      return ControlClass.takeError();
    C.Class = controlClass(*ControlClass);
    auto Text = F.nameOrOrdinal(At);
    if (!Text)
      return Text.takeError();
    C.Text = nameText(*Text);
    // The control's creation data: its size word, then the words it counts,
    // in either form, as the dialog managers of Wine and ReactOS step over
    // it (DIALOG_GetControl32); Microsoft's page for DLGITEMTEMPLATE says
    // the word counts itself, its page for DLGITEMTEMPLATEEX that it does
    // not.
    if (!F.fits(At, 2))
      return malformed("a dialog's control runs past its data");
    const uint16_t Extra = F.u16(At);
    const size_t Skip = 2 + size_t(Extra & ~1u);
    if (!F.fits(At, Skip))
      return malformed("a dialog control's data runs past its data");
    At += Skip;
    D.Controls.push_back(std::move(C));
  }
  return D;
}

namespace {

llvm::Error menuLevel(const Fields &F, size_t &At, bool Extended,
                      const std::string &Path, unsigned Depth,
                      unsigned MaxItems, unsigned MaxDepth,
                      std::vector<MenuItem> &Out) {
  if (Depth > MaxDepth)
    return malformed("a menu nests deeper than is read");
  while (true) {
    if (Out.size() >= MaxItems)
      return malformed("a menu has more items than are read");
    MenuItem Item;
    bool Last = false, Popup = false;
    if (Extended) {
      // MENUEX_TEMPLATE_ITEM: type, state, id, resource flags, text.
      At = align4(At);
      if (!F.fits(At, 14))
        return malformed("a menu item runs past its data");
      const uint32_t Type = F.u32(At);
      const uint32_t Id = F.u32(At + 8);
      const uint16_t Info = F.u16(At + 12);
      At += 14;
      auto Text = F.text(At);
      if (!Text)
        return Text.takeError();
      Popup = Info & 0x01;
      Last = Info & 0x80;
      Item.Separator = Type & 0x800;
      Item.Path = Path.empty() ? *Text : Path + " > " + *Text;
      if (Id)
        Item.Id = Id;
      if (Popup) {
        // A submenu's help id comes before its items.
        At = align4(At);
        if (!F.fits(At, 4))
          return malformed("a submenu runs past its data");
        At += 4;
      }
    } else {
      // NORMALMENUITEM (flags, id, text) or POPUPMENUITEM (flags, text).
      if (!F.fits(At, 2))
        return malformed("a menu item runs past its data");
      const uint16_t Flags = F.u16(At);
      At += 2;
      Popup = Flags & 0x10;
      Last = Flags & 0x80;
      if (!Popup) {
        if (!F.fits(At, 2))
          return malformed("a menu item runs past its data");
        Item.Id = F.u16(At);
        At += 2;
      }
      auto Text = F.text(At);
      if (!Text)
        return Text.takeError();
      Item.Separator =
          (Flags & 0x800) || (!Popup && !*Item.Id && Text->empty());
      Item.Path = Path.empty() ? *Text : Path + " > " + *Text;
    }
    Item.Popup = Popup;
    const std::string Inner = Item.Path;
    Out.push_back(std::move(Item));
    if (Popup)
      if (llvm::Error Failure = menuLevel(F, At, Extended, Inner, Depth + 1,
                                          MaxItems, MaxDepth, Out))
        return Failure;
    if (Last)
      return llvm::Error::success();
  }
}

} // namespace

llvm::Expected<std::vector<MenuItem>> decodeMenu(llvm::ArrayRef<uint8_t> Bytes,
                                                 unsigned MaxItems,
                                                 unsigned MaxDepth) {
  const Fields F(Bytes);
  if (!F.fits(0, 4))
    return malformed("a menu is shorter than its header");
  const uint16_t Version = F.u16(0);
  const uint16_t Offset = F.u16(2);
  if (Version > 1)
    return malformed("a menu is of version " + llvm::Twine(Version));
  // Items begin the header's offset past its offset field: MENUHEADER's
  // right after it, MENUEX's past the header's help id.
  size_t At = 4 + size_t(Offset);
  std::vector<MenuItem> Items;
  if (At >= Bytes.size())
    return Items;
  if (llvm::Error Failure =
          menuLevel(F, At, Version == 1, "", 0, MaxItems, MaxDepth, Items))
    return std::move(Failure);
  return Items;
}

llvm::Expected<std::vector<Accelerator>>
decodeAccelerators(llvm::ArrayRef<uint8_t> Bytes) {
  std::vector<Accelerator> Table;
  for (size_t At = 0; At + 8 <= Bytes.size(); At += 8) {
    const uint16_t Flags = read16le(Bytes.data() + At);
    Table.push_back({static_cast<uint16_t>(Flags & 0x7F),
                     read16le(Bytes.data() + At + 2),
                     read16le(Bytes.data() + At + 4)});
    if (Flags & 0x80)
      return Table;
  }
  return malformed("an accelerator table has no end");
}

} // namespace neverd::coff_loader
