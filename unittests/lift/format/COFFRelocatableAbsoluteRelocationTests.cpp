//===- COFFRelocatableAbsoluteRelocationTests.cpp ------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "MachOThumbFixture.h"
#include "NeverDLiftFixture.h"
#include "gtest/gtest.h"

#include "neverd/loader/DirectBranch.h"
#include "neverd/loader/MachO/MachOARM32Mode.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BinaryLoading.h"

#include "llvm/BinaryFormat/COFF.h"
#include "llvm/Object/MachO.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace {

using namespace neverd;

class COFFRelocatableAbsoluteRelocation : public NeverDLiftTest {
protected:
  void SetUp() override {
    NeverDLiftTest::SetUp();
    if (!hasCrossTargetClang())
      GTEST_SKIP() << "cross-target relocation fixtures require Clang's "
                      "GNU-style driver";
  }

  fs::path compileCOFF(std::string_view Name, std::string_view Triple,
                       std::string_view Assembly) {
    const fs::path Source = tmpFile(std::string(Name) + ".s");
    const fs::path Object = tmpFile(std::string(Name) + ".obj");
    {
      std::ofstream OS(Source);
      EXPECT_TRUE(OS) << Source;
      OS << Assembly;
    }
    RunResult Compile =
        exec(NEVERD_TEST_CLANG, {"-target", std::string(Triple), "-c",
                                 Source.string(), "-o", Object.string()});
    if (Compile.exitCode != 0) {
      ADD_FAILURE() << "clang could not emit the COFF fixture: " << Compile.err;
      return {};
    }
    return Object;
  }

  static const Symbol *findSymbol(const BinaryImage &Img,
                                  std::string_view Name) {
    auto It = std::find_if(Img.Symbols.begin(), Img.Symbols.end(),
                           [&](const Symbol &Sym) { return Sym.Name == Name; });
    return It == Img.Symbols.end() ? nullptr : &*It;
  }

  /// The instructions the loader recorded as holding the high half of an
  /// address, each with that address, all of them inside \p Owner.
  static std::map<va_t, va_t> highHalves(const BinaryImage &Img,
                                         const Section &Owner) {
    std::map<va_t, va_t> Result;
    for (const auto &[Place, Half] : Img.InstructionPageAddressFragments) {
      EXPECT_EQ(Half.TargetOwnerVA, Owner.VA) << Place;
      Result[Place] = Half.TargetVA;
    }
    return Result;
  }

  fs::path compileI386PicObject(std::string_view Name, bool AlternateEntry) {
    auto Assembly = [&](uint32_t Displacement) {
      std::string Source = R"(
.text
.def coff_i386_pic_load; .scl 2; .type 32; .endef
.globl coff_i386_pic_load
coff_i386_pic_load:
  calll coff_i386_pic_pc
.globl coff_i386_pic_pc
coff_i386_pic_pc:
  popl %eax
  .byte 0x05
  .long )";
      Source += std::to_string(Displacement);
      Source += R"(
  movl (%eax), %eax
)";
      if (AlternateEntry)
        Source += R"(
  testl %ecx, %ecx
  jne coff_i386_pic_pc
)";
      Source += R"(
  retl

.section .rdata,"dr"
.p2align 2
.globl coff_i386_pic_data
coff_i386_pic_data:
  .long 0x11223344
)";
      return Source;
    };

    const fs::path Probe = compileCOFF(std::string(Name) + "_probe",
                                       "i686-pc-windows-msvc", Assembly(0));
    if (Probe.empty())
      return {};
    auto ProbeImage = loadBinary(Probe);
    if (!ProbeImage) {
      ADD_FAILURE() << "could not load the COFF PIC layout probe: "
                    << llvm::toString(ProbeImage.takeError());
      return {};
    }
    const Symbol *PC = findSymbol(*ProbeImage, "coff_i386_pic_pc");
    const Symbol *Data = findSymbol(*ProbeImage, "coff_i386_pic_data");
    if (!PC || !Data || Data->Addr < PC->Addr ||
        Data->Addr - PC->Addr > UINT32_MAX) {
      ADD_FAILURE() << "COFF PIC fixture layout is not representable";
      return {};
    }
    return compileCOFF(Name, "i686-pc-windows-msvc",
                       Assembly(static_cast<uint32_t>(Data->Addr - PC->Addr)));
  }
};

TEST_F(COFFRelocatableAbsoluteRelocation,
       AMD64REL32AppliesSignedInPlaceAddends) {
  const fs::path Object =
      compileCOFF("coff_rel32_addends_x64", "x86_64-pc-windows-msvc", R"(
.text
.globl rel32_positive
rel32_positive:
  leaq data_target+8(%rip), %rax
  retq

.globl rel32_negative
rel32_negative:
  leaq data_target-4(%rip), %rcx
  retq

.section .rdata,"dr"
.p2align 3
.globl data_target
data_target:
  .quad 0x1122334455667788
  .quad 0x99aabbccddeeff00
)");
  ASSERT_FALSE(Object.empty());

  auto ImgOrErr = loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImgOrErr))
      << llvm::toString(ImgOrErr.takeError());
  const BinaryImage &Img = *ImgOrErr;
  ASSERT_EQ(Img.Format, BinaryFormat::COFF);
  ASSERT_EQ(Img.Arch, Arch::X64);
  ASSERT_TRUE(Img.IsRelocatable);

  const Symbol *Positive = findSymbol(Img, "rel32_positive");
  const Symbol *Negative = findSymbol(Img, "rel32_negative");
  const Symbol *Target = findSymbol(Img, "data_target");
  ASSERT_NE(Positive, nullptr);
  ASSERT_NE(Negative, nullptr);
  ASSERT_NE(Target, nullptr);

  const va_t PositiveField = Positive->Addr + 3;
  const va_t NegativeField = Negative->Addr + 3;
  const uint8_t *PositiveBytes = Img.readVA(PositiveField, sizeof(uint32_t));
  const uint8_t *NegativeBytes = Img.readVA(NegativeField, sizeof(uint32_t));
  ASSERT_NE(PositiveBytes, nullptr);
  ASSERT_NE(NegativeBytes, nullptr);
  EXPECT_EQ(readLE<uint32_t>(PositiveBytes),
            static_cast<uint32_t>(Target->Addr + 8 - (PositiveField + 4)));
  EXPECT_EQ(readLE<uint32_t>(NegativeBytes),
            static_cast<uint32_t>(Target->Addr - 4 - (NegativeField + 4)));
}

TEST_F(COFFRelocatableAbsoluteRelocation, I386REL32AppliesSignedInPlaceAddend) {
  const fs::path Object =
      compileCOFF("coff_rel32_addend_x86", "i686-pc-windows-msvc", R"(
.text
.globl caller
caller:
  calll callee+4
  retl

.section .text$callee,"xr"
.globl callee
callee:
  retl
  retl
  retl
  retl
  retl
)");
  ASSERT_FALSE(Object.empty());

  auto ImgOrErr = loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImgOrErr))
      << llvm::toString(ImgOrErr.takeError());
  const BinaryImage &Img = *ImgOrErr;
  ASSERT_EQ(Img.Format, BinaryFormat::COFF);
  ASSERT_EQ(Img.Arch, Arch::X86);
  ASSERT_TRUE(Img.IsRelocatable);

  const Symbol *Caller = findSymbol(Img, "caller");
  const Symbol *Callee = findSymbol(Img, "callee");
  ASSERT_NE(Caller, nullptr);
  ASSERT_NE(Callee, nullptr);
  const va_t FieldVA = Caller->Addr + 1;
  const uint8_t *Bytes = Img.readVA(FieldVA, sizeof(uint32_t));
  ASSERT_NE(Bytes, nullptr);
  EXPECT_EQ(readLE<uint32_t>(Bytes),
            static_cast<uint32_t>(Callee->Addr + 4 - (FieldVA + 4)));
}

TEST_F(COFFRelocatableAbsoluteRelocation,
       I386CallNextPopDirectDataAddressUsesExactPostSSAOccurrence) {
  const fs::path Object =
      compileI386PicObject("coff_i386_pic_exact_data", false);
  ASSERT_FALSE(Object.empty());

  auto ImgOrErr = loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImgOrErr))
      << llvm::toString(ImgOrErr.takeError());
  const BinaryImage &Img = *ImgOrErr;
  ASSERT_EQ(Img.Format, BinaryFormat::COFF);
  ASSERT_EQ(Img.Arch, Arch::X86);
  ASSERT_TRUE(Img.IsRelocatable);

  const Symbol *Function = findSymbol(Img, "coff_i386_pic_load");
  const Symbol *PC = findSymbol(Img, "coff_i386_pic_pc");
  const Symbol *Data = findSymbol(Img, "coff_i386_pic_data");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(PC, nullptr);
  ASSERT_NE(Data, nullptr);
  EXPECT_EQ(PC->Addr, Function->Addr + 5);
  ASSERT_LT(PC->Addr, Data->Addr);
  const uint8_t *Displacement = Img.readVA(PC->Addr + 2, sizeof(uint32_t));
  ASSERT_NE(Displacement, nullptr);
  EXPECT_EQ(readLE<uint32_t>(Displacement), Data->Addr - PC->Addr);

  const RunResult LLVM = liftToLLVMIRUnopt(Object);
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  EXPECT_NE(LLVM.out.find("@__nd_data_"), std::string::npos) << LLVM.out;
  EXPECT_NE(LLVM.out.find("load volatile i32, ptr @__nd_data_"),
            std::string::npos)
      << LLVM.out;
}

TEST_F(COFFRelocatableAbsoluteRelocation,
       I386AlternatePopEntryDoesNotAuthenticateRawPC) {
  const fs::path Object =
      compileI386PicObject("coff_i386_pic_alternate_pop_entry", true);
  ASSERT_FALSE(Object.empty());

  auto ImgOrErr = loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImgOrErr))
      << llvm::toString(ImgOrErr.takeError());
  const BinaryImage &Img = *ImgOrErr;
  ASSERT_EQ(Img.Format, BinaryFormat::COFF);
  ASSERT_EQ(Img.Arch, Arch::X86);
  ASSERT_TRUE(Img.IsRelocatable);

  const Symbol *Function = findSymbol(Img, "coff_i386_pic_load");
  const Symbol *PC = findSymbol(Img, "coff_i386_pic_pc");
  const Symbol *Data = findSymbol(Img, "coff_i386_pic_data");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(PC, nullptr);
  ASSERT_NE(Data, nullptr);
  EXPECT_EQ(PC->Addr, Function->Addr + 5);
  ASSERT_LT(PC->Addr, Data->Addr);
  const uint8_t *Displacement = Img.readVA(PC->Addr + 2, sizeof(uint32_t));
  ASSERT_NE(Displacement, nullptr);
  EXPECT_EQ(readLE<uint32_t>(Displacement), Data->Addr - PC->Addr);

  const RunResult LLVM = liftToLLVMIRUnopt(Object);
  ASSERT_EQ(LLVM.exitCode, 0) << LLVM.err;
  EXPECT_EQ(LLVM.out.find("load volatile i32, ptr @__nd_data_"),
            std::string::npos)
      << LLVM.out;
  EXPECT_NE(LLVM.out.find("inttoptr"), std::string::npos) << LLVM.out;
}

TEST_F(COFFRelocatableAbsoluteRelocation,
       AMD64SeparatesFullDataSlotsFromExactInstructionFields) {
  const fs::path Object =
      compileCOFF("coff_absolute_occurrences_x64", "x86_64-pc-windows-msvc", R"(
.text
.globl addr64_immediate
addr64_immediate:
  movabsq $data_end, %rax
  retq

.globl addr64_negative_immediate
addr64_negative_immediate:
  movabsq $data_end-4, %rcx
  retq

.globl addr64_underflow_immediate
addr64_underflow_immediate:
  movabsq $data_target-0x2000, %rdx
  retq

.globl addr32_immediate
addr32_immediate:
  movl $data_target+4, %eax
  retq

.globl addr32_displacement
addr32_displacement:
  movl data_target, %eax
  retq

.globl addr32_negative_displacement
addr32_negative_displacement:
  movl data_end-4, %eax
  retq

.globl addr32_underflow_immediate
addr32_underflow_immediate:
  movl $data_target-0x2000, %edx
  retq

.globl addr32_zext_overflow_immediate
addr32_zext_overflow_immediate:
  movl $high_target+0x7fffffff, %edi
  retq

.globl addr32nb_immediate
addr32nb_immediate:
  .byte 0xb8
  .long data_end@IMGREL-4
  retq

.section .rdata,"dr"
.p2align 3
.globl full_data_slot
full_data_slot:
  .quad data_end
.globl narrow_data_slot
narrow_data_slot:
  .long data_target
.globl data_target
data_target:
  .long 7
.globl data_end
data_end:

.section .after,"dw"
  .long 13

.section .huge,"bw"
.space 0x80000000

.section .high,"bw"
.globl high_target
high_target:
  .space 0x80000000
)");
  ASSERT_FALSE(Object.empty());

  auto ImgOrErr = loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImgOrErr))
      << llvm::toString(ImgOrErr.takeError());
  const BinaryImage &Img = *ImgOrErr;
  ASSERT_EQ(Img.Format, BinaryFormat::COFF);
  ASSERT_EQ(Img.Arch, Arch::X64);
  ASSERT_TRUE(Img.IsRelocatable);

  const Symbol *Target = findSymbol(Img, "data_target");
  ASSERT_NE(Target, nullptr);
  ASSERT_LT(Target->Addr, 0x2000ULL);
  const Section *SemanticOwner = Img.getSectionFor(Target->Addr);
  ASSERT_NE(SemanticOwner, nullptr);
  ASSERT_FALSE(Img.hasExecutableCodeOwnerAt(Target->Addr));
  const va_t OnePastTarget = Target->Addr + sizeof(uint32_t);
  const Symbol *DataEnd = findSymbol(Img, "data_end");
  ASSERT_NE(DataEnd, nullptr);
  EXPECT_EQ(DataEnd->Addr, OnePastTarget);
  const Section *NumericOwner = Img.getSectionFor(OnePastTarget);
  ASSERT_NE(NumericOwner, nullptr);
  EXPECT_EQ(NumericOwner->Name, ".after");
  EXPECT_EQ(NumericOwner->VA, OnePastTarget);
  EXPECT_TRUE(NumericOwner->isWritable());

  const Symbol *Addr64Underflow = findSymbol(Img, "addr64_underflow_immediate");
  const Symbol *Addr32Underflow = findSymbol(Img, "addr32_underflow_immediate");
  const Symbol *Addr32ZExtOverflow =
      findSymbol(Img, "addr32_zext_overflow_immediate");
  const Symbol *HighTarget = findSymbol(Img, "high_target");
  ASSERT_NE(Addr64Underflow, nullptr);
  ASSERT_NE(Addr32Underflow, nullptr);
  ASSERT_NE(Addr32ZExtOverflow, nullptr);
  ASSERT_NE(HighTarget, nullptr);
  const va_t Addr64UnderflowField = Addr64Underflow->Addr + 2;
  const va_t Addr32UnderflowField = Addr32Underflow->Addr + 1;
  const va_t Addr32ZExtOverflowField = Addr32ZExtOverflow->Addr + 1;
  const va_t Addr32UnencodableTarget = HighTarget->Addr + 0x7fffffffULL;
  ASSERT_GT(Addr32UnencodableTarget, UINT32_MAX);
  const Section *HighOwner = Img.getSectionFor(HighTarget->Addr);
  ASSERT_NE(HighOwner, nullptr);
  ASSERT_TRUE(HighOwner->isReadable());
  ASSERT_TRUE(HighOwner->contains(Addr32UnencodableTarget));

  unsigned Addr64Instructions = 0;
  unsigned Addr32Instructions = 0;
  unsigned Addr32NBInstructions = 0;
  unsigned UnderflowFields = 0;
  unsigned ZExtOverflowFields = 0;
  unsigned FullDataSlots = 0;
  unsigned NarrowDataSlots = 0;
  std::set<va_t> Addr64Targets;
  std::set<va_t> Addr32Targets;
  for (const RelocationEntry &Reloc : Img.Relocations) {
    if (Reloc.SymbolName != "data_target" && Reloc.SymbolName != "data_end" &&
        Reloc.SymbolName != "high_target")
      continue;
    const Section *Owner = Img.getSectionByName(Reloc.SectionName);
    ASSERT_NE(Owner, nullptr);
    const va_t FieldVA = Reloc.Address;
    ASSERT_TRUE(Owner->contains(FieldVA));

    if (FieldVA == Addr64UnderflowField || FieldVA == Addr32UnderflowField) {
      ++UnderflowFields;
      EXPECT_EQ(Img.DataAddressRelocOperands.count(FieldVA), 0u);
      EXPECT_EQ(Img.CodeAddressRelocOperands.count(FieldVA), 0u);
      EXPECT_EQ(Img.DataPtrRelocSlots.count(FieldVA), 0u);
      EXPECT_EQ(Img.CodePtrRelocSlots.count(FieldVA), 0u);
      if (FieldVA == Addr64UnderflowField) {
        EXPECT_EQ(Reloc.Type, llvm::COFF::IMAGE_REL_AMD64_ADDR64);
        const uint8_t *Bytes = Img.readVA(FieldVA, sizeof(uint64_t));
        ASSERT_NE(Bytes, nullptr);
        EXPECT_EQ(readLE<uint64_t>(Bytes), Target->Addr - 0x2000ULL);
      } else {
        EXPECT_EQ(Reloc.Type, llvm::COFF::IMAGE_REL_AMD64_ADDR32);
        const uint8_t *Bytes = Img.readVA(FieldVA, sizeof(uint32_t));
        ASSERT_NE(Bytes, nullptr);
        EXPECT_EQ(readLE<uint32_t>(Bytes),
                  static_cast<uint32_t>(Target->Addr - 0x2000ULL));
      }
      continue;
    }

    if (FieldVA == Addr32ZExtOverflowField) {
      ++ZExtOverflowFields;
      EXPECT_EQ(Reloc.Type, llvm::COFF::IMAGE_REL_AMD64_ADDR32);
      EXPECT_EQ(Img.DataAddressRelocOperands.count(FieldVA), 0u);
      EXPECT_EQ(Img.CodeAddressRelocOperands.count(FieldVA), 0u);
      EXPECT_EQ(Img.DataPtrRelocSlots.count(FieldVA), 0u);
      EXPECT_EQ(Img.CodePtrRelocSlots.count(FieldVA), 0u);
      const uint8_t *Bytes = Img.readVA(FieldVA, sizeof(uint32_t));
      ASSERT_NE(Bytes, nullptr);
      EXPECT_EQ(readLE<uint32_t>(Bytes),
                static_cast<uint32_t>(Addr32UnencodableTarget));
      continue;
    }

    if (Reloc.SectionName == ".text" &&
        Reloc.Type == llvm::COFF::IMAGE_REL_AMD64_ADDR64) {
      ++Addr64Instructions;
      auto It = Img.DataAddressRelocOperands.find(FieldVA);
      ASSERT_NE(It, Img.DataAddressRelocOperands.end());
      EXPECT_EQ(It->second.Width, 8u);
      EXPECT_EQ(It->second.EncodedValue, It->second.TargetVA);
      EXPECT_EQ(It->second.TargetOwnerVA, SemanticOwner->VA);
      Addr64Targets.insert(It->second.TargetVA);
      EXPECT_EQ(Img.DataPtrRelocSlots.count(FieldVA), 0u);
      EXPECT_EQ(Img.CodePtrRelocSlots.count(FieldVA), 0u);
    } else if (Reloc.SectionName == ".text" &&
               Reloc.Type == llvm::COFF::IMAGE_REL_AMD64_ADDR32) {
      ++Addr32Instructions;
      auto It = Img.DataAddressRelocOperands.find(FieldVA);
      ASSERT_NE(It, Img.DataAddressRelocOperands.end());
      EXPECT_EQ(It->second.Width, 4u);
      EXPECT_EQ(It->second.EncodedValue,
                static_cast<uint32_t>(It->second.TargetVA));
      EXPECT_EQ(It->second.TargetOwnerVA, SemanticOwner->VA);
      Addr32Targets.insert(It->second.TargetVA);
      EXPECT_EQ(Img.DataPtrRelocSlots.count(FieldVA), 0u);
      EXPECT_EQ(Img.CodePtrRelocSlots.count(FieldVA), 0u);
    } else if (Reloc.SectionName == ".text" &&
               Reloc.Type == llvm::COFF::IMAGE_REL_AMD64_ADDR32NB) {
      ++Addr32NBInstructions;
      EXPECT_EQ(Img.DataAddressRelocOperands.count(FieldVA), 0u);
      EXPECT_EQ(Img.CodeAddressRelocOperands.count(FieldVA), 0u);
      EXPECT_EQ(Img.DataPtrRelocSlots.count(FieldVA), 0u);
      EXPECT_EQ(Img.CodePtrRelocSlots.count(FieldVA), 0u);
      const uint8_t *Bytes = Img.readVA(FieldVA, sizeof(uint32_t));
      ASSERT_NE(Bytes, nullptr);
      EXPECT_EQ(readLE<uint32_t>(Bytes),
                static_cast<uint32_t>(Target->Addr - Img.Base));
    } else if (Reloc.SectionName == ".rdata" &&
               Reloc.Type == llvm::COFF::IMAGE_REL_AMD64_ADDR64) {
      ++FullDataSlots;
      EXPECT_EQ(Img.DataPtrRelocSlots.count(FieldVA), 1u);
      EXPECT_EQ(Img.CodePtrRelocSlots.count(FieldVA), 0u);
      EXPECT_EQ(Img.DataAddressRelocOperands.count(FieldVA), 0u);
      EXPECT_EQ(Img.CodeAddressRelocOperands.count(FieldVA), 0u);
      auto OwnerIt = Img.DataPtrRelocTargetOwners.find(FieldVA);
      ASSERT_NE(OwnerIt, Img.DataPtrRelocTargetOwners.end());
      EXPECT_EQ(OwnerIt->second, SemanticOwner->VA);
      const uint8_t *Bytes = Img.readVA(FieldVA, sizeof(uint64_t));
      ASSERT_NE(Bytes, nullptr);
      EXPECT_EQ(readLE<uint64_t>(Bytes), OnePastTarget);
    } else if (Reloc.SectionName == ".rdata" &&
               Reloc.Type == llvm::COFF::IMAGE_REL_AMD64_ADDR32) {
      ++NarrowDataSlots;
      EXPECT_EQ(Img.DataPtrRelocSlots.count(FieldVA), 0u);
      EXPECT_EQ(Img.CodePtrRelocSlots.count(FieldVA), 0u);
      EXPECT_EQ(Img.DataAddressRelocOperands.count(FieldVA), 0u);
      EXPECT_EQ(Img.CodeAddressRelocOperands.count(FieldVA), 0u);
    }
  }

  EXPECT_EQ(Addr64Instructions, 2u);
  EXPECT_EQ(Addr32Instructions, 3u);
  EXPECT_EQ(Addr32NBInstructions, 1u);
  EXPECT_EQ(UnderflowFields, 2u);
  EXPECT_EQ(ZExtOverflowFields, 1u);
  EXPECT_EQ(FullDataSlots, 1u);
  EXPECT_EQ(NarrowDataSlots, 1u);
  EXPECT_EQ(Addr64Targets, (std::set<va_t>{Target->Addr, OnePastTarget}));
  EXPECT_EQ(Addr32Targets, (std::set<va_t>{Target->Addr, OnePastTarget}));
  EXPECT_EQ(Img.RelocDataAddrs.count(Target->Addr), 1u);
  EXPECT_EQ(Img.RelocDataAddrs.count(OnePastTarget), 1u);
  EXPECT_EQ(Img.WritableRelocDataAddrs.count(OnePastTarget), 0u);
}

TEST_F(COFFRelocatableAbsoluteRelocation,
       I386DIR32SeparatesInstructionFieldsFromPointerSlots) {
  const fs::path Object =
      compileCOFF("coff_absolute_occurrences_x86", "i686-pc-windows-msvc", R"(
.text
.globl dir32_immediate
dir32_immediate:
  movl $data_target+4, %eax
  retl

.globl dir32_displacement
dir32_displacement:
  movl data_target, %eax
  retl

.globl dir32_negative_displacement
dir32_negative_displacement:
  movl data_end-4, %eax
  retl

.globl dir32_underflow_immediate
dir32_underflow_immediate:
  movl $data_target-0x2000, %edx
  retl

.globl dir32_zext_overflow_immediate
dir32_zext_overflow_immediate:
  movl $high_target+0x7fffffff, %edi
  retl

.section .rdata,"dr"
.p2align 2
.globl data_slot
data_slot:
  .long data_end
.globl data_target
data_target:
  .long 9
.globl data_end
data_end:

.section .after,"dw"
  .long 17

.section .huge,"bw"
.space 0x80000000

.section .high,"bw"
.globl high_target
high_target:
  .space 0x80000000
)");
  ASSERT_FALSE(Object.empty());

  auto ImgOrErr = loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImgOrErr))
      << llvm::toString(ImgOrErr.takeError());
  const BinaryImage &Img = *ImgOrErr;
  ASSERT_EQ(Img.Format, BinaryFormat::COFF);
  ASSERT_EQ(Img.Arch, Arch::X86);
  ASSERT_TRUE(Img.IsRelocatable);

  const Symbol *Target = findSymbol(Img, "data_target");
  ASSERT_NE(Target, nullptr);
  ASSERT_LT(Target->Addr, 0x2000ULL);
  const Section *SemanticOwner = Img.getSectionFor(Target->Addr);
  ASSERT_NE(SemanticOwner, nullptr);
  ASSERT_FALSE(Img.hasExecutableCodeOwnerAt(Target->Addr));
  const va_t OnePastTarget = Target->Addr + sizeof(uint32_t);
  const Symbol *DataEnd = findSymbol(Img, "data_end");
  ASSERT_NE(DataEnd, nullptr);
  EXPECT_EQ(DataEnd->Addr, OnePastTarget);
  const Section *NumericOwner = Img.getSectionFor(OnePastTarget);
  ASSERT_NE(NumericOwner, nullptr);
  EXPECT_EQ(NumericOwner->Name, ".after");
  EXPECT_EQ(NumericOwner->VA, OnePastTarget);
  EXPECT_TRUE(NumericOwner->isWritable());

  const Symbol *Underflow = findSymbol(Img, "dir32_underflow_immediate");
  const Symbol *ZExtOverflow = findSymbol(Img, "dir32_zext_overflow_immediate");
  const Symbol *HighTarget = findSymbol(Img, "high_target");
  ASSERT_NE(Underflow, nullptr);
  ASSERT_NE(ZExtOverflow, nullptr);
  ASSERT_NE(HighTarget, nullptr);
  const va_t UnderflowField = Underflow->Addr + 1;
  const va_t ZExtOverflowField = ZExtOverflow->Addr + 1;
  const va_t UnencodableTarget = HighTarget->Addr + 0x7fffffffULL;
  ASSERT_GT(UnencodableTarget, UINT32_MAX);
  const Section *HighOwner = Img.getSectionFor(HighTarget->Addr);
  ASSERT_NE(HighOwner, nullptr);
  ASSERT_TRUE(HighOwner->isReadable());
  ASSERT_TRUE(HighOwner->contains(UnencodableTarget));

  unsigned InstructionFields = 0;
  unsigned UnderflowFields = 0;
  unsigned ZExtOverflowFields = 0;
  unsigned PointerSlots = 0;
  std::set<va_t> InstructionTargets;
  for (const RelocationEntry &Reloc : Img.Relocations) {
    if ((Reloc.SymbolName != "data_target" && Reloc.SymbolName != "data_end" &&
         Reloc.SymbolName != "high_target") ||
        Reloc.Type != llvm::COFF::IMAGE_REL_I386_DIR32)
      continue;
    const Section *Owner = Img.getSectionByName(Reloc.SectionName);
    ASSERT_NE(Owner, nullptr);
    const va_t FieldVA = Reloc.Address;
    ASSERT_TRUE(Owner->contains(FieldVA));
    if (FieldVA == UnderflowField) {
      ++UnderflowFields;
      EXPECT_EQ(Img.DataAddressRelocOperands.count(FieldVA), 0u);
      EXPECT_EQ(Img.CodeAddressRelocOperands.count(FieldVA), 0u);
      EXPECT_EQ(Img.DataPtrRelocSlots.count(FieldVA), 0u);
      EXPECT_EQ(Img.CodePtrRelocSlots.count(FieldVA), 0u);
      const uint8_t *Bytes = Img.readVA(FieldVA, sizeof(uint32_t));
      ASSERT_NE(Bytes, nullptr);
      EXPECT_EQ(readLE<uint32_t>(Bytes),
                static_cast<uint32_t>(Target->Addr - 0x2000ULL));
      continue;
    }
    if (FieldVA == ZExtOverflowField) {
      ++ZExtOverflowFields;
      EXPECT_EQ(Img.DataAddressRelocOperands.count(FieldVA), 0u);
      EXPECT_EQ(Img.CodeAddressRelocOperands.count(FieldVA), 0u);
      EXPECT_EQ(Img.DataPtrRelocSlots.count(FieldVA), 0u);
      EXPECT_EQ(Img.CodePtrRelocSlots.count(FieldVA), 0u);
      const uint8_t *Bytes = Img.readVA(FieldVA, sizeof(uint32_t));
      ASSERT_NE(Bytes, nullptr);
      EXPECT_EQ(readLE<uint32_t>(Bytes),
                static_cast<uint32_t>(UnencodableTarget));
      continue;
    }
    if (Reloc.SectionName == ".text") {
      ++InstructionFields;
      auto It = Img.DataAddressRelocOperands.find(FieldVA);
      ASSERT_NE(It, Img.DataAddressRelocOperands.end());
      EXPECT_EQ(It->second.Width, 4u);
      EXPECT_EQ(It->second.EncodedValue, It->second.TargetVA);
      EXPECT_EQ(It->second.TargetOwnerVA, SemanticOwner->VA);
      InstructionTargets.insert(It->second.TargetVA);
      EXPECT_EQ(Img.DataPtrRelocSlots.count(FieldVA), 0u);
      EXPECT_EQ(Img.CodePtrRelocSlots.count(FieldVA), 0u);
    } else if (Reloc.SectionName == ".rdata") {
      ++PointerSlots;
      EXPECT_EQ(Img.DataPtrRelocSlots.count(FieldVA), 1u);
      EXPECT_EQ(Img.CodePtrRelocSlots.count(FieldVA), 0u);
      EXPECT_EQ(Img.DataAddressRelocOperands.count(FieldVA), 0u);
      EXPECT_EQ(Img.CodeAddressRelocOperands.count(FieldVA), 0u);
      auto OwnerIt = Img.DataPtrRelocTargetOwners.find(FieldVA);
      ASSERT_NE(OwnerIt, Img.DataPtrRelocTargetOwners.end());
      EXPECT_EQ(OwnerIt->second, SemanticOwner->VA);
      const uint8_t *Bytes = Img.readVA(FieldVA, sizeof(uint32_t));
      ASSERT_NE(Bytes, nullptr);
      EXPECT_EQ(readLE<uint32_t>(Bytes), OnePastTarget);
    }
  }

  EXPECT_EQ(InstructionFields, 3u);
  EXPECT_EQ(UnderflowFields, 1u);
  EXPECT_EQ(ZExtOverflowFields, 1u);
  EXPECT_EQ(PointerSlots, 1u);
  EXPECT_EQ(InstructionTargets, (std::set<va_t>{Target->Addr, OnePastTarget}));
  EXPECT_EQ(Img.RelocDataAddrs.count(Target->Addr), 1u);
  EXPECT_EQ(Img.RelocDataAddrs.count(OnePastTarget), 1u);
  EXPECT_EQ(Img.WritableRelocDataAddrs.count(OnePastTarget), 0u);
}

TEST_F(COFFRelocatableAbsoluteRelocation,
       ARM64AppliesPageOffsetAddendsAndAbsoluteSlots) {
  const fs::path Object =
      compileCOFF("coff_arm64_address_addends", "aarch64-pc-windows-msvc",
                  R"(
.text
.globl materialize_data
materialize_data:
  adrp x0, data_target+8
  add x0, x0, :lo12:data_target+8
  adrp x1, data_target+8
  ldr x1, [x1, :lo12:data_target+8]
  adrp x2, data_target+16
  ldr q0, [x2, :lo12:data_target+16]
  ret

.section .rdata,"dr"
.p2align 3
.globl pointer_slot
pointer_slot:
  .quad data_target+8
.globl narrow_slot
narrow_slot:
  .long data_target+8

.data
.p2align 4
.globl data_target
data_target:
  .quad 0x1122334455667788
  .quad 0x99aabbccddeeff00
)");
  ASSERT_FALSE(Object.empty());

  auto ImgOrErr = loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImgOrErr))
      << llvm::toString(ImgOrErr.takeError());
  const BinaryImage &Img = *ImgOrErr;
  ASSERT_EQ(Img.Format, BinaryFormat::COFF);
  ASSERT_EQ(Img.Arch, Arch::AArch64);
  ASSERT_TRUE(Img.IsRelocatable);

  const Symbol *Function = findSymbol(Img, "materialize_data");
  const Symbol *Slot = findSymbol(Img, "pointer_slot");
  const Symbol *NarrowSlot = findSymbol(Img, "narrow_slot");
  const Symbol *Target = findSymbol(Img, "data_target");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(Slot, nullptr);
  ASSERT_NE(NarrowSlot, nullptr);
  ASSERT_NE(Target, nullptr);
  const Section *TargetOwner = Img.getSectionFor(Target->Addr);
  ASSERT_NE(TargetOwner, nullptr);

  const uint8_t *AddBytes = Img.readVA(Function->Addr + 4, sizeof(uint32_t));
  const uint8_t *LoadBytes = Img.readVA(Function->Addr + 12, sizeof(uint32_t));
  const uint8_t *VectorLoadBytes =
      Img.readVA(Function->Addr + 20, sizeof(uint32_t));
  const uint8_t *SlotBytes = Img.readVA(Slot->Addr, sizeof(uint64_t));
  const uint8_t *NarrowSlotBytes =
      Img.readVA(NarrowSlot->Addr, sizeof(uint32_t));
  ASSERT_NE(AddBytes, nullptr);
  ASSERT_NE(LoadBytes, nullptr);
  ASSERT_NE(VectorLoadBytes, nullptr);
  ASSERT_NE(SlotBytes, nullptr);
  ASSERT_NE(NarrowSlotBytes, nullptr);
  const uint64_t ExpectedTarget = Target->Addr + 8;
  const uint32_t AddInsn = readLE<uint32_t>(AddBytes);
  const uint32_t LoadInsn = readLE<uint32_t>(LoadBytes);
  const uint32_t VectorLoadInsn = readLE<uint32_t>(VectorLoadBytes);
  EXPECT_EQ((AddInsn >> 10) & 0xfffu, ExpectedTarget & 0xfffu);
  EXPECT_EQ((LoadInsn >> 10) & 0xfffu, (ExpectedTarget & 0xfffu) >> 3);
  EXPECT_EQ((VectorLoadInsn >> 10) & 0xfffu,
            ((Target->Addr + 16) & 0xfffu) >> 4);
  EXPECT_EQ(readLE<uint64_t>(SlotBytes), ExpectedTarget);
  EXPECT_EQ(readLE<uint32_t>(NarrowSlotBytes),
            static_cast<uint32_t>(ExpectedTarget));

  EXPECT_EQ(Img.DataPtrRelocSlots.count(Slot->Addr), 1u);
  auto OwnerIt = Img.DataPtrRelocTargetOwners.find(Slot->Addr);
  ASSERT_NE(OwnerIt, Img.DataPtrRelocTargetOwners.end());
  EXPECT_EQ(OwnerIt->second, TargetOwner->VA);
}

TEST_F(COFFRelocatableAbsoluteRelocation,
       ARM32AppliesAbsoluteAddendsAndRecordsPointerSlots) {
  const fs::path Object =
      compileCOFF("coff_arm32_address_addends", "armv7-pc-windows-msvc",
                  R"(
.syntax unified
.thumb
.text
.globl materialize_data
.thumb_func
materialize_data:
  movw r0, :lower16:data_target+4
  movt r0, :upper16:data_target+4
  bx lr

.globl materialize_negative
.thumb_func
materialize_negative:
  movw r2, :lower16:data_target-4
  movt r2, :upper16:data_target-4
  bx lr

.section .rdata,"dr"
.p2align 2
.globl pointer_slot
pointer_slot:
  .long data_target+4

.data
.p2align 2
.globl data_target
data_target:
  .long 0x11223344
  .long 0x55667788
)");
  ASSERT_FALSE(Object.empty());

  auto ImgOrErr = loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImgOrErr))
      << llvm::toString(ImgOrErr.takeError());
  const BinaryImage &Img = *ImgOrErr;
  ASSERT_EQ(Img.Format, BinaryFormat::COFF);
  ASSERT_EQ(Img.Arch, Arch::ARM);
  ASSERT_TRUE(Img.IsRelocatable);

  const Symbol *Function = findSymbol(Img, "materialize_data");
  const Symbol *NegativeFunction = findSymbol(Img, "materialize_negative");
  const Symbol *Slot = findSymbol(Img, "pointer_slot");
  const Symbol *Target = findSymbol(Img, "data_target");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(NegativeFunction, nullptr);
  ASSERT_NE(Slot, nullptr);
  ASSERT_NE(Target, nullptr);
  const Section *TargetOwner = Img.getSectionFor(Target->Addr);
  ASSERT_NE(TargetOwner, nullptr);

  const uint8_t *SlotBytes = Img.readVA(Slot->Addr, sizeof(uint32_t));
  ASSERT_NE(SlotBytes, nullptr);
  EXPECT_EQ(readLE<uint32_t>(SlotBytes),
            static_cast<uint32_t>(Target->Addr + 4));
  EXPECT_EQ(Img.DataPtrRelocSlots.count(Slot->Addr), 1u);
  auto OwnerIt = Img.DataPtrRelocTargetOwners.find(Slot->Addr);
  ASSERT_NE(OwnerIt, Img.DataPtrRelocTargetOwners.end());
  EXPECT_EQ(OwnerIt->second, TargetOwner->VA);

  const uint8_t *MovBytes = Img.readVA(Function->Addr, 8);
  ASSERT_NE(MovBytes, nullptr);
  auto DecodeThumbImm16 = [](const uint8_t *Bytes) {
    const uint16_t Hi = readLE<uint16_t>(Bytes);
    const uint16_t Lo = readLE<uint16_t>(Bytes + 2);
    return static_cast<uint32_t>(((Hi & 0x000fu) << 12) |
                                 ((Hi & 0x0400u) << 1) | ((Lo & 0x7000u) >> 4) |
                                 (Lo & 0x00ffu));
  };
  const uint32_t Low = DecodeThumbImm16(MovBytes);
  const uint32_t High = DecodeThumbImm16(MovBytes + 4);
  EXPECT_EQ(Low | (High << 16), static_cast<uint32_t>(Target->Addr + 4));

  const uint8_t *NegativeBytes = Img.readVA(NegativeFunction->Addr, 8);
  ASSERT_NE(NegativeBytes, nullptr);
  const uint32_t NegativeAddress = DecodeThumbImm16(NegativeBytes) |
                                   (DecodeThumbImm16(NegativeBytes + 4) << 16);
  EXPECT_EQ(NegativeAddress, static_cast<uint32_t>(Target->Addr - 4));
  // What stands in front of the section is no address of the section.
  EXPECT_EQ(highHalves(Img, *TargetOwner),
            (std::map<va_t, va_t>{{Function->Addr + 4, Target->Addr + 4}}));
}

TEST_F(COFFRelocatableAbsoluteRelocation,
       ELFARM32AppliesMOVWMovTAddressRelocations) {
  const fs::path Object =
      compileCOFF("elf_arm32_mov_pair", "armv7-none-linux-gnueabihf", R"(
.syntax unified
.arm
.text
.globl materialize_data
.type materialize_data,%function
materialize_data:
  movw r0, #:lower16:data_target+4
  movt r0, #:upper16:data_target+4
  bx lr

.globl materialize_negative
.type materialize_negative,%function
materialize_negative:
  movw r2, #:lower16:data_target-4
  movt r2, #:upper16:data_target-4
  bx lr

.thumb
.globl materialize_thumb
.thumb_func
.type materialize_thumb,%function
materialize_thumb:
  movw r1, #:lower16:data_target+4
  movt r1, #:upper16:data_target+4
  bx lr


.globl materialize_thumb_negative
.thumb_func
.type materialize_thumb_negative,%function
materialize_thumb_negative:
  movw r3, #:lower16:data_target-4
  movt r3, #:upper16:data_target-4
  bx lr

.section .rodata,"a",%progbits
.p2align 2
.globl pointer_slot
pointer_slot:
  .word data_target+4

.data
.p2align 2
.globl data_target
data_target:
  .word 0x11223344
  .word 0x55667788
)");
  ASSERT_FALSE(Object.empty());

  auto ImgOrErr = loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImgOrErr))
      << llvm::toString(ImgOrErr.takeError());
  const BinaryImage &Img = *ImgOrErr;
  ASSERT_EQ(Img.Format, BinaryFormat::ELF);
  ASSERT_EQ(Img.Arch, Arch::ARM);
  ASSERT_TRUE(Img.IsRelocatable);

  const Symbol *Function = findSymbol(Img, "materialize_data");
  const Symbol *NegativeFunction = findSymbol(Img, "materialize_negative");
  const Symbol *ThumbFunction = findSymbol(Img, "materialize_thumb");
  const Symbol *ThumbNegativeFunction =
      findSymbol(Img, "materialize_thumb_negative");
  const Symbol *Slot = findSymbol(Img, "pointer_slot");
  const Symbol *Target = findSymbol(Img, "data_target");
  ASSERT_NE(Function, nullptr);
  ASSERT_NE(NegativeFunction, nullptr);
  ASSERT_NE(ThumbFunction, nullptr);
  ASSERT_NE(ThumbNegativeFunction, nullptr);
  ASSERT_NE(Slot, nullptr);
  ASSERT_NE(Target, nullptr);

  const uint8_t *MovBytes = Img.readVA(Function->Addr, 8);
  const uint8_t *SlotBytes = Img.readVA(Slot->Addr, sizeof(uint32_t));
  ASSERT_NE(MovBytes, nullptr);
  ASSERT_NE(SlotBytes, nullptr);
  auto DecodeARMImm16 = [](const uint8_t *Bytes) {
    const uint32_t Insn = readLE<uint32_t>(Bytes);
    return ((Insn >> 4) & 0xf000u) | (Insn & 0x0fffu);
  };
  const uint32_t Address =
      DecodeARMImm16(MovBytes) | (DecodeARMImm16(MovBytes + 4) << 16);
  EXPECT_EQ(Address, static_cast<uint32_t>(Target->Addr + 4));
  const uint8_t *NegativeBytes = Img.readVA(NegativeFunction->Addr, 8);
  ASSERT_NE(NegativeBytes, nullptr);
  const uint32_t NegativeAddress =
      DecodeARMImm16(NegativeBytes) | (DecodeARMImm16(NegativeBytes + 4) << 16);
  EXPECT_EQ(NegativeAddress, static_cast<uint32_t>(Target->Addr - 4));

  const uint8_t *ThumbBytes = Img.readVA(ThumbFunction->Addr, 8);
  ASSERT_NE(ThumbBytes, nullptr);
  auto DecodeThumbImm16 = [](const uint8_t *Bytes) {
    const uint16_t Hi = readLE<uint16_t>(Bytes);
    const uint16_t Lo = readLE<uint16_t>(Bytes + 2);
    return static_cast<uint32_t>(((Hi & 0x000fu) << 12) |
                                 ((Hi & 0x0400u) << 1) | ((Lo & 0x7000u) >> 4) |
                                 (Lo & 0x00ffu));
  };
  const uint32_t ThumbAddress =
      DecodeThumbImm16(ThumbBytes) | (DecodeThumbImm16(ThumbBytes + 4) << 16);
  EXPECT_EQ(ThumbAddress, static_cast<uint32_t>(Target->Addr + 4));
  const uint8_t *ThumbNegativeBytes =
      Img.readVA(ThumbNegativeFunction->Addr, 8);
  ASSERT_NE(ThumbNegativeBytes, nullptr);
  const uint32_t ThumbNegativeAddress =
      DecodeThumbImm16(ThumbNegativeBytes) |
      (DecodeThumbImm16(ThumbNegativeBytes + 4) << 16);
  EXPECT_EQ(ThumbNegativeAddress, static_cast<uint32_t>(Target->Addr - 4));
  EXPECT_EQ(readLE<uint32_t>(SlotBytes),
            static_cast<uint32_t>(Target->Addr + 4));
  EXPECT_EQ(Img.DataPtrRelocSlots.count(Slot->Addr), 1u);
  // What stands in front of the section is no address of the section.
  const Section *TargetOwner = Img.getSectionFor(Target->Addr);
  ASSERT_NE(TargetOwner, nullptr);
  EXPECT_EQ(
      highHalves(Img, *TargetOwner),
      (std::map<va_t, va_t>{{Function->Addr + 4, Target->Addr + 4},
                            {ThumbFunction->Addr + 4, Target->Addr + 4}}));
}

TEST_F(COFFRelocatableAbsoluteRelocation,
       MachOARM32AppliesBranchAndHalfPairRelocations) {
  const fs::path Object =
      compileCOFF("macho_arm32_branch_half", "armv7-apple-darwin", R"(
.syntax unified
.arm
.section __TEXT,__text,regular,pure_instructions
.globl _caller
_caller:
  nop
  bl _callee
  bl _thumb_callee
  movw r0, :lower16:_data_target+4
  movt r0, :upper16:_data_target+4
  bx lr

.section __TEXT,__callee,regular,pure_instructions
.globl _callee
_callee:
  bx lr

.section __TEXT,__thumb_callee,regular,pure_instructions
.thumb
.globl _unmarked_alias
_unmarked_alias:
.thumb_func _thumb_callee
.globl _thumb_callee
_thumb_callee:
  bx lr

.section __DATA,__const
.p2align 2
.globl _pointer_slot
_pointer_slot:
  .long _data_target+4

.section __DATA,__data
.p2align 2
.globl _data_target
_data_target:
  .long 0x11223344
  .long 0x55667788
)");
  ASSERT_FALSE(Object.empty());

  auto ImgOrErr = loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImgOrErr))
      << llvm::toString(ImgOrErr.takeError());
  const BinaryImage &Img = *ImgOrErr;
  ASSERT_EQ(Img.Format, BinaryFormat::MachO);
  ASSERT_EQ(Img.Arch, Arch::ARM);
  ASSERT_TRUE(Img.IsRelocatable);

  const Symbol *Caller = findSymbol(Img, "_caller");
  const Symbol *Callee = findSymbol(Img, "_callee");
  const Symbol *ThumbCallee = findSymbol(Img, "_thumb_callee");
  const Symbol *Slot = findSymbol(Img, "_pointer_slot");
  const Symbol *Target = findSymbol(Img, "_data_target");
  ASSERT_NE(Caller, nullptr);
  ASSERT_NE(Callee, nullptr);
  ASSERT_NE(ThumbCallee, nullptr);
  ASSERT_NE(Slot, nullptr);
  ASSERT_NE(Target, nullptr);

  const uint8_t *Instructions = Img.readVA(Caller->Addr, 20);
  const uint8_t *SlotBytes = Img.readVA(Slot->Addr, sizeof(uint32_t));
  ASSERT_NE(Instructions, nullptr);
  ASSERT_NE(SlotBytes, nullptr);
  for (size_t Offset : {4u, 8u, 12u, 16u})
    EXPECT_EQ(Img.ARMCodeModeEntries.at(Caller->Addr + Offset),
              InstructionMode::ARM);
  const uint32_t Branch = readLE<uint32_t>(Instructions + 4);
  int32_t BranchWords = static_cast<int32_t>(Branch & 0x00ffffffu);
  if ((BranchWords & 0x00800000) != 0)
    BranchWords |= ~0x00ffffff;
  EXPECT_EQ(static_cast<uint64_t>(static_cast<int64_t>(Caller->Addr) + 12 +
                                  static_cast<int64_t>(BranchWords) * 4),
            Callee->Addr);

  const uint32_t ThumbBranch = readLE<uint32_t>(Instructions + 8);
  EXPECT_EQ(ThumbBranch & 0xfe000000u, 0xfa000000u);
  uint32_t ThumbDisplacement =
      ((ThumbBranch & 0x00ffffffu) << 2) | ((ThumbBranch >> 23) & 0x2u);
  if ((ThumbDisplacement & 0x02000000u) != 0)
    ThumbDisplacement |= 0xfc000000u;
  EXPECT_EQ(static_cast<uint64_t>(static_cast<int64_t>(Caller->Addr) + 16 +
                                  static_cast<int32_t>(ThumbDisplacement)),
            ThumbCallee->Addr);

  auto DecodeARMImm16 = [](const uint8_t *Bytes) {
    const uint32_t Insn = readLE<uint32_t>(Bytes);
    return ((Insn >> 4) & 0xf000u) | (Insn & 0x0fffu);
  };
  const uint32_t Materialized = DecodeARMImm16(Instructions + 12) |
                                (DecodeARMImm16(Instructions + 16) << 16);
  EXPECT_EQ(Materialized, static_cast<uint32_t>(Target->Addr + 4));
  EXPECT_EQ(readLE<uint32_t>(SlotBytes),
            static_cast<uint32_t>(Target->Addr + 4));
  EXPECT_EQ(Img.DataPtrRelocSlots.count(Slot->Addr), 1u);
  EXPECT_EQ(Img.WritableRelocDataAddrs.count(Target->Addr + 4), 1u);
  const Section *TargetOwner = Img.getSectionFor(Target->Addr);
  ASSERT_NE(TargetOwner, nullptr);
  EXPECT_EQ(highHalves(Img, *TargetOwner),
            (std::map<va_t, va_t>{{Caller->Addr + 16, Target->Addr + 4}}));
}

TEST_F(COFFRelocatableAbsoluteRelocation,
       MachOARM32PreservesThumbFunctionAtObjectAddressZero) {
  const fs::path Object =
      compileCOFF("macho_thumb_at_zero", "armv7-apple-darwin", R"(
.syntax unified
.section __TEXT,__text,regular,pure_instructions
.thumb
.thumb_func _first
.globl _first
_first:
  adds r0, r0, r1
  bx lr
)");
  ASSERT_FALSE(Object.empty());

  auto ImgOrErr = loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImgOrErr))
      << llvm::toString(ImgOrErr.takeError());
  const BinaryImage &Img = *ImgOrErr;
  const Symbol *First = findSymbol(Img, "_first");
  ASSERT_NE(First, nullptr);
  ASSERT_EQ(First->Addr, 0u);
  EXPECT_EQ(Img.ARMCodeModeEntries.at(0), InstructionMode::Thumb);
  EXPECT_EQ(Img.instructionModeAt(0), InstructionMode::Thumb);
  EXPECT_EQ(Img.instructionModeAt(2), InstructionMode::Thumb);
}

TEST_F(COFFRelocatableAbsoluteRelocation,
       MachOARM32AcceptsExplicitUnmarkedMixedEntriesAtZero) {
  const fs::path Object =
      compileCOFF("macho_unmarked_thumb_entry", "armv7-apple-darwin", R"(
.syntax unified
.thumb
.section __TEXT,__text,regular,pure_instructions
.globl _unmarked_entry
_unmarked_entry:
  eor.w r2, r0, r1
  and.w r0, r0, r1
  add.w r0, r2, r0, lsl #1
  bx lr

.p2align 2
.arm
.globl _unmarked_arm_entry
_unmarked_arm_entry:
  eor r2, r0, r1
  and r0, r0, r1
  add r0, r2, r0, lsl #1
  bx lr
)");
  ASSERT_FALSE(Object.empty());

  BinaryLoadOptions Options;
  Options.ARMFunctionModes.emplace(0, InstructionMode::Thumb);
  Options.ARMFunctionModes.emplace(16, InstructionMode::ARM);
  auto ImgOrErr = loadBinary(Object, Options);
  ASSERT_TRUE(static_cast<bool>(ImgOrErr))
      << llvm::toString(ImgOrErr.takeError());
  const BinaryImage &Img = *ImgOrErr;
  EXPECT_EQ(Img.ARMCodeModeEntries.at(0), InstructionMode::Thumb);
  EXPECT_EQ(Img.instructionModeAt(0), InstructionMode::Thumb);
  EXPECT_EQ(Img.instructionModeAt(2), InstructionMode::Thumb);
  EXPECT_EQ(Img.instructionModeAt(4), InstructionMode::Thumb);
  EXPECT_EQ(Img.ARMCodeModeEntries.at(16), InstructionMode::ARM);
  EXPECT_EQ(Img.instructionModeAt(16), InstructionMode::ARM);
  EXPECT_TRUE(Img.ARMReachabilityConstrained);

  Options.ARMFunctionModes.clear();
  Options.ARMFunctionModes.emplace(2, InstructionMode::ARM);
  auto Misaligned = loadBinary(Object, Options);
  ASSERT_FALSE(static_cast<bool>(Misaligned));
  EXPECT_NE(llvm::toString(Misaligned.takeError()).find("misaligned"),
            std::string::npos);
  Options.ARMFunctionModes.clear();
  Options.ARMFunctionModes.emplace(0x100000000ULL, InstructionMode::Thumb);
  auto Outside = loadBinary(Object, Options);
  ASSERT_FALSE(static_cast<bool>(Outside));
  EXPECT_NE(llvm::toString(Outside.takeError()).find("outside"),
            std::string::npos);
}

TEST_F(COFFRelocatableAbsoluteRelocation,
       MachOARM32RejectsHintContradictingThumbSymbol) {
  const fs::path Object =
      compileCOFF("macho_marked_thumb_entry", "armv7-apple-darwin", R"(
.syntax unified
.thumb
.section __TEXT,__text,regular,pure_instructions
.thumb_func _marked_entry
.globl _marked_entry
_marked_entry:
  bx lr
)");
  ASSERT_FALSE(Object.empty());
  BinaryLoadOptions Options;
  Options.ARMFunctionModes.emplace(0, InstructionMode::ARM);
  auto ImgOrErr = loadBinary(Object, Options);
  ASSERT_FALSE(static_cast<bool>(ImgOrErr));
  EXPECT_NE(llvm::toString(ImgOrErr.takeError()).find("conflicts"),
            std::string::npos);
}

TEST_F(COFFRelocatableAbsoluteRelocation,
       MachOARM32TracksReachableMixedFunctionModes) {
  const fs::path Object = tmpFile("macho_mixed_mode.o");
  const RunResult Compiled = exec(
      NEVERD_TEST_CLANG,
      {"-target", "armv7-apple-darwin", "-O0", "-ffreestanding", "-nostdinc",
       "-fno-stack-protector", "-fno-inline", "-c",
       (fs::path(TEST_SOURCE_DIR) / "core/test_mba_macho_mixed.c").string(),
       "-o", Object.string()});
  ASSERT_TRUE(Compiled.ok()) << Compiled.err;

  auto ImgOrErr = loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImgOrErr))
      << llvm::toString(ImgOrErr.takeError());
  const BinaryImage &Img = *ImgOrErr;
  EXPECT_EQ(Img.Mode, InstructionMode::MixedARMThumb);
  for (const auto &[Name, Mode] :
       {std::pair{"_arm_mba", InstructionMode::ARM},
        std::pair{"_thumb_mba", InstructionMode::Thumb},
        std::pair{"_thumb_calls_arm", InstructionMode::Thumb},
        std::pair{"_arm_calls_thumb", InstructionMode::ARM},
        std::pair{"_thumb_calls_arm_calls_thumb", InstructionMode::Thumb}}) {
    const Symbol *Function = findSymbol(Img, Name);
    ASSERT_NE(Function, nullptr) << Name;
    EXPECT_EQ(Img.instructionModeAt(Function->Addr), Mode) << Name;
  }
}

TEST_F(COFFRelocatableAbsoluteRelocation,
       MachOARM32RelocationsProveUncalledFunctionModes) {
  const fs::path Object = tmpFile("macho_relocation_mode.o");
  const RunResult Compiled =
      exec(NEVERD_TEST_CLANG,
           {"-target", "armv7-apple-darwin", "-c",
            (fs::path(TEST_SOURCE_DIR) / "core/test_mba_macho_reloc_mode.s")
                .string(),
            "-o", Object.string()});
  ASSERT_TRUE(Compiled.ok()) << Compiled.err;

  auto BufferOrErr = llvm::MemoryBuffer::getFile(Object.string());
  ASSERT_TRUE(static_cast<bool>(BufferOrErr));
  const llvm::StringRef Bytes = (*BufferOrErr)->getBuffer();
  auto ModeInfo = macho_arm32::parseModeInfo(llvm::ArrayRef<uint8_t>(
      reinterpret_cast<const uint8_t *>(Bytes.data()), Bytes.size()));
  ASSERT_TRUE(static_cast<bool>(ModeInfo))
      << llvm::toString(ModeInfo.takeError());
  EXPECT_TRUE(ModeInfo->CodeSymbolModes.empty());

  auto ImgOrErr = loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImgOrErr))
      << llvm::toString(ImgOrErr.takeError());
  const BinaryImage &Img = *ImgOrErr;
  const Symbol *ARMFunction = findSymbol(Img, "_arm_reloc_mba");
  const Symbol *ThumbFunction = findSymbol(Img, "_thumb_reloc_mba");
  ASSERT_NE(ARMFunction, nullptr);
  ASSERT_NE(ThumbFunction, nullptr);
  ASSERT_EQ(ARMFunction->Addr, 0u);
  EXPECT_EQ(Img.ARMCodeModeEntries.at(ARMFunction->Addr), InstructionMode::ARM);
  EXPECT_EQ(Img.ARMCodeModeEntries.at(ThumbFunction->Addr),
            InstructionMode::Thumb);
  EXPECT_EQ(Img.Mode, InstructionMode::MixedARMThumb);
  EXPECT_EQ(Img.instructionModeAt(ARMFunction->Addr + 4), InstructionMode::ARM);
  EXPECT_EQ(Img.instructionModeAt(ThumbFunction->Addr), InstructionMode::Thumb);
}

TEST_F(COFFRelocatableAbsoluteRelocation,
       MachOARM32ThumbOnlySubtypesProveUnmarkedFunctions) {
  struct Case {
    const char *Triple;
    const char *Fixture;
    uint32_t Subtype;
  };
  for (const Case &Current : {
           Case{"armv6m-apple-darwin", "test_mba_macho_thumb_only_v6m.s",
                llvm::MachO::CPU_SUBTYPE_ARM_V6M},
           Case{"armv7m-apple-darwin", "test_mba_macho_thumb_only_v7m.s",
                llvm::MachO::CPU_SUBTYPE_ARM_V7M},
           Case{"armv7em-apple-darwin", "test_mba_macho_thumb_only_v7m.s",
                llvm::MachO::CPU_SUBTYPE_ARM_V7EM},
           Case{"armv8m.base-apple-darwin", "test_mba_macho_thumb_only_v6m.s",
                llvm::MachO::CPU_SUBTYPE_ARM_V8M_BASE},
           Case{"armv8m.main-apple-darwin", "test_mba_macho_thumb_only_v7m.s",
                llvm::MachO::CPU_SUBTYPE_ARM_V8M_MAIN},
           Case{"armv8.1m.main-apple-darwin", "test_mba_macho_thumb_only_v7m.s",
                llvm::MachO::CPU_SUBTYPE_ARM_V8_1M_MAIN},
       }) {
    SCOPED_TRACE(Current.Triple);
    const fs::path Object = tmpFile("macho_thumb_only.o");
    const RunResult Compiled = exec(
        NEVERD_TEST_CLANG,
        {"-target", neverd::test::thumbFixtureAssemblerTriple(Current.Fixture),
         "-c", (fs::path(TEST_SOURCE_DIR) / "core" / Current.Fixture).string(),
         "-o", Object.string()});
    ASSERT_TRUE(Compiled.ok()) << Compiled.err;
    ASSERT_TRUE(neverd::test::setThumbFixtureSubtype(Object, Current.Triple));

    auto BufferOrErr = llvm::MemoryBuffer::getFile(Object.string());
    ASSERT_TRUE(static_cast<bool>(BufferOrErr));
    const llvm::StringRef Bytes = (*BufferOrErr)->getBuffer();
    auto ModeInfo = macho_arm32::parseModeInfo(llvm::ArrayRef<uint8_t>(
        reinterpret_cast<const uint8_t *>(Bytes.data()), Bytes.size()));
    ASSERT_TRUE(static_cast<bool>(ModeInfo))
        << llvm::toString(ModeInfo.takeError());
    EXPECT_EQ(ModeInfo->CPUSubtype, Current.Subtype);
    EXPECT_TRUE(ModeInfo->CodeSymbolModes.empty());
    EXPECT_EQ(ModeInfo->RequiredMode, InstructionMode::Thumb);
    EXPECT_EQ(ModeInfo->UniformMode, InstructionMode::Thumb);

    auto ImgOrErr = loadBinary(Object);
    ASSERT_TRUE(static_cast<bool>(ImgOrErr))
        << llvm::toString(ImgOrErr.takeError());
    const BinaryImage &Img = *ImgOrErr;
    const Symbol *Function = findSymbol(Img, "_unmarked_mba");
    ASSERT_NE(Function, nullptr);
    EXPECT_EQ(Img.Mode, InstructionMode::Thumb);
    EXPECT_EQ(Img.ARMRequiredMode, InstructionMode::Thumb);
    EXPECT_EQ(Img.instructionModeAt(Function->Addr), InstructionMode::Thumb);
    EXPECT_EQ(Img.instructionModeAt(Function->Addr + 2),
              InstructionMode::Thumb);
    EXPECT_EQ(Img.instructionModeAt(Function->Addr, InstructionMode::ARM),
              std::nullopt);
  }
}

TEST_F(COFFRelocatableAbsoluteRelocation,
       MachOARM32ThumbOnlySubtypeSurvivesMissingSymbolTable) {
  std::string Bytes(sizeof(llvm::MachO::mach_header), '\0');
  auto Put32 = [&](size_t Offset, uint32_t Value) {
    writeLE<uint32_t>(reinterpret_cast<uint8_t *>(Bytes.data()) + Offset,
                      Value);
  };
  Put32(offsetof(llvm::MachO::mach_header, magic), llvm::MachO::MH_MAGIC);
  Put32(offsetof(llvm::MachO::mach_header, cputype), llvm::MachO::CPU_TYPE_ARM);
  Put32(offsetof(llvm::MachO::mach_header, cpusubtype),
        llvm::MachO::CPU_SUBTYPE_ARM_V7M);
  Put32(offsetof(llvm::MachO::mach_header, filetype), llvm::MachO::MH_OBJECT);

  auto ModeInfo = macho_arm32::parseModeInfo(llvm::ArrayRef<uint8_t>(
      reinterpret_cast<const uint8_t *>(Bytes.data()), Bytes.size()));
  ASSERT_TRUE(static_cast<bool>(ModeInfo))
      << llvm::toString(ModeInfo.takeError());
  EXPECT_TRUE(ModeInfo->CodeSymbolModes.empty());
  EXPECT_EQ(ModeInfo->RequiredMode, InstructionMode::Thumb);
  EXPECT_EQ(ModeInfo->UniformMode, InstructionMode::Thumb);
}

TEST_F(COFFRelocatableAbsoluteRelocation,
       MachOARM32ThumbOnlySubtypeRejectsARMRelocation) {
  const fs::path Object =
      compileCOFF("macho_thumb_only_arm_relocation", "armv7-apple-darwin",
                  R"(
.syntax unified
.section __TEXT,__text,regular,pure_instructions
.arm
.globl _only
_only:
  movw r3, :lower16:_target
  bx lr

.section __DATA,__data
.p2align 2
_target:
  .long 0
)");
  ASSERT_FALSE(Object.empty());
  std::ifstream Input(Object, std::ios::binary);
  std::string Bytes(std::istreambuf_iterator<char>{Input}, {});
  ASSERT_GE(Bytes.size(), sizeof(llvm::MachO::mach_header));
  writeLE<uint32_t>(reinterpret_cast<uint8_t *>(Bytes.data()) +
                        offsetof(llvm::MachO::mach_header, cpusubtype),
                    llvm::MachO::CPU_SUBTYPE_ARM_V7M);
  std::ofstream(Object, std::ios::binary | std::ios::trunc)
      .write(Bytes.data(), static_cast<std::streamsize>(Bytes.size()));

  auto ImgOrErr = loadBinary(Object);
  ASSERT_FALSE(static_cast<bool>(ImgOrErr));
  EXPECT_NE(llvm::toString(ImgOrErr.takeError())
                .find("ARM instruction relocation conflicts with Thumb-only "
                      "CPU subtype"),
            std::string::npos);
}

TEST_F(COFFRelocatableAbsoluteRelocation,
       MachOARM32MalformedSubtypeFailsLoading) {
  const fs::path Object = tmpFile("macho_bad_arm_subtype.o");
  const RunResult Compiled =
      exec(NEVERD_TEST_CLANG,
           {"-target", "armv7m-apple-darwin", "-c",
            (fs::path(TEST_SOURCE_DIR) / "core/test_mba_macho_thumb_only_v7m.s")
                .string(),
            "-o", Object.string()});
  ASSERT_TRUE(Compiled.ok()) << Compiled.err;
  std::ifstream Input(Object, std::ios::binary);
  std::string Bytes(std::istreambuf_iterator<char>{Input}, {});
  ASSERT_GE(Bytes.size(), sizeof(llvm::MachO::mach_header));
  writeLE<uint32_t>(reinterpret_cast<uint8_t *>(Bytes.data()) +
                        offsetof(llvm::MachO::mach_header, cpusubtype),
                    llvm::MachO::CPU_SUBTYPE_ARM_V7M |
                        static_cast<uint32_t>(llvm::MachO::CPU_SUBTYPE_MASK));
  std::ofstream(Object, std::ios::binary | std::ios::trunc)
      .write(Bytes.data(), static_cast<std::streamsize>(Bytes.size()));

  auto ImgOrErr = loadBinary(Object);
  ASSERT_FALSE(static_cast<bool>(ImgOrErr));
  EXPECT_NE(llvm::toString(ImgOrErr.takeError())
                .find("unsupported CPU subtype capability bits"),
            std::string::npos);
}

TEST_F(COFFRelocatableAbsoluteRelocation,
       MachOARM32ARMRelocationRetainsUniformMode) {
  const fs::path Object =
      compileCOFF("macho_arm_relocation_mode", "armv7-apple-darwin", R"(
.syntax unified
.section __TEXT,__text,regular,pure_instructions
.arm
.globl _only
_only:
  movw r3, :lower16:_target
  add r0, r0, r1
  bx lr

.section __DATA,__data
.p2align 2
_target:
  .long 0
)");
  ASSERT_FALSE(Object.empty());

  auto ImgOrErr = loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImgOrErr))
      << llvm::toString(ImgOrErr.takeError());
  const BinaryImage &Img = *ImgOrErr;
  const Symbol *Function = findSymbol(Img, "_only");
  ASSERT_NE(Function, nullptr);
  ASSERT_EQ(Function->Addr, 0u);
  EXPECT_EQ(Img.ARMCodeModeEntries.at(Function->Addr), InstructionMode::ARM);
  EXPECT_EQ(Img.Mode, InstructionMode::ARM);
  EXPECT_EQ(Img.instructionModeAt(Function->Addr + 4), InstructionMode::ARM);
}

TEST_F(COFFRelocatableAbsoluteRelocation,
       MachOARM32ThumbRelocationRetainsUniformMode) {
  const fs::path Object =
      compileCOFF("macho_thumb_relocation_mode", "armv7-apple-darwin", R"(
.syntax unified
.section __TEXT,__text,regular,pure_instructions
.thumb
.globl _only
_only:
  movw r3, :lower16:_target
  adds r0, r0, r1
  bx lr

.section __DATA,__data
.p2align 2
_target:
  .long 0
)");
  ASSERT_FALSE(Object.empty());

  auto ImgOrErr = loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImgOrErr))
      << llvm::toString(ImgOrErr.takeError());
  const BinaryImage &Img = *ImgOrErr;
  const Symbol *Function = findSymbol(Img, "_only");
  ASSERT_NE(Function, nullptr);
  ASSERT_EQ(Function->Addr, 0u);
  EXPECT_EQ(Img.ARMCodeModeEntries.at(Function->Addr), InstructionMode::Thumb);
  EXPECT_EQ(Img.Mode, InstructionMode::Thumb);
  EXPECT_EQ(Img.instructionModeAt(Function->Addr + 4), InstructionMode::Thumb);
}

TEST_F(COFFRelocatableAbsoluteRelocation,
       MachOARM32RejectsRelocationConflictingWithThumbSymbol) {
  const fs::path Object =
      compileCOFF("macho_conflicting_mode", "armv7-apple-darwin", R"(
.syntax unified
.section __TEXT,__text,regular,pure_instructions
.arm
.globl _mislabelled
.thumb_func _mislabelled
_mislabelled:
  movw r0, :lower16:_target
  bx lr

.section __DATA,__data
.p2align 2
_target:
  .long 0
)");
  ASSERT_FALSE(Object.empty());

  auto ImgOrErr = loadBinary(Object);
  ASSERT_FALSE(static_cast<bool>(ImgOrErr));
  EXPECT_NE(llvm::toString(ImgOrErr.takeError())
                .find("conflicting ARM/Thumb instruction mode"),
            std::string::npos);
}

TEST_F(COFFRelocatableAbsoluteRelocation,
       MachOARM32AppliesThumbBranchRelocations) {
  const fs::path Object =
      compileCOFF("macho_thumb32_branches", "armv7-apple-darwin", R"(
.syntax unified
.section __TEXT,__text,regular,pure_instructions
.thumb
.thumb_func _thumb_caller
.globl _thumb_caller
_thumb_caller:
  nop
  bl _thumb_callee
  b.w _thumb_callee
  bl _arm_callee
  blx _arm_callee
  bx lr

.section __TEXT,__thumb_callee,regular,pure_instructions
.thumb
.thumb_func _thumb_callee
.globl _thumb_callee
_thumb_callee:
  bx lr

.section __TEXT,__arm_callee,regular,pure_instructions
.arm
.globl _arm_callee
_arm_callee:
  bx lr

.section __TEXT,__thumb_back,regular,pure_instructions
.thumb
.thumb_func _thumb_back_caller
.globl _thumb_back_caller
_thumb_back_caller:
  bl _thumb_caller
  bx lr
)");
  ASSERT_FALSE(Object.empty());

  auto ImgOrErr = loadBinary(Object);
  ASSERT_TRUE(static_cast<bool>(ImgOrErr))
      << llvm::toString(ImgOrErr.takeError());
  const BinaryImage &Img = *ImgOrErr;
  ASSERT_EQ(Img.Format, BinaryFormat::MachO);
  ASSERT_EQ(Img.Arch, Arch::ARM);
  ASSERT_TRUE(Img.IsRelocatable);

  const Symbol *Caller = findSymbol(Img, "_thumb_caller");
  const Symbol *ThumbCallee = findSymbol(Img, "_thumb_callee");
  const Symbol *ARMCallee = findSymbol(Img, "_arm_callee");
  const Symbol *BackCaller = findSymbol(Img, "_thumb_back_caller");
  ASSERT_NE(Caller, nullptr);
  ASSERT_NE(ThumbCallee, nullptr);
  ASSERT_NE(ARMCallee, nullptr);
  ASSERT_NE(BackCaller, nullptr);
  EXPECT_EQ(Caller->Size, 20u);
  EXPECT_EQ(ThumbCallee->Size, 2u);
  for (size_t Offset : {2u, 6u})
    EXPECT_EQ(Img.ARMCodeModeEntries.at(Caller->Addr + Offset),
              InstructionMode::Thumb);
  EXPECT_EQ(ARMCallee->Size, 4u);
  EXPECT_EQ(BackCaller->Size, 6u);
  const uint8_t *Instructions = Img.readVA(Caller->Addr, 18);
  ASSERT_NE(Instructions, nullptr);

  for (const auto &[Offset, Target] :
       {std::pair<size_t, va_t>{2, ThumbCallee->Addr},
        {6, ThumbCallee->Addr},
        {10, ARMCallee->Addr},
        {14, ARMCallee->Addr}}) {
    size_t Length = 0;
    const auto Branch = decodeDirectBranchTarget(
        Arch::ARM, InstructionMode::Thumb, Instructions + Offset, 4,
        Caller->Addr + Offset, Length);
    ASSERT_TRUE(Branch) << "branch at +" << Offset;
    EXPECT_EQ(*Branch, Target) << "branch at +" << Offset;
    EXPECT_EQ(Length, 4u);
  }
  EXPECT_EQ(readLE<uint16_t>(Instructions + 12) & 0xD000u, 0xC000u)
      << "Thumb BL to a known ARM function must interwork through BLX";

  const uint8_t *BackwardBytes = Img.readVA(BackCaller->Addr, 4);
  ASSERT_NE(BackwardBytes, nullptr);
  size_t BackwardLength = 0;
  const auto Backward =
      decodeDirectBranchTarget(Arch::ARM, InstructionMode::Thumb, BackwardBytes,
                               4, BackCaller->Addr, BackwardLength);
  ASSERT_TRUE(Backward);
  EXPECT_EQ(*Backward, Caller->Addr);
  EXPECT_EQ(BackwardLength, 4u);
}

TEST_F(COFFRelocatableAbsoluteRelocation,
       MachOARM32RejectsMalformedThumbBranchRelocation) {
  const fs::path Object =
      compileCOFF("macho_thumb32_bad_branch", "armv7-apple-darwin", R"(
.syntax unified
.section __TEXT,__text,regular,pure_instructions
.thumb
.thumb_func _caller
.globl _caller
_caller:
  bl _callee
  bx lr

.section __TEXT,__callee,regular,pure_instructions
.thumb
.thumb_func _callee
.globl _callee
_callee:
  bx lr
)");
  ASSERT_FALSE(Object.empty());

  auto Buffer = llvm::MemoryBuffer::getFile(Object.string());
  ASSERT_TRUE(static_cast<bool>(Buffer));
  auto MachO = llvm::object::MachOObjectFile::create(
      (*Buffer)->getMemBufferRef(), true, false);
  ASSERT_TRUE(static_cast<bool>(MachO)) << llvm::toString(MachO.takeError());
  std::string Bytes = (*Buffer)->getBuffer().str();
  std::optional<size_t> TextOffset;
  for (const llvm::object::SectionRef &Sec : (*MachO)->sections()) {
    auto Name = Sec.getName();
    ASSERT_TRUE(static_cast<bool>(Name)) << llvm::toString(Name.takeError());
    if (*Name != "__text")
      continue;
    auto Contents = Sec.getContents();
    ASSERT_TRUE(static_cast<bool>(Contents))
        << llvm::toString(Contents.takeError());
    TextOffset = Contents->data() - (*Buffer)->getBufferStart();
    break;
  }
  ASSERT_TRUE(TextOffset);
  ASSERT_LE(*TextOffset + 4, Bytes.size());
  ASSERT_EQ(static_cast<uint8_t>(Bytes[*TextOffset + 1]), 0xf0u);
  Bytes[*TextOffset] = static_cast<char>(0x00);
  Bytes[*TextOffset + 1] = static_cast<char>(0xbf); // Thumb NOP, not BL.

  const fs::path Malformed = tmpFile("macho_thumb32_bad_branch.obj");
  {
    std::ofstream OS(Malformed, std::ios::binary);
    ASSERT_TRUE(OS);
    OS.write(Bytes.data(), static_cast<std::streamsize>(Bytes.size()));
  }
  auto ImgOrErr = loadBinary(Malformed);
  ASSERT_FALSE(static_cast<bool>(ImgOrErr));
  EXPECT_NE(llvm::toString(ImgOrErr.takeError())
                .find("invalid Thumb BR22 instruction"),
            std::string::npos);
}

TEST_F(COFFRelocatableAbsoluteRelocation,
       MachOARM32RejectsThumbJumpNeedingInterworkingVeneer) {
  const fs::path Object =
      compileCOFF("macho_thumb32_jump_arm", "armv7-apple-darwin", R"(
.syntax unified
.section __TEXT,__text,regular,pure_instructions
.thumb
.thumb_func _caller
.globl _caller
_caller:
  b.w _callee

.section __TEXT,__callee,regular,pure_instructions
.arm
.globl _callee
_callee:
  bx lr
)");
  ASSERT_FALSE(Object.empty());

  auto ImgOrErr = loadBinary(Object);
  ASSERT_FALSE(static_cast<bool>(ImgOrErr));
  EXPECT_NE(llvm::toString(ImgOrErr.takeError())
                .find("unsupported interworking veneer"),
            std::string::npos);
}

} // namespace
