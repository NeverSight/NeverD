//===- MachOI386RelocationPipelineTests.cpp - i386 relocations ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "MachOI386RelocationTestsDetail.h"
#include "gtest/gtest.h"

#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/X86/I386PicAddress.h"

#include <vector>

namespace {

using namespace neverd;
using namespace neverd::macho_loader::detail;
using namespace neverd::macho_i386_test;

TEST(I386PicAddress, AReloadFoldsToWhatEveryStoreReachingItWrote) {
  // clang -O0 spills the PC a POP loads to a frame slot and reloads it before
  // it adds the GOT displacement. The reload folds only as what the stores
  // reaching it wrote, as the view's frame proof names them: the PC itself,
  // not a number equal to it, and never two different values.
  const auto Temp = [](int Id) {
    MedVar V;
    V.Kind = MedVar::Temp;
    V.TheArch = Arch::X86;
    V.Id = Id;
    V.Size = 4;
    return V;
  };
  const MedVar Popped = Temp(1), Reloaded = Temp(2), GOT = Temp(3);
  MedFunc Func;
  Func.I386GetPcModels.push_back({Popped, Popped, 0x124C});
  MedOp Load;
  Load.Opcode = NdOp::LOAD;
  Load.Output = Reloaded;
  Load.addInput(Temp(4));
  MedOp Add;
  Add.Opcode = NdOp::INT_ADD;
  Add.Output = GOT;
  Add.addInput(Reloaded);
  Add.addInput(MedVar::makeConst(0x2DA8, 4, ConstantAddressProvenance::Scalar));
  Func.Blocks.emplace_back().Ops = {Load, Add};
  const auto Definition = [&](const MedVar &V) -> const MedOp * {
    for (const MedOp &Op : Func.Blocks.front().Ops)
      if (Op.Output == V)
        return &Op;
    return nullptr;
  };
  EXPECT_EQ(foldI386PicAddress(Func, GOT, Definition), std::nullopt);
  const auto Fold = [&](std::vector<MedVar> Stored) {
    return foldI386PicAddress(
        Func, GOT, Definition,
        [&](const MedOp &Reload, std::vector<MedVar> &Sources) {
          EXPECT_EQ(Reload.Output, Reloaded);
          Sources = Stored;
          return !Stored.empty();
        });
  };
  EXPECT_EQ(Fold({Popped}), std::optional<uint64_t>(0x3FF4));
  EXPECT_EQ(Fold({Popped, Popped}), std::optional<uint64_t>(0x3FF4));
  EXPECT_EQ(Fold({}), std::nullopt);
  EXPECT_EQ(Fold({Popped, Temp(5)}), std::nullopt);
  EXPECT_EQ(Fold({MedVar::makeConst(0x124C, 4)}), std::nullopt);
}

TEST_F(MachOI386Relocation, SectionDefinedFunctionAtZeroIsRetainedAndDetected) {
  auto Path = fixture("test_macho_i386.o");
  auto ImgOrErr = loadBinary(Path);
  ASSERT_TRUE(static_cast<bool>(ImgOrErr))
      << llvm::toString(ImgOrErr.takeError());
  const BinaryImage &Img = *ImgOrErr;
  EXPECT_EQ(Img.Format, BinaryFormat::MachO);
  EXPECT_EQ(Img.Arch, Arch::X86);
  EXPECT_EQ(Img.Bits, Bitness::Bits32);
  EXPECT_TRUE(Img.IsRelocatable);

  auto Add =
      std::find_if(Img.Symbols.begin(), Img.Symbols.end(),
                   [](const Symbol &S) { return S.Name == "_i386_add"; });
  ASSERT_NE(Add, Img.Symbols.end());
  EXPECT_TRUE(Add->IsFunc);
  EXPECT_EQ(Add->Addr, 0u);
  for (llvm::StringRef DataName :
       {"_global_value", "_local_bias", "_readonly_value", "_i386_dispatch",
        "_i386_readonly_dispatch"}) {
    EXPECT_EQ(std::count_if(Img.Symbols.begin(), Img.Symbols.end(),
                            [&](const Symbol &S) {
                              return S.Name == DataName && S.IsFunc;
                            }),
              0u);
    EXPECT_EQ(
        std::count_if(Img.Exports.begin(), Img.Exports.end(),
                      [&](const Export &E) { return E.Name == DataName; }),
        0u);
  }

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Arch::X86));
  FuncDetector Detector;
  auto Functions = Detector.detect(Img, Dec);
  EXPECT_NE(std::find(Functions.begin(), Functions.end(),
                      std::make_pair(va_t(0), std::string("_i386_add"))),
            Functions.end());
  for (llvm::StringRef DataName :
       {"_global_value", "_local_bias", "_readonly_value", "_i386_dispatch",
        "_i386_readonly_dispatch"})
    EXPECT_EQ(
        std::count_if(Functions.begin(), Functions.end(),
                      [&](const auto &F) { return F.second == DataName; }),
        0u);
}

TEST_F(MachOI386Relocation,
       ZExtConstantDoesNotCreatePointerMirrorWithoutPointerSlots) {
  auto Bytes = readBinaryFile(fixture("test_macho_i386.o"));
  auto Data = rawSectionLayout(Bytes, section_names::macho::Data);
  ASSERT_TRUE(Data.has_value());
  for (uint32_t Offset : {8u, 12u}) {
    auto RelocOffset = findRawRelocation(Bytes, *Data, Offset);
    ASSERT_TRUE(RelocOffset.has_value());
    // Keep this mutation deliberately narrower than an i386 pointer. A
    // four-byte relocation stored in data is a real DataPtrRelocSlot under the
    // shared occurrence contract and must produce a mirror; a two-byte field
    // remains an integer relation and exercises the zext false-positive guard.
    writeRawRelocation(Bytes, *RelocOffset, Offset,
                       plainRelocationWord(2, false, 1, false,
                                           llvm::MachO::GENERIC_RELOC_VANILLA));
    writeSectionField(Bytes, *Data, Offset, Data->Address);
  }

  fs::path Path = writeMutation("zext_without_pointer_slots.o", Bytes);
  auto ImgOrErr = loadBinary(Path);
  ASSERT_TRUE(static_cast<bool>(ImgOrErr))
      << llvm::toString(ImgOrErr.takeError());
  EXPECT_TRUE(ImgOrErr->CodePtrRelocSlots.empty());
  EXPECT_TRUE(ImgOrErr->DataPtrRelocSlots.empty());

  auto LLVM = liftToLLVMIR(Path);
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  EXPECT_EQ(LLVM.out.find("@__nd_codeptr_"), std::string::npos);
}

TEST_F(MachOI386Relocation,
       DispatchUsesRelinkablePointerToRecompiledZeroAddressFunction) {
  auto PICBytes = readBinaryFile(fixture("test_macho_i386.o"));
  auto PICObj = createMachOObject(PICBytes);
  auto PICText =
      PICObj ? findSection(*PICObj, section_names::macho::Text) : std::nullopt;
  auto PICData = rawSectionLayout(PICBytes, section_names::macho::Data);
  ASSERT_NE(PICObj, nullptr);
  ASSERT_TRUE(PICText.has_value());
  ASSERT_TRUE(PICData.has_value());

  std::optional<uint64_t> DispatchImmediateOffset;
  for (const auto &Reloc : relocations(*PICText)) {
    auto Info = PICObj->getRelocation(Reloc.getRawDataRefImpl());
    uint32_t Type = PICObj->getAnyRelocationType(Info);
    if ((Type == llvm::MachO::GENERIC_RELOC_SECTDIFF ||
         Type == llvm::MachO::GENERIC_RELOC_LOCAL_SECTDIFF) &&
        PICObj->getScatteredRelocationValue(Info) == PICData->Address + 8) {
      DispatchImmediateOffset = Reloc.getOffset();
      break;
    }
  }
  ASSERT_TRUE(DispatchImmediateOffset.has_value());

  auto PICImgOrErr = loadBinary(fixture("test_macho_i386.o"));
  ASSERT_TRUE(static_cast<bool>(PICImgOrErr))
      << llvm::toString(PICImgOrErr.takeError());
  const Section *LoadedText =
      PICImgOrErr->getSectionByName(section_names::macho::Text);
  const Section *LoadedData =
      PICImgOrErr->getSectionByName(section_names::macho::Data);
  ASSERT_NE(LoadedText, nullptr);
  ASSERT_NE(LoadedData, nullptr);
  EXPECT_EQ(PICImgOrErr->CodePtrRelocSlots.count(LoadedText->VA +
                                                 *DispatchImmediateOffset),
            0u);
  EXPECT_EQ(PICImgOrErr->CodePtrRelocSlots.count(LoadedData->VA), 0u);
  EXPECT_EQ(PICImgOrErr->CodePtrRelocSlots.count(LoadedData->VA + 4), 0u);
  EXPECT_NE(PICImgOrErr->CodePtrRelocSlots.count(LoadedData->VA + 8), 0u);
  EXPECT_NE(PICImgOrErr->WritableRelocDataAddrs.count(LoadedData->VA + 8), 0u);

  const Symbol *Dispatch = findSymbol(*PICImgOrErr, "_i386_call_dispatch");
  ASSERT_NE(Dispatch, nullptr);
  Decoder Decoder;
  ASSERT_TRUE(Decoder.init(Arch::X86));
  CFGBuilder Builder;
  const LowFunc Low = Builder.build(*PICImgOrErr, Decoder, Dispatch->Addr,
                                    "_i386_call_dispatch");
  ASSERT_EQ(Low.I386GetPcOccurrences.size(), 1u);
  const I386GetPcOccurrence &GetPc = Low.I386GetPcOccurrences.front();
  EXPECT_TRUE(GetPc.RawPCAuthenticated);
  const LowOp *SeedCopy = nullptr;
  for (const LowBlock &Block : Low.Blocks)
    for (const LowOp &Op : Block.Ops)
      if (Op.Addr == GetPc.InstructionAddr && Op.Seq == GetPc.OpSeq &&
          Op.Opcode == GetPc.OutputOpcode && Op.Output == GetPc.OutputWitness) {
        ASSERT_EQ(SeedCopy, nullptr);
        SeedCopy = &Op;
      }
  ASSERT_NE(SeedCopy, nullptr);
  ASSERT_EQ(SeedCopy->NumInputs, 1u);
  EXPECT_EQ(GetPc.InputWitness, SeedCopy->Inputs[0]);

  LowToMedConverter Converter;
  Converter.setBinaryImage(&*PICImgOrErr);
  const MedFunc Med = Converter.convert(Low, Arch::X86, BinaryFormat::MachO);
  ASSERT_EQ(Med.I386GetPcModels.size(), 1u);
  EXPECT_EQ(Med.I386GetPcModels.front().PCValue, GetPc.PCValue);

  for (llvm::StringRef Name : {llvm::StringRef("test_macho_i386.o"),
                               llvm::StringRef("test_macho_i386_nopic.o")}) {
    SCOPED_TRACE(Name.str());
    auto LLVM = liftToLLVMIR(fixture(Name));
    ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
    EXPECT_NE(LLVM.out.find("@i386_call_dispatch"), std::string::npos);
    EXPECT_NE(LLVM.out.find("ptrtoint (ptr @i386_add to i32)"),
              std::string::npos);
  }
}

TEST_P(MachOI386Pipeline, CompletesLiftAndDecompilation) {
  const fs::path Path = fixture(GetParam().FixtureName);
  verifyAllStages(Path);
  verifyNoUnlifted(Path);

  auto ImgOrErr = loadBinary(Path);
  ASSERT_TRUE(static_cast<bool>(ImgOrErr))
      << llvm::toString(ImgOrErr.takeError());
  const Symbol *Global = findSymbol(*ImgOrErr, "_global_value");
  const Symbol *Local = findSymbol(*ImgOrErr, "_local_bias");
  ASSERT_NE(Global, nullptr);
  ASSERT_NE(Local, nullptr);

  auto LLVM = liftToLLVMIR(Path);
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  EXPECT_NE(LLVM.out.find("@i386_add"), std::string::npos);
  EXPECT_NE(LLVM.out.find("@i386_global_address"), std::string::npos);
  const std::string IndexType =
      "i" + std::to_string(ImgOrErr->getPointerSize() * 8);
  auto HasGlobalReference = [&](llvm::StringRef Name, va_t Address) {
    if (LLVM.out.find(Name.str()) != std::string::npos ||
        LLVM.out.find(IndexType + " " + std::to_string(Address) + " to ptr") !=
            std::string::npos)
      return true;
    const Segment *Seg = ImgOrErr->getSegmentFor(Address);
    if (!Seg)
      return false;
    std::string Mirror = "@__nd_codeptr_" + llvm::utohexstr(Seg->VA);
    if (LLVM.out.find(Mirror) == std::string::npos)
      return false;
    uint64_t Offset = Address - Seg->VA;
    return Offset == 0 ||
           LLVM.out.find(Mirror + ", " + IndexType + " " +
                         std::to_string(Offset)) != std::string::npos;
  };
  EXPECT_TRUE(HasGlobalReference("_global_value", Global->Addr));
  EXPECT_TRUE(HasGlobalReference("_local_bias", Local->Addr));

  auto Decompile = decompileToHighC(Path);
  ASSERT_EQ(Decompile.exitCode, 0) << Decompile.err;
  auto CBytes = readBinaryFile(tmpFile("decompiled_high.c"));
  ASSERT_FALSE(CBytes.empty());
  llvm::StringRef C(reinterpret_cast<const char *>(CBytes.data()),
                    CBytes.size());
  EXPECT_TRUE(C.contains("i386_add"));
  EXPECT_TRUE(C.contains("i386_global_address"));
  EXPECT_FALSE(C.contains_insensitive("unlifted"));
}

INSTANTIATE_TEST_SUITE_P(
    ThinObjects, MachOI386Pipeline,
    ::testing::Values(MachOI386PipelineCase{"test_macho_i386.o", "PIC"},
                      MachOI386PipelineCase{"test_macho_i386_nopic.o",
                                            "NoPIC"}),
    [](const ::testing::TestParamInfo<MachOI386PipelineCase> &Info) {
      return Info.param.TestName;
    });

} // namespace
