//===- StaticLibrary.cpp - Members of static libraries --------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// LLVM's archive reader reads every layout of the ar format; this file
/// names a library's members, tells what each holds, and chooses one.
//===----------------------------------------------------------------------===//

#include "neverd/loader/Archive/StaticLibrary.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/BinaryFormat/Magic.h"
#include "llvm/Object/Archive.h"
#include "llvm/Object/COFF.h"

#include <system_error>

namespace neverd::archive {
namespace {

constexpr llvm::StringLiteral kIDPrefix = "ar.member.";

llvm::Error failure(std::errc Code, const llvm::Twine &Message) {
  return llvm::createStringError(std::make_error_code(Code), Message);
}

Contents contentsOf(llvm::StringRef Bytes) {
  using llvm::file_magic;
  switch (llvm::identify_magic(Bytes)) {
  case file_magic::elf_relocatable:
  case file_magic::elf_executable:
  case file_magic::elf_shared_object:
  case file_magic::coff_object:
  case file_magic::macho_object:
  case file_magic::macho_executable:
  case file_magic::macho_dynamically_linked_shared_lib:
  case file_magic::macho_bundle:
    return Contents::Object;
  case file_magic::coff_import_library:
    return Contents::ImportRecord;
  case file_magic::bitcode:
  case file_magic::coff_cl_gl_object:
    return Contents::Intermediate;
  default:
    return Contents::Other;
  }
}

} // namespace

std::optional<MemberChoice> parseMemberChoice(const llvm::json::Value &Value) {
  MemberChoice Choice;
  if (const auto Name = Value.getAsString()) {
    if (Name->empty() || Name->contains('\0'))
      return std::nullopt;
    Choice.Name = Name->str();
    return Choice;
  }
  if (const auto Index = Value.getAsUINT64()) {
    Choice.Index = *Index;
    return Choice;
  }
  return std::nullopt;
}

llvm::json::Value memberChoiceJSON(const MemberChoice &Choice) {
  if (Choice.Index)
    return *Choice.Index;
  return Choice.Name;
}

std::string memberID(uint64_t HeaderOffset) {
  return (kIDPrefix + "0x" + llvm::utohexstr(HeaderOffset, /*LowerCase=*/true))
      .str();
}

bool hasArchiveMagic(llvm::StringRef Bytes) {
  return llvm::identify_magic(Bytes) == llvm::file_magic::archive;
}

llvm::Expected<std::vector<Member>>
listMembers(const llvm::object::Archive &Library,
            llvm::function_ref<bool()> Stop) {
  std::vector<Member> Members;
  llvm::StringMap<unsigned> Names;
  llvm::Error Iteration = llvm::Error::success();
  const llvm::StringRef File = Library.getData();
  for (const auto &Child : Library.children(Iteration)) {
    if (Stop && Stop()) {
      llvm::consumeError(std::move(Iteration));
      return failure(std::errc::operation_canceled,
                     "reading the static library was cancelled");
    }
    auto Name = Child.getName();
    if (!Name) {
      llvm::consumeError(std::move(Iteration));
      return Name.takeError();
    }
    auto Size = Child.getSize();
    if (!Size) {
      llvm::consumeError(std::move(Iteration));
      return Size.takeError();
    }
    Member M;
    M.Name = Name->str();
    M.HeaderOffset = Child.getChildOffset();
    M.Size = *Size;
    M.External = Library.isThin();
    if (!M.External) {
      auto Bytes = Child.getBuffer();
      if (!Bytes) {
        llvm::consumeError(std::move(Iteration));
        return Bytes.takeError();
      }
      M.DataOffset = static_cast<uint64_t>(Bytes->data() - File.data());
      M.Kind = contentsOf(*Bytes);
      M.Bytes = *Bytes;
      // An import record's data holds the symbol's name and then the DLL's,
      // each ending with a zero.
      if (M.Kind == Contents::ImportRecord &&
          Bytes->size() >= sizeof(llvm::object::coff_import_header)) {
        const auto *Header =
            reinterpret_cast<const llvm::object::coff_import_header *>(
                Bytes->data());
        const llvm::StringRef Strings =
            Bytes->drop_front(sizeof(*Header)).take_front(Header->SizeOfData);
        M.ImportedLibrary = Strings.split('\0').second.split('\0').first.str();
      }
    }
    ++Names[M.Name];
    Members.push_back(std::move(M));
  }
  if (Iteration)
    return std::move(Iteration);
  for (Member &M : Members)
    M.Key = Names[M.Name] == 1 ? M.Name : memberID(M.HeaderOffset);
  return Members;
}

llvm::Expected<const Member *> selectMember(llvm::ArrayRef<Member> Members,
                                            const MemberChoice &Choice) {
  if (Choice.empty())
    return failure(std::errc::invalid_argument,
                   "Expected a member id, name or index");
  if (Choice.Index) {
    if (*Choice.Index >= Members.size())
      return failure(std::errc::invalid_argument, "Unknown archive member");
    return &Members[*Choice.Index];
  }
  const Member *Selected = nullptr;
  for (const Member &M : Members) {
    if (M.Name != Choice.Name && memberID(M.HeaderOffset) != Choice.Name)
      continue;
    if (Selected)
      return failure(std::errc::invalid_argument,
                     "Ambiguous archive member name. Select its id or index");
    Selected = &M;
  }
  if (!Selected)
    return failure(std::errc::invalid_argument, "Unknown archive member");
  return Selected;
}

llvm::Expected<const Member *> soleObject(llvm::ArrayRef<Member> Members) {
  const Member *Only = nullptr;
  unsigned Objects = 0;
  std::string Listed;
  for (const Member &M : Members) {
    if (M.External || M.Kind != Contents::Object)
      continue;
    if (Objects < 4)
      Listed += (Objects ? ", " : "") + M.Key;
    ++Objects;
    Only = &M;
  }
  if (Objects == 1)
    return Only;
  if (!Objects)
    return failure(std::errc::invalid_argument,
                   "the static library holds no object file NeverD reads");
  return failure(std::errc::invalid_argument,
                 "the static library holds " + llvm::Twine(Objects) +
                     " object files (" + Listed + (Objects > 4 ? ", ..." : "") +
                     "): choose one by its name, id or position with " +
                     kMemberKey);
}

llvm::Expected<const Member *>
memberDefining(const llvm::object::Archive &Library,
               llvm::ArrayRef<Member> Members, llvm::StringRef Symbol) {
  for (const std::string &Name : {Symbol.str(), ("_" + Symbol).str()}) {
    auto Found = Library.findSym(Name);
    if (!Found)
      return Found.takeError();
    if (!*Found)
      continue;
    const uint64_t Header = (*Found)->getChildOffset();
    for (const Member &M : Members)
      if (M.HeaderOffset == Header)
        return &M;
  }
  return nullptr;
}

} // namespace neverd::archive
