//===- LinuxFileXAttrs.cpp - Observed extended attribute reads -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "LinuxFiles.h"
#include "LinuxKernelAvailability.h"
#include "LinuxUserMemory.h"

namespace neverd::emulation::linux_model {
llvm::Expected<std::optional<uint64_t>>
LinuxFiles::readAttributeName(uint64_t Address, std::string &Name) {
  for (uint64_t I = 0; I < XAttrNameLimit; ++I) {
    if (Address >= Layout.UserLimit || I >= Layout.UserLimit - Address)
      return std::optional<uint64_t>(uint64_t(0) - BadAddress);
    auto Access = CPU.canAccess(Address + I, 1, Read | UserAccessible);
    if (!Access)
      return Access.takeError();
    if (!*Access)
      return std::optional<uint64_t>(uint64_t(0) - BadAddress);
    auto Byte = CPU.readInteger(Address + I, 1);
    if (!Byte)
      return Byte.takeError();
    if (!*Byte)
      return I ? std::optional<uint64_t>()
               : std::optional<uint64_t>(uint64_t(0) - RangeError);
    Name.push_back(static_cast<char>(*Byte));
  }
  return std::optional<uint64_t>(uint64_t(0) - RangeError);
}

llvm::Expected<std::optional<uint64_t>> LinuxFiles::extendedAttribute(
    ServiceKind Kind, const ProcessServiceEvent &Event,
    const std::optional<LinuxKernelOptions> &Kernel, ProcessResult &Result) {
  if (!Options)
    return unsupported(Result, FileInputsMissing);
  const bool Listing = Kind == ServiceKind::ListXAttr ||
                       Kind == ServiceKind::LListXAttr ||
                       Kind == ServiceKind::FListXAttr;
  const auto Order = Kernel ? xattrQueryImport(*Kernel) : std::nullopt;
  if (!Listing && !Order)
    return unsupported(Result, XAttrKernel);
  const auto Target = Event.Arguments[0];
  const std::string *Identity = nullptr;
  std::string Name;
  if (!Listing && *Order == LinuxXAttrQueryImport::NameBeforeTarget) {
    auto Error = readAttributeName(Event.Arguments[1], Name);
    if (!Error)
      return Error.takeError();
    if (*Error)
      return *Error;
  }
  if (Kind == ServiceKind::FGetXAttr || Kind == ServiceKind::FListXAttr) {
    auto FD = Descriptors.find(uint32_t(Target));
    if (FD == Descriptors.end())
      return std::optional<uint64_t>(uint64_t(0) - BadDescriptor);
    if (const auto *File = std::get_if<OpenFile>(FD->second.get()))
      Identity = &File->Path;
  } else {
    auto Imported = readPath(Target);
    if (!Imported)
      return Imported.takeError();
    if (const auto *Error = std::get_if<uint32_t>(&*Imported))
      return std::optional<uint64_t>(uint64_t(0) - *Error);
    auto [Path, Error] =
        walkPath(std::get<std::string>(*Imported), AtCurrentDirectory, Result);
    if (!Path)
      return Error;
    switch (lookupPath(Path->Name, Path->RequiresDirectory)) {
    case PathKind::SymbolicLink:
    case PathKind::LinkTraversal:
      return unsupported(Result, FileLinkTraversal);
    case PathKind::UnmodeledProc:
      return unsupported(Result, "proc entry has no modeled semantics");
    case PathKind::Missing:
      return std::optional<uint64_t>(uint64_t(0) - NoEntry);
    case PathKind::NotDirectory:
      return std::optional<uint64_t>(uint64_t(0) - NotDirectory);
    case PathKind::File:
      Identity = fileIdentity(Path->Name);
      break;
    case PathKind::ProcFile:
    case PathKind::Device:
    case PathKind::Directory:
      break;
    }
  }
  if (!Listing && *Order == LinuxXAttrQueryImport::TargetBeforeName) {
    auto Error = readAttributeName(Event.Arguments[1], Name);
    if (!Error)
      return Error.takeError();
    if (*Error)
      return *Error;
  }
  // Keys are initial file identities, shared by paths and open descriptions.
  // Neither the presence nor the visibility of a name grants a read.
  if (!Identity)
    return unsupported(Result, XAttrObservation);
  const auto It = Options->ExtendedAttributes.find(*Identity);
  if (It == Options->ExtendedAttributes.end())
    return unsupported(Result, XAttrObservation);
  const auto &Attrs = It->second;
  using Reply = std::optional<uint64_t>;
  const auto Address = Event.Arguments[Listing ? 1 : 2];
  const auto Size = Event.Arguments[Listing ? 2 : 3];
  std::vector<uint8_t> Names;
  llvm::ArrayRef<uint8_t> Bytes;
  if (Listing) {
    if (const auto *Error = std::get_if<uint32_t>(&Attrs.List))
      return Reply(uint64_t(0) - *Error);
    const auto *List = std::get_if<std::vector<std::string>>(&Attrs.List);
    if (!List)
      return unsupported(Result, XAttrObservation);
    for (const auto &Entry : *List) {
      Names.insert(Names.end(), Entry.begin(), Entry.end());
      Names.push_back(0);
    }
    Bytes = Names;
  } else {
    auto Query = Attrs.Queries.find(Name);
    if (Query == Attrs.Queries.end())
      return unsupported(Result, XAttrObservation);
    if (const auto *Error = std::get_if<uint32_t>(&Query->second))
      return Reply(uint64_t(0) - *Error);
    Bytes = std::get<std::vector<uint8_t>>(Query->second);
  }
  if (!Size || Bytes.empty())
    return Reply(Bytes.size());
  if (Size < Bytes.size())
    return Reply(uint64_t(0) - RangeError);
  auto Stored = writeUserMemory(CPU, Layout, Address, Bytes);
  if (!Stored)
    return Stored.takeError();
  if (*Stored == UserWriteResult::MixedAccess)
    return unsupported(Result, XAttrPartialOutput);
  return Reply(*Stored == UserWriteResult::Stored ? Bytes.size()
                                                  : uint64_t(0) - BadAddress);
}
} // namespace neverd::emulation::linux_model
