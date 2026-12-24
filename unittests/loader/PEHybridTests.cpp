//===- PEHybridTests.cpp - ARM64EC and ARM64X images ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Hybrid PE images, built from C by Clang for ARM64EC and native ARM64 and
/// linked by lld-link, with a load configuration and CHPE metadata written
/// here from the layouts in LLVM's Object/COFF.h: an ARM64EC image, whose
/// header says AMD64, and an ARM64X image, which holds a native view and an
/// x64 one. The loader reads both as AArch64 code, keeps its x64 code out,
/// and exports each function at the ARM64EC code its x64 thunk leads to.
//===----------------------------------------------------------------------===//

#include "PEHybridFixture.h"
#include "gtest/gtest.h"

#include "neverd/loader/COFF/COFFLoader.h"
#include "neverd/loader/LoadCandidate.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Object/COFF.h"
#include "llvm/Support/MemoryBuffer.h"

#include <algorithm>
#include <string>
#include <vector>

using namespace neverd;

namespace {

using PEHybrid = test::PEHybridFixture;

const Export *exportNamed(const BinaryImage &Image, llvm::StringRef Name) {
  for (const Export &E : Image.Exports)
    if (E.Name == Name)
      return &E;
  return nullptr;
}

const HybridCodeRange *rangeAt(const BinaryImage &Image, va_t Address) {
  for (const HybridCodeRange &Range : Image.HybridCodeRanges)
    if (Address >= Range.Start && Address < Range.End)
      return &Range;
  return nullptr;
}

// An ARM64EC image says AMD64 in its header; its code is ARM64EC code but
// for the x64 thunks x64 callers enter it through. Each export names its
// thunk, which leads to the function's ARM64EC code.
TEST_F(PEHybrid, AnARM64ECImageIsAArch64CodeWithoutItsX64Code) {
  const auto Path = ecImage();
  ASSERT_TRUE(Path);
  COFFLoader Loader;
  auto Image = Loader.load(*Path);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Arch, Arch::AArch64);
  EXPECT_EQ(Image->HybridMachine, llvm::COFF::IMAGE_FILE_MACHINE_ARM64EC);
  ASSERT_FALSE(Image->HybridRedirections.empty());
  const auto Thunk =
      llvm::find_if(Image->HybridCodeRanges, [](const HybridCodeRange &Range) {
        return Range.Kind == HybridCodeKind::Amd64;
      });
  ASSERT_NE(Thunk, Image->HybridCodeRanges.end());
  EXPECT_FALSE(Image->isCodeAddress(Thunk->Start));
  EXPECT_FALSE(Image->isCodeRange(Thunk->Start, 4));
  for (const char *Name : {"add_ec", "mix_ec"}) {
    const Export *E = exportNamed(*Image, Name);
    ASSERT_TRUE(E) << Name;
    const HybridCodeRange *Range = rangeAt(*Image, E->Addr);
    ASSERT_TRUE(Range) << Name;
    EXPECT_EQ(Range->Kind, HybridCodeKind::Arm64EC) << Name;
    EXPECT_TRUE(Image->isCodeAddress(E->Addr)) << Name;
  }
}

// An ARM64X image holds a native view, whose export table its own header
// names, and an x64 one, whose export table its dynamic value relocations
// name: the loader exports the functions of both, the x64 view's at their
// ARM64EC code.
TEST_F(PEHybrid, AnARM64XImageExportsTheFunctionsOfBothViews) {
  const auto Path = hybridImage();
  ASSERT_TRUE(Path);
  COFFLoader Loader;
  auto Image = Loader.load(*Path);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Arch, Arch::AArch64);
  EXPECT_EQ(Image->HybridMachine, llvm::COFF::IMAGE_FILE_MACHINE_ARM64X);
  const Export *Own = exportNamed(*Image, "add_native");
  ASSERT_TRUE(Own);
  ASSERT_TRUE(rangeAt(*Image, Own->Addr));
  EXPECT_EQ(rangeAt(*Image, Own->Addr)->Kind, HybridCodeKind::Arm64);
  for (const char *Name : {"add_ec", "mix_ec"}) {
    const Export *E = exportNamed(*Image, Name);
    ASSERT_TRUE(E) << Name;
    ASSERT_TRUE(rangeAt(*Image, E->Addr)) << Name;
    EXPECT_EQ(rangeAt(*Image, E->Addr)->Kind, HybridCodeKind::Arm64EC) << Name;
  }
}

// ARM64EC code calls an import through the auxiliary IAT, which mirrors
// the IAT: its slot is the import of the IAT slot it mirrors.
TEST_F(PEHybrid, ACallThroughTheAuxiliaryIATIsACallOfTheImport) {
  const auto Path = callingImage();
  ASSERT_TRUE(Path);
  COFFLoader Loader;
  auto Image = Loader.load(*Path);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  ASSERT_EQ(Image->HybridAuxiliaryImportSlots.size(), 1u);
  const auto [Mirror, Slot] = Image->HybridAuxiliaryImportSlots.front();
  EXPECT_NE(Mirror, Slot);
  const Import *Imp = Image->findImportAt(Mirror);
  ASSERT_TRUE(Imp);
  EXPECT_EQ(Imp->Name, "ext_twice");
  EXPECT_EQ(Imp->IATAddr, Slot);
  const auto Names = Image->getImportAddressNames();
  ASSERT_TRUE(Names.count(Mirror));
  EXPECT_EQ(Names.at(Mirror), "ext_twice");
}

// An ARM64EC image's header is its x64 view's: its exception directory
// holds the record of its x64 code's function, and the CHPE metadata's
// ExtraRFETable those of its ARM64EC code. The loader reads the latter,
// and leaves the x64 function its export enters out.
TEST_F(PEHybrid, AnARM64ECImagesFunctionRecordsAreItsExtraTable) {
  const auto Path = mixedImage();
  ASSERT_TRUE(Path);
  COFFLoader Loader;
  auto Image = Loader.load(*Path);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  const Export *X64 = exportNamed(*Image, "framed_x64");
  ASSERT_TRUE(X64);
  ASSERT_TRUE(rangeAt(*Image, X64->Addr));
  EXPECT_EQ(rangeAt(*Image, X64->Addr)->Kind, HybridCodeKind::Amd64);
  EXPECT_FALSE(Image->isCodeAddress(X64->Addr));
  ASSERT_FALSE(Image->ExceptionMetadata.Functions.empty());
  for (const ExceptionFunction &F : Image->ExceptionMetadata.Functions) {
    const HybridCodeRange *Range = rangeAt(*Image, F.CodeRange.Begin);
    ASSERT_TRUE(Range) << std::hex << F.CodeRange.Begin;
    EXPECT_NE(Range->Kind, HybridCodeKind::Amd64)
        << std::hex << F.CodeRange.Begin;
  }
}

// ARM64EC code calls through call checkers the system fills, whose slots
// the CHPE metadata names: the loader records them.
TEST_F(PEHybrid, TheCallCheckersSlotsAreRecorded) {
  const auto Path = callingImage();
  ASSERT_TRUE(Path);
  COFFLoader Loader;
  auto Image = Loader.load(*Path);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  ASSERT_EQ(Image->HybridCallCheckers.size(), 2u);
  for (const va_t Slot : Image->HybridCallCheckers) {
    EXPECT_TRUE(Image->hybridCallChecker(Slot));
    EXPECT_FALSE(Image->isCodeAddress(Slot));
  }
}

// The x64 view of an ARM64EC image reads its x64 code: the function its
// export enters directly, and the thunks its other exports name, which lead
// into its ARM64EC code, now the code of another processor.
TEST_F(PEHybrid, TheX64ViewOfAnARM64ECImageReadsItsX64Code) {
  const auto Path = mixedImage();
  ASSERT_TRUE(Path);
  COFFLoader Loader;
  Loader.setHybridView("x64");
  auto Image = Loader.load(*Path);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Arch, Arch::X64);
  EXPECT_EQ(Image->HybridMachine, llvm::COFF::IMAGE_FILE_MACHINE_ARM64EC);
  for (const char *Name : {"framed_x64", "add_ec"}) {
    const Export *E = exportNamed(*Image, Name);
    ASSERT_TRUE(E) << Name;
    ASSERT_TRUE(rangeAt(*Image, E->Addr)) << Name;
    EXPECT_EQ(rangeAt(*Image, E->Addr)->Kind, HybridCodeKind::Amd64) << Name;
    EXPECT_TRUE(Image->isCodeAddress(E->Addr)) << Name;
  }
  const auto Native =
      llvm::find_if(Image->HybridCodeRanges, [](const HybridCodeRange &Range) {
        return Range.Kind == HybridCodeKind::Arm64EC;
      });
  ASSERT_NE(Native, Image->HybridCodeRanges.end());
  EXPECT_FALSE(Image->isCodeAddress(Native->Start));
}

// The x64 view of an ARM64X image is the file with its dynamic value
// relocations applied: its exports are the x64 view's, at the thunks x64
// callers enter by. The image keeps the file's own digest.
TEST_F(PEHybrid, TheX64ViewOfAnARM64XImageIsTheFileAsAnX64ProcessMapsIt) {
  const auto Path = hybridImage();
  ASSERT_TRUE(Path);
  COFFLoader Native;
  auto Own = Native.load(*Path);
  ASSERT_TRUE(static_cast<bool>(Own)) << llvm::toString(Own.takeError());
  COFFLoader Loader;
  Loader.setHybridView("x64");
  auto Image = Loader.load(*Path);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Arch, Arch::X64);
  EXPECT_EQ(Image->InputFileSHA256, Own->InputFileSHA256);
  // The bytes the image keeps are those its sections map, the relocated
  // ones: each section's bytes are those at its place in them, and the PE
  // inventory holds, as it does for the native view.
  for (const Segment &Seg : Image->Segments) {
    const size_t Bytes = std::min<size_t>(Seg.Data.size(), Seg.FileSz);
    ASSERT_LE(Seg.FileOff + Bytes, Image->Raw.size()) << Seg.Name;
    EXPECT_TRUE(std::equal(Seg.Data.begin(), Seg.Data.begin() + Bytes,
                           Image->Raw.begin() + Seg.FileOff))
        << Seg.Name;
  }
  const auto Sections = [](const BinaryImage &I) {
    return static_cast<size_t>(llvm::count_if(
        I.Sections, [](const Section &S) { return !S.IsImageHeader; }));
  };
  EXPECT_TRUE(
      COFFLoader::hasExpectedPEMappingInventory(*Image, Sections(*Image)));
  EXPECT_TRUE(COFFLoader::hasExpectedPEMappingInventory(*Own, Sections(*Own)));
  EXPECT_FALSE(exportNamed(*Image, "add_native"));
  for (const char *Name : {"add_ec", "mix_ec"}) {
    const Export *E = exportNamed(*Image, Name);
    ASSERT_TRUE(E) << Name;
    ASSERT_TRUE(rangeAt(*Image, E->Addr)) << Name;
    EXPECT_EQ(rangeAt(*Image, E->Addr)->Kind, HybridCodeKind::Amd64) << Name;
  }
}

// The x64 view of an ARM64EC image reads the records its exception
// directory holds, its x64 code's, not the ExtraRFETable the AArch64 view
// reads.
TEST_F(PEHybrid, TheX64ViewsFunctionRecordsAreItsExceptionDirectory) {
  const auto Path = mixedImage();
  ASSERT_TRUE(Path);
  auto Buffer = llvm::MemoryBuffer::getFile(*Path);
  ASSERT_TRUE(static_cast<bool>(Buffer));
  auto Object =
      llvm::object::COFFObjectFile::create((*Buffer)->getMemBufferRef());
  ASSERT_TRUE(static_cast<bool>(Object)) << llvm::toString(Object.takeError());
  const llvm::object::data_directory *Directory =
      (*Object)->getDataDirectory(llvm::COFF::EXCEPTION_TABLE);
  ASSERT_TRUE(Directory);
  COFFLoader Loader;
  Loader.setHybridView("x64");
  auto Image = Loader.load(*Path);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->ExceptionMetadata.DirectoryRVA,
            Directory->RelativeVirtualAddress);
  EXPECT_EQ(Image->ExceptionMetadata.DirectorySize, Directory->Size);
  ASSERT_FALSE(Image->ExceptionMetadata.Functions.empty());
  for (const ExceptionFunction &F : Image->ExceptionMetadata.Functions) {
    const HybridCodeRange *Range = rangeAt(*Image, F.CodeRange.Begin);
    ASSERT_TRUE(Range) << std::hex << F.CodeRange.Begin;
    EXPECT_EQ(Range->Kind, HybridCodeKind::Amd64)
        << std::hex << F.CodeRange.Begin;
  }
}

// The two views of an ARM64X image can export one name, each for code of
// its own: the native view's export keeps the name, and the x64 view's, at
// its ARM64EC code, takes the `#` ARM64EC names its code with.
TEST_F(PEHybrid, TheX64ViewsExportOfANativeNameTakesAHash) {
  const auto Path = sharedNameImage();
  ASSERT_TRUE(Path);
  COFFLoader Loader;
  auto Image = Loader.load(*Path);
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  const Export *Own = exportNamed(*Image, "shared_name");
  const Export *X64 = exportNamed(*Image, "#shared_name");
  ASSERT_TRUE(Own);
  ASSERT_TRUE(X64);
  EXPECT_NE(Own->Addr, X64->Addr);
  ASSERT_TRUE(rangeAt(*Image, Own->Addr));
  EXPECT_EQ(rangeAt(*Image, Own->Addr)->Kind, HybridCodeKind::Arm64);
  ASSERT_TRUE(rangeAt(*Image, X64->Addr));
  EXPECT_EQ(rangeAt(*Image, X64->Addr)->Kind, HybridCodeKind::Arm64EC);
}

// The load dialog lists a hybrid image's x64 view as a row of its own.
TEST_F(PEHybrid, IdentifyListsTheX64View) {
  const auto Path = hybridImage();
  ASSERT_TRUE(Path);
  auto Buffer = llvm::MemoryBuffer::getFile(*Path);
  ASSERT_TRUE(static_cast<bool>(Buffer));
  std::vector<LoadCandidate> Rows;
  COFFLoader::identify((*Buffer)->getMemBufferRef(), Rows);
  ASSERT_EQ(Rows.size(), 2u);
  EXPECT_EQ(Rows[0].TheArch, Arch::AArch64);
  EXPECT_TRUE(Rows[0].HybridView.empty());
  EXPECT_EQ(Rows[1].TheArch, Arch::X64);
  EXPECT_EQ(Rows[1].HybridView, "x64");
  EXPECT_TRUE(Rows[1].Loadable);
}

// A code map that names code for a machine of no known kind is malformed:
// the load says so rather than guess what the range holds.
TEST_F(PEHybrid, ACodeMapOfNoKnownMachineIsRefused) {
  const auto Path = ecImage();
  ASSERT_TRUE(Path);
  auto Buffer = llvm::MemoryBuffer::getFile(*Path);
  ASSERT_TRUE(static_cast<bool>(Buffer));
  std::string Bytes((*Buffer)->getBuffer());
  {
    auto Obj = llvm::object::COFFObjectFile::create(
        llvm::MemoryBufferRef(Bytes, "ec.dll"));
    ASSERT_TRUE(static_cast<bool>(Obj)) << llvm::toString(Obj.takeError());
    const llvm::object::chpe_metadata *Chpe = (*Obj)->getCHPEMetadata();
    ASSERT_TRUE(Chpe);
    ASSERT_GT(uint32_t(Chpe->CodeMapCount), 0u);
    uintptr_t Entry = 0;
    ASSERT_FALSE(static_cast<bool>((*Obj)->getRvaPtr(Chpe->CodeMap, Entry)));
    // The first range's start, whose two low bits name its machine.
    Bytes[Entry - reinterpret_cast<uintptr_t>(Bytes.data())] |= 3;
  }
  COFFLoader Loader;
  auto Image =
      Loader.loadBuffer(llvm::MemoryBufferRef(Bytes, "patched-ec.dll"));
  ASSERT_FALSE(static_cast<bool>(Image));
  EXPECT_NE(llvm::toString(Image.takeError()).find("no known kind"),
            std::string::npos);
}

} // namespace
