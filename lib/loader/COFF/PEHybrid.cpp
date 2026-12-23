//===- PEHybrid.cpp - Hybrid PE images ------------------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "PEHybrid.h"

#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/MemoryBuffer.h"

#include <algorithm>
#include <cstring>
#include <string>

namespace neverd::coff_loader {
namespace {
using namespace llvm::COFF;
using namespace llvm::object;

llvm::Error invalid(const llvm::Twine &Message) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                 "coff: hybrid image: " + Message);
}

/// The \p Count records of \p Size bytes each at \p RVA, which must lie in
/// one section of \p Obj.
llvm::Expected<llvm::ArrayRef<uint8_t>> records(const COFFObjectFile &Obj,
                                                uint32_t RVA, uint32_t Count,
                                                size_t Size, const char *What) {
  if (Count == 0)
    return llvm::ArrayRef<uint8_t>();
  const uint64_t Bytes = uint64_t(Count) * Size;
  if (Bytes > UINT32_MAX)
    return invalid(llvm::Twine("its ") + What + " is larger than an image");
  llvm::ArrayRef<uint8_t> Contents;
  if (llvm::Error Failure = Obj.getRvaAndSizeAsBytes(
          RVA, static_cast<uint32_t>(Bytes), Contents, What))
    return std::move(Failure);
  return Contents;
}

/// The image address of \p RVA, where it has one.
llvm::Expected<va_t> addressOf(uint64_t ImageBase, uint64_t RVA,
                               const char *What) {
  if (RVA > InvalidVA - ImageBase)
    return invalid(llvm::Twine("its ") + What +
                   " names an address past the image");
  return ImageBase + RVA;
}

} // namespace

llvm::Error readHybridMetadata(const COFFObjectFile &Obj, BinaryImage &Img,
                               uint64_t ImageBase) {
  const uint16_t Machine = Obj.getMachine();
  const chpe_metadata *Metadata = Obj.getCHPEMetadata();
  if (!Metadata || (Machine != IMAGE_FILE_MACHINE_ARM64EC &&
                    Machine != IMAGE_FILE_MACHINE_ARM64X))
    return llvm::Error::success();
  Img.HybridMachine = Machine;

  // What machine each range of code is for, by the two low bits of its
  // start.
  auto Map = records(Obj, Metadata->CodeMap, Metadata->CodeMapCount,
                     sizeof(chpe_range_entry), "code map");
  if (!Map)
    return Map.takeError();
  for (size_t At = 0; At < Map->size(); At += sizeof(chpe_range_entry)) {
    chpe_range_entry Entry;
    std::memcpy(&Entry, Map->data() + At, sizeof(Entry));
    if (Entry.getType() > chpe_range_type::Amd64)
      return invalid("its code map names code for a machine of no known "
                     "kind, " +
                     llvm::Twine(Entry.getType()));
    if (Entry.Length == 0)
      continue;
    auto Start = addressOf(ImageBase, Entry.getStart(), "code map");
    if (!Start)
      return Start.takeError();
    if (Entry.Length > InvalidVA - *Start)
      return invalid("its code map names a range past the image");
    Img.HybridCodeRanges.push_back(
        {*Start, *Start + Entry.Length,
         static_cast<HybridCodeKind>(Entry.getType())});
  }
  llvm::sort(Img.HybridCodeRanges,
             [](const HybridCodeRange &L, const HybridCodeRange &R) {
               return L.Start < R.Start;
             });
  for (size_t K = 1; K < Img.HybridCodeRanges.size(); ++K)
    if (Img.HybridCodeRanges[K].Start < Img.HybridCodeRanges[K - 1].End)
      return invalid("ranges of its code map overlap at 0x" +
                     llvm::utohexstr(Img.HybridCodeRanges[K].Start));

  // Where each x64 thunk leads in the ARM64EC code.
  auto Redirections = records(
      Obj, Metadata->RedirectionMetadata, Metadata->RedirectionMetadataCount,
      sizeof(chpe_redirection_entry), "redirection metadata");
  if (!Redirections)
    return Redirections.takeError();
  for (size_t At = 0; At < Redirections->size();
       At += sizeof(chpe_redirection_entry)) {
    chpe_redirection_entry Entry;
    std::memcpy(&Entry, Redirections->data() + At, sizeof(Entry));
    auto Source = addressOf(ImageBase, Entry.Source, "redirection metadata");
    if (!Source)
      return Source.takeError();
    auto Destination =
        addressOf(ImageBase, Entry.Destination, "redirection metadata");
    if (!Destination)
      return Destination.takeError();
    Img.HybridRedirections.push_back({*Source, *Destination});
  }
  llvm::sort(Img.HybridRedirections);

  // The slots of the indirect call checkers, which the system fills: the
  // metadata's words for them hold __os_arm64x_check_icall and
  // __os_arm64x_check_icall_cfg. The word before them names the slot of
  // __os_arm64x_check_call, whose contract NeverD has no source for.
  for (const uint32_t Slot :
       {uint32_t(Metadata->__os_arm64x_dispatch_icall),
        uint32_t(Metadata->__os_arm64x_dispatch_icall_cfg)}) {
    if (!Slot)
      continue;
    auto Address = addressOf(ImageBase, Slot, "call checker");
    if (!Address)
      return Address.takeError();
    Img.HybridCallCheckers.push_back(*Address);
  }
  llvm::sort(Img.HybridCallCheckers);
  Img.HybridCallCheckers.erase(llvm::unique(Img.HybridCallCheckers),
                               Img.HybridCallCheckers.end());
  for (size_t K = 1; K < Img.HybridRedirections.size(); ++K)
    if (Img.HybridRedirections[K].first == Img.HybridRedirections[K - 1].first)
      return invalid("its redirection metadata leads the thunk at 0x" +
                     llvm::utohexstr(Img.HybridRedirections[K].first) +
                     " to two places");
  return llvm::Error::success();
}

void readHybridImportSlots(const COFFObjectFile &Obj, BinaryImage &Img,
                           uint64_t ImageBase) {
  const chpe_metadata *Metadata = Obj.getCHPEMetadata();
  const data_directory *Table = Obj.getDataDirectory(IAT);
  if (!Img.HybridMachine || !Metadata || !Metadata->AuxiliaryIAT || !Table ||
      !Table->RelativeVirtualAddress || !Table->Size ||
      uint64_t(Metadata->AuxiliaryIAT) + Table->Size > InvalidVA - ImageBase ||
      uint64_t(Table->RelativeVirtualAddress) + Table->Size >
          InvalidVA - ImageBase)
    return;
  const va_t Begin = ImageBase + Table->RelativeVirtualAddress;
  const va_t End = Begin + Table->Size;
  const va_t Mirror = ImageBase + Metadata->AuxiliaryIAT;
  for (const Import &Imp : Img.Imports)
    if (!Imp.IsDelayImport && Imp.IATAddr >= Begin && Imp.IATAddr < End)
      Img.HybridAuxiliaryImportSlots.push_back(
          {Mirror + (Imp.IATAddr - Begin), Imp.IATAddr});
  llvm::sort(Img.HybridAuxiliaryImportSlots);
  Img.HybridAuxiliaryImportSlots.erase(
      std::unique(Img.HybridAuxiliaryImportSlots.begin(),
                  Img.HybridAuxiliaryImportSlots.end()),
      Img.HybridAuxiliaryImportSlots.end());
}

va_t hybridEntry(const BinaryImage &Img, va_t Address) {
  if (!Img.foreignHybridCodeAt(Address))
    return Address;
  return Img.hybridRedirection(Address).value_or(Address);
}

llvm::Error addHybridViewExports(const COFFObjectFile &Obj, BinaryImage &Img,
                                 uint64_t ImageBase) {
  if (Obj.getMachine() != IMAGE_FILE_MACHINE_ARM64X)
    return llvm::Error::success();
  // The file as an x64 loader sees it, with its dynamic value relocations
  // applied: its export table is the x64 view's.
  const std::unique_ptr<llvm::MemoryBuffer> View = Obj.getHybridObjectView();
  if (!View)
    return llvm::Error::success();
  auto ViewObj = COFFObjectFile::create(View->getMemBufferRef());
  if (!ViewObj)
    return ViewObj.takeError();
  const size_t Native = Img.Exports.size();
  for (const ExportDirectoryEntryRef &Entry :
       (*ViewObj)->export_directories()) {
    llvm::StringRef Name;
    uint32_t RVA = 0, Ordinal = 0;
    bool Forwarded = false;
    if (llvm::Error Failure = Entry.getSymbolName(Name)) {
      llvm::consumeError(std::move(Failure));
      continue;
    }
    if (llvm::Error Failure = Entry.getExportRVA(RVA))
      return Failure;
    if (llvm::Error Failure = Entry.getOrdinal(Ordinal))
      return Failure;
    if (llvm::Error Failure = Entry.isForwarder(Forwarded))
      return Failure;
    if (Name.empty() || Forwarded)
      continue;
    auto Address = addressOf(ImageBase, RVA, "x64 view's export table");
    if (!Address)
      return Address.takeError();
    const va_t Code = hybridEntry(Img, *Address);
    // The native view's export of the name at the same code is this one;
    // its export of the name elsewhere is other code, and the x64 view's is
    // its ARM64EC code, which ARM64EC names with a leading `#`.
    std::string Own = Name.str();
    bool Known = false;
    for (size_t K = 0; K < Native && !Known; ++K)
      if (Img.Exports[K].Name == Own) {
        Known = Img.Exports[K].Addr == Code;
        Own.insert(Own.begin(), '#');
      }
    if (Known)
      continue;
    Export Exp;
    Exp.Name = std::move(Own);
    Exp.Ordinal = Ordinal;
    Exp.Addr = Code;
    Img.Exports.push_back(std::move(Exp));
  }
  return llvm::Error::success();
}

} // namespace neverd::coff_loader
