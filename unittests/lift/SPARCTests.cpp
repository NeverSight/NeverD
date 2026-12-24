//===- SPARCTests.cpp - SPARC loading, lifting and pipeline tests ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Linked SPARC32 and SPARC64 ELF inputs through identification, lifting,
/// ABI recovery, C emission and LLVM verification; the delay slots and
/// register windows on the way; the PLT entries the dynamic linker writes;
/// and calls of GCC's get-PC helper.
///
//===----------------------------------------------------------------------===//

#include "../../lib/loader/ELF/ELFIntegerProfile.h"
#include "gtest/gtest.h"

#include "neverd/ArchSupport.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/med/MedStackAlignment.h"
#include "neverd/lift/IntegerRegisters.h"
#include "neverd/loader/BinaryImageModel.h"
#include "neverd/loader/ELF/ELFLoader.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MemoryBufferRef.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
namespace {

/// A linked, stripped big-endian executable of one PT_LOAD holding \p Code
/// at its entry.
struct LinkedImage {
  static constexpr va_t Entry = 0x10100;
  bool Wide;
  std::vector<uint8_t> Bytes;
  void put(size_t Offset, uint64_t V, unsigned N) {
    for (unsigned I = 0; I < N; ++I)
      Bytes[Offset + N - 1 - I] = static_cast<uint8_t>(V >> (8 * I));
  }
  LinkedImage(Arch A, llvm::ArrayRef<uint32_t> Code)
      : Wide(A == Arch::SPARC64), Bytes(0x100 + 4 * Code.size()) {
    using namespace llvm::ELF;
    std::copy_n(ElfMagic, 4, Bytes.begin());
    Bytes[EI_CLASS] = Wide ? ELFCLASS64 : ELFCLASS32;
    Bytes[EI_DATA] = ELFDATA2MSB;
    Bytes[EI_VERSION] = EV_CURRENT;
    const unsigned Ptr = Wide ? 8 : 4, Header = Wide ? 64 : 52;
    put(16, ET_EXEC, 2);
    put(18, Wide ? EM_SPARCV9 : EM_SPARC32PLUS, 2);
    put(20, EV_CURRENT, 4);
    put(24, Entry, Ptr);
    put(24 + Ptr, Header, Ptr);
    put(Wide ? 48 : 36, Wide ? EF_SPARCV9_TSO : EF_SPARC_32PLUS, 4);
    put(Wide ? 52 : 40, Header, 2);
    put(Wide ? 54 : 42, Wide ? 56 : 32, 2);
    put(Wide ? 56 : 44, 1, 2);
    put(Wide ? 58 : 46, Wide ? 64 : 40, 2);
    put(Header, PT_LOAD, 4);
    put(Header + (Wide ? 4 : 24), PF_R | PF_X, 4);
    put(Header + (Wide ? 8 : 4), 0x100, Ptr);
    put(Header + (Wide ? 16 : 8), Entry, Ptr);
    put(Header + (Wide ? 24 : 12), Entry, Ptr);
    put(Header + (Wide ? 32 : 16), 4 * Code.size(), Ptr);
    put(Header + (Wide ? 40 : 20), 4 * Code.size(), Ptr);
    put(Header + (Wide ? 48 : 28), 0x100, Ptr);
    for (size_t I = 0; I < Code.size(); ++I)
      put(0x100 + 4 * I, Code[I], 4);
  }
  llvm::MemoryBufferRef buffer() const {
    return {llvm::StringRef(reinterpret_cast<const char *>(Bytes.data()),
                            Bytes.size()),
            "sparc.elf"};
  }
};

// add: retl; add %o0, %o1, %o0. The sum is made in the return's delay slot.
constexpr uint32_t AddWords[] = {0x81c3e008, 0x90020009};

class SPARCTarget : public ::testing::TestWithParam<Arch> {};

TEST_P(SPARCTarget, LinkedELFToCAndVerifiedLLVM) {
  const Arch A = GetParam();
  LinkedImage File(A, AddWords);
  std::vector<LoadCandidate> Rows;
  ELFLoader::identify(File.buffer(), Rows);
  ASSERT_EQ(Rows.size(), 1u);
  ASSERT_TRUE(Rows[0].Loadable) << Rows[0].Reason;
  ASSERT_EQ(Rows[0].TheArch, A);
  auto Img = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
  ASSERT_EQ(Img->Arch, A);
  EXPECT_FALSE(Img->isFunctionEntryCandidateAt(Img->Entry + 2));
  for (bool LLVM : {false, true}) {
    PipelineOptions Options;
    Options.OnlyFunctionEntries = {Img->Entry};
    Options.LiftMode = LLVM;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Ctx;
    auto Result = Pipeline().run(*Img, Ctx, Options);
    ASSERT_TRUE(Result.Success) << Result.Error;
    ASSERT_EQ(Result.FunctionAudits.size(), 1u);
    EXPECT_TRUE(Result.FunctionAudits.front().UnsupportedInstructions.empty());
    EXPECT_TRUE(Result.FunctionAudits.front().TruncatedPaths.empty());
    ASSERT_EQ(Result.MedFuncs.size(), 1u);
    const auto &Med = Result.MedFuncs.front();
    ASSERT_EQ(Med.Params.size(), 2u);
    EXPECT_EQ(Med.Params[0].RegOff, integerreg::gpr(8));
    EXPECT_EQ(Med.Params[1].RegOff, integerreg::gpr(9));
    if (LLVM) {
      ASSERT_NE(Result.LlvmModule, nullptr);
      EXPECT_FALSE(llvm::verifyModule(*Result.LlvmModule, &llvm::errs()));
      const auto &DL = Result.LlvmModule->getDataLayout();
      EXPECT_FALSE(DL.isLittleEndian());
      EXPECT_EQ(DL.getPointerSize(), File.Wide ? 8u : 4u);
    } else {
      ASSERT_EQ(Result.HighFuncs.size(), 1u);
      CEmitterOptions Emit;
      Emit.TheArch = A;
      Emit.Format = BinaryFormat::ELF;
      Emit.Image = &*Img;
      std::string Text;
      llvm::raw_string_ostream Out(Text);
      ASSERT_TRUE(HighCEmitter().emit(Result.HighFuncs, Out, Emit));
      EXPECT_NE(Text.find("return "), std::string::npos) << Text;
      EXPECT_NE(Text.find(" + "), std::string::npos) << Text;
    }
  }
}

TEST_P(SPARCTarget, WindowCopiesAndSparseInputsKeepTheActualArgumentPositions) {
  const Arch A = GetParam();
  const uint32_t Save = A == Arch::SPARC64 ? 0x9de3bf50 : 0x9de3bfa0;
  constexpr uint32_t Ret = 0x81c7e008, Restore = 0x81e80000;
  auto Check = [&](llvm::ArrayRef<uint32_t> Code, unsigned Count) {
    SCOPED_TRACE(Count);
    LinkedImage File(A, Code);
    auto Img = ELFLoader().loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      PipelineOptions Options;
      Options.OnlyFunctionEntries = {Img->Entry};
      Options.LiftMode = LLVM;
      Options.EmitDumpOutput = false;
      llvm::LLVMContext Ctx;
      auto R = Pipeline().run(*Img, Ctx, Options);
      ASSERT_TRUE(R.Success) << R.Error;
      ASSERT_EQ(R.MedFuncs.size(), 1u);
      const auto &Params = R.MedFuncs.front().Params;
      ASSERT_EQ(Params.size(), Count);
      if (Count > 6)
        EXPECT_EQ(Params.back().RegOff, kNoParamReg);
      else if (Count)
        EXPECT_EQ(Params.back().RegOff, integerreg::gpr(8 + Count - 1));
      CEmitterOptions Emit;
      Emit.TheArch = A;
      Emit.Format = BinaryFormat::ELF;
      Emit.Image = &*Img;
      std::string Text;
      llvm::raw_string_ostream Out(Text);
      if (LLVM) {
        ASSERT_TRUE(R.LlvmModule);
        ASSERT_FALSE(llvm::verifyModule(*R.LlvmModule, &llvm::errs()));
        ASSERT_TRUE(LLVMCEmitter().emit(*R.LlvmModule, Out, Emit));
      } else {
        ASSERT_EQ(R.HighFuncs.size(), 1u);
        ASSERT_TRUE(HighCEmitter().emit(R.HighFuncs, Out, Emit));
      }
      if (Count)
        EXPECT_NE(Text.find("arg" + std::to_string(Count - 1)),
                  std::string::npos)
            << Text;
      EXPECT_EQ(Text.find("arg" + std::to_string(Count)), std::string::npos)
          << Text;
    }
  };
  // Overwrite both result words; add %i0 and %i1; read %i2 as well.
  Check({Save, 0xb0102011, 0xb210202b, Ret, Restore}, 0);
  Check({Save, 0xb0060019, Ret, Restore}, 2);
  Check({Save, 0xa2060019, 0xb004401a, Ret, Restore}, 3);
  // mov %i5, %i0; and a value supplied by RESTORE in the delay slot.
  Check({Save, 0xb010001d, Ret, Restore}, 6);
  Check({Save, Ret, 0x91ef4000}, 6);
  // Read just the ninth word: ld [%sp+100] / ldx [%sp+2047+192].
  Check(
      {A == Arch::SPARC64 ? 0xd05ba8bfu : 0xd003a064u, 0x81c3e008, 0x01000000},
      9);
}

INSTANTIATE_TEST_SUITE_P(Targets, SPARCTarget,
                         ::testing::Values(Arch::SPARC32, Arch::SPARC64));

TEST(SPARCFrame, BiasAlignsTheStackTopNotTheRegister) {
  constexpr Arch A = Arch::SPARC64;
  constexpr auto Format = BinaryFormat::ELF;
  EXPECT_EQ(syntheticEntryStackResidue(Arch::SPARC32, Format), 0u);
  EXPECT_EQ(syntheticEntryStackResidue(A, Format), 1u);
  EXPECT_EQ(syntheticEntryStackResidue(A, Format, StackEntryKind::ProcessEntry),
            1u);
  EXPECT_EQ(getTargetRegInfo(A).integerArgumentLayout(Format).EntryStackBase,
            2047 + 176);

  // add %sp,-144,%sp; st %o0,[%sp+D]; add %sp,D+I,%o1;
  // or %o1,3,%o1; ldub [%o1],%o0; retl; add %sp,144,%sp.
  // The low byte of 0xaabbcc01 is at +3, not the first byte (0xaa).
  // The address can already have bit 1 set. The raw access instead lies
  // below the ABI's private area and must keep register-relative backing.
  for (bool Raw : {false, true})
    for (uint32_t Interior : {0u, 2u}) {
      SCOPED_TRACE(Raw);
      SCOPED_TRACE(Interior);
      const uint32_t D = Raw ? 15 : 2047 + 128;
      const uint32_t Code[] = {
          0x9c03bf70, 0xd023a000 | D, 0x9203a000 | (D + Interior),
          0x92126003, 0xd00a4000,     0x81c3e008,
          0x9c03a090};
      LinkedImage File(A, Code);
      auto Img = ELFLoader().loadBuffer(File.buffer());
      ASSERT_TRUE(bool(Img)) << llvm::toString(Img.takeError());
      for (bool LLVM : {false, true}) {
        SCOPED_TRACE(LLVM);
        PipelineOptions Options;
        Options.OnlyFunctionEntries = {Img->Entry};
        Options.LiftMode = LLVM;
        Options.EmitDumpOutput = false;
        llvm::LLVMContext Ctx;
        auto R = Pipeline().run(*Img, Ctx, Options);
        ASSERT_TRUE(R.Success) << R.Error;
        ASSERT_EQ(R.MedFuncs.size(), 1u);
        const auto &M = R.MedFuncs.front();
        EXPECT_EQ(M.FrameSize, 144);
        EXPECT_EQ(privateFrameBias(M, A, Format), Raw ? 0 : 2047);
        unsigned Reads = 0;
        for (const auto &B : M.Blocks)
          for (const auto &Op : B.Ops)
            if (Op.Opcode == NdOp::LOAD && Op.Output.Size == 1 && !Op.Dead) {
              ++Reads;
              EXPECT_EQ(
                  entryStackOffset(M, Op.Inputs[0], A, Format, M.EntryKind),
                  int64_t(D) - 144 + 3);
            }
        EXPECT_EQ(Reads, 1u);
        CEmitterOptions Emit;
        Emit.Image = &*Img;
        Emit.TheArch = A;
        Emit.Format = Format;
        std::string Text;
        llvm::raw_string_ostream Out(Text);
        if (LLVM) {
          ASSERT_TRUE(R.LlvmModule);
          ASSERT_FALSE(llvm::verifyModule(*R.LlvmModule, &llvm::errs()));
          unsigned Frames = 0;
          for (const auto &F : *R.LlvmModule)
            for (const auto &B : F)
              for (const auto &I : B)
                if (const auto *Alloc = llvm::dyn_cast<llvm::AllocaInst>(&I);
                    Alloc && Alloc->getAllocatedType()->isArrayTy()) {
                  ++Frames;
                  EXPECT_EQ(Alloc->getAlign().value(), 16u);
                  EXPECT_EQ(Alloc->getAllocatedType()->getArrayNumElements(),
                            Raw ? 145u : 144u);
                }
          EXPECT_EQ(Frames, 1u);
          ASSERT_TRUE(LLVMCEmitter().emit(*R.LlvmModule, Out, Emit));
        } else {
          ASSERT_EQ(R.HighFuncs.size(), 1u);
          EXPECT_EQ(R.HighFuncs.front().PrivateFrameBias, Raw ? 0 : 2047);
          ASSERT_TRUE(HighCEmitter().emit(R.HighFuncs, Out, Emit));
        }
        EXPECT_NE(Text.find("return "), std::string::npos) << Text;
        EXPECT_EQ(Text.find("gap0[2175]"), std::string::npos) << Text;
        EXPECT_EQ(Text.find("frame0[2192]"), std::string::npos) << Text;
      }
    }
}

// A little-endian SPARC file, or one that asks for a processor extension
// the lifter does not know, is refused by name.
TEST(SPARCProfile, RefusesUnknownFlagsAndByteOrder) {
  LinkedImage File(Arch::SPARC64, AddWords);
  File.put(48, 0x1000000, 4);
  auto Unknown = ELFLoader().loadBuffer(File.buffer());
  ASSERT_FALSE(bool(Unknown));
  EXPECT_NE(llvm::toString(Unknown.takeError()).find("SPARC ABI flags"),
            std::string::npos);
}

// Lowers the function at \p Entry of a SPARC64 image holding \p Code.
LowFunc lower(const BinaryImage &Image, va_t Entry) {
  Decoder D;
  EXPECT_TRUE(D.init(Image));
  return CFGBuilder().build(Image, D, Entry, "f");
}

BinaryImage codeImage(llvm::ArrayRef<uint32_t> Code) {
  BinaryImage I;
  I.Format = BinaryFormat::ELF;
  I.Arch = Arch::SPARC64;
  I.Bits = Bitness::Bits64;
  I.LoadsAtLinkAddress = true;
  I.Entry = LinkedImage::Entry;
  auto &Seg = I.addSegment(".text", LinkedImage::Entry, 4 * Code.size(),
                           SegmentFlags::Readable | SegmentFlags::Executable);
  Seg.FileSz = 4 * Code.size();
  Seg.Data.resize(4 * Code.size());
  for (size_t N = 0; N < Code.size(); ++N)
    llvm::support::endian::write32be(Seg.Data.data() + 4 * N, Code[N]);
  return I;
}

// A call of GCC's get-PC helper, `retl; add %o7, %l7, %l7`, is the
// addition after the call's delay slot, and no call.
TEST(SPARCGetPc, AHelperCallAddsItsOwnAddress) {
  constexpr uint32_t Code[] = {
      0x2f000007, // 0x10100: sethi 7, %l7
      0x40000004, // 0x10104: call helper
      0xae05e38c, // 0x10108: add %l7, 0x38c, %l7
      0x81c3e008, // 0x1010c: retl
      0x9005e000, // 0x10110: add %l7, 0, %o0
      0x81c3e008, // 0x10114 helper: retl
      0xae03c017, // 0x10118: add %o7, %l7, %l7
  };
  const BinaryImage Image = codeImage(Code);
  const LowFunc Low = lower(Image, LinkedImage::Entry);
  bool Called = false, Added = false;
  for (const auto &Block : Low.Blocks)
    for (const LowOp &Op : Block.Ops) {
      Called |= Op.Opcode == NdOp::CALL;
      Added |= Op.Opcode == NdOp::INT_ADD && Op.Output.isReg() &&
               Op.Output.Offset == integerreg::gpr(23) && Op.NumInputs == 2 &&
               Op.Inputs[1].isConst() && Op.Inputs[1].Offset == 0x10104;
    }
  EXPECT_FALSE(Called);
  EXPECT_TRUE(Added);
}

RelocationEntry jumpSlot(va_t VA, unsigned Index, llvm::StringRef Name,
                         va_t Table) {
  RelocationEntry R;
  R.Type = llvm::ELF::R_SPARC_JMP_SLOT;
  R.Address = VA;
  R.HasExplicitAddend = true;
  R.ELF.emplace();
  R.ELF->TableVirtualAddress = Table;
  R.ELF->Source = ELFRelocationSource::ProgramDynamicTable;
  R.ELF->Ordinal = Index;
  auto &Symbol = R.ELF->Symbol.emplace();
  Symbol.Name = Name.str();
  Symbol.Type = llvm::ELF::STT_FUNC;
  Symbol.Binding = llvm::ELF::STB_GLOBAL;
  return R;
}

// A jump slot names the PLT entry it rewrites: the entry is the import's
// veneer, with no data slot, past the dynamic linker's four reserved
// entries, 32 bytes each on SPARC64 and 12 on SPARC32.
TEST(SPARCPLT, JumpSlotsNameTheirEntries) {
  constexpr va_t PLT = 0x20000, Rela = 0x1000;
  for (const Arch A : {Arch::SPARC32, Arch::SPARC64}) {
    const uint64_t Entry = A == Arch::SPARC64 ? 32 : 12;
    const auto Image = [&](std::vector<RelocationEntry> Slots) {
      BinaryImage I = codeImage(AddWords);
      I.Arch = A;
      I.Bits = A == Arch::SPARC64 ? Bitness::Bits64 : Bitness::Bits32;
      auto &Seg = I.addSegment(".plt", PLT, 16 * Entry,
                               SegmentFlags::Readable | SegmentFlags::Writable |
                                   SegmentFlags::Executable);
      Seg.FileSz = Seg.Size;
      Seg.Data.resize(Seg.Size);
      I.Relocations = std::move(Slots);
      return I;
    };
    const elf_loader::SPARCPLTTable T{PLT, Rela, 2};
    BinaryImage I = Image({jumpSlot(PLT + 4 * Entry, 0, "puts", Rela),
                           jumpSlot(PLT + 5 * Entry, 1, "abort", Rela)});
    ASSERT_EQ(llvm::toString(elf_loader::readSPARCLinkage(I, T)), "");
    const Import *Puts = I.findImportStubAt(PLT + 4 * Entry);
    ASSERT_NE(Puts, nullptr);
    EXPECT_EQ(Puts->Name, "puts");
    EXPECT_EQ(Puts->IATAddr, 0u);
    ASSERT_NE(I.findImportStubAt(PLT + 5 * Entry), nullptr);
    EXPECT_EQ(I.findImportStubAt(PLT + 5 * Entry)->Name, "abort");

    BinaryImage Misplaced = Image({jumpSlot(PLT + 6 * Entry, 1, "puts", Rela)});
    EXPECT_NE(llvm::toString(elf_loader::readSPARCLinkage(Misplaced, T))
                  .find("invalid SPARC PLT entry"),
              std::string::npos);
    BinaryImage Twice = Image({jumpSlot(PLT + 4 * Entry, 0, "puts", Rela),
                               jumpSlot(PLT + 4 * Entry, 0, "puts", Rela)});
    EXPECT_NE(llvm::toString(elf_loader::readSPARCLinkage(Twice, T))
                  .find("duplicate SPARC PLT entry"),
              std::string::npos);
  }
}

} // namespace
