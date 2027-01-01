//===- SPUImageTests.cpp - SPU local-store image tests ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Check admission and control flow through the public loader and decoder.
///
//===----------------------------------------------------------------------===//

#include "../core/SourceCallExecution.h"
#include "gtest/gtest.h"

#include "neverd/ArchSupport.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/decode/Decoder.h"
#include "neverd/decode/SPU/Instruction.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/CFGBuilder.h"
#include "neverd/ir/med/IntrinsicShapes.h"
#include "neverd/lift/SPU/SPURegisters.h"
#include "neverd/loader/ELF/ELFLoader.h"
#include "neverd/loader/LoadCandidate.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Object/ELFTypes.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/raw_ostream.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace neverd;
using namespace llvm::ELF;
using ELF = llvm::object::ELF32BE;

/// A linked, stripped image. The segment has eight bytes of file padding
/// after the last instruction. The first instruction lives at address zero.
struct ImageFile {
  ELF::Ehdr Header{};
  std::array<ELF::Phdr, 2> Programs{};
  alignas(16) std::array<uint8_t, 96> Text{};
  std::array<uint8_t, 16> Data{};
  std::array<ELF::Shdr, 5> Sections{};
  char Names[38] = "\0.text\0.data\0.shstrtab\0.fini\0.SpuGUID";

  ImageFile() {
    std::memcpy(Header.e_ident, ElfMagic, 4);
    Header.e_ident[EI_CLASS] = ELFCLASS32;
    Header.e_ident[EI_DATA] = ELFDATA2MSB;
    Header.e_ident[EI_VERSION] = EV_CURRENT;
    Header.e_type = ET_EXEC;
    Header.e_machine = EM_SPU;
    Header.e_version = EV_CURRENT;
    Header.e_ehsize = sizeof(Header);
    Header.e_phoff = offsetof(ImageFile, Programs);
    Header.e_phentsize = sizeof(ELF::Phdr);
    Header.e_phnum = Programs.size();
    Header.e_shoff = offsetof(ImageFile, Sections);
    Header.e_shentsize = sizeof(ELF::Shdr);
    Header.e_shnum = Sections.size();
    Header.e_shstrndx = 3;

    for (unsigned I = 0; I < Programs.size(); ++I) {
      auto &P = Programs[I];
      P.p_type = PT_LOAD;
      P.p_flags = PF_R | (I ? PF_W : PF_X);
      P.p_vaddr = I ? 0x80 : 0;
      P.p_paddr = P.p_vaddr;
      P.p_offset = I ? offsetof(ImageFile, Data) : offsetof(ImageFile, Text);
      P.p_filesz = 16;
      P.p_memsz = 16;
      P.p_align = 16;
      auto &S = Sections[I + 1];
      S.sh_name = I ? 7 : 1;
      S.sh_type = SHT_PROGBITS;
      S.sh_flags = SHF_ALLOC | (I ? SHF_WRITE : SHF_EXECINSTR);
      S.sh_addr = P.p_vaddr;
      S.sh_offset = P.p_offset;
      S.sh_size = I ? 16 : 8;
      S.sh_addralign = 1;
    }
    Sections[3].sh_name = 13;
    Sections[3].sh_type = SHT_STRTAB;
    Sections[3].sh_offset = offsetof(ImageFile, Names);
    Sections[3].sh_size = sizeof(Names);
    Sections[3].sh_addralign = 1;
    llvm::support::endian::write32be(Text.data(), 0x18010183);     // a $3,$3,$4
    llvm::support::endian::write32be(Text.data() + 4, 0x35000000); // bi $0
    llvm::support::endian::write32be(Data.data(), 0x12345678);
  }

  void instructions(llvm::ArrayRef<uint32_t> Words) {
    ASSERT_LE(Words.size(), Text.size() / spu::kInstructionBytes);
    Sections[1].sh_size = Words.size() * spu::kInstructionBytes;
    Programs[0].p_filesz = Text.size();
    Programs[0].p_memsz = Text.size();
    auto *At = Text.data();
    for (uint32_t Word : Words) {
      llvm::support::endian::write32be(At, Word);
      At += spu::kInstructionBytes;
    }
  }

  llvm::MemoryBufferRef buffer() const {
    return {
        llvm::StringRef(reinterpret_cast<const char *>(this), sizeof(*this)),
        "local-store.elf"};
  }
};

TEST(SPUImage, EntryZeroIsCodeAndAlignmentPaddingIsNot) {
  ImageFile File;
  std::vector<LoadCandidate> Rows;
  ELFLoader::identify(File.buffer(), Rows);
  ASSERT_EQ(Rows.size(), 1u);
  ASSERT_TRUE(Rows.front().Loadable) << Rows.front().Reason;
  EXPECT_EQ(Rows.front().TheArch, Arch::SPU);
  EXPECT_TRUE(Rows.front().BigEndian);
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_EQ(Image->Arch, Arch::SPU);
  EXPECT_EQ(Image->Bits, Bitness::Bits32);
  EXPECT_EQ(Image->Entry, 0u);
  EXPECT_FALSE(archLittleEndian(Image->Arch));
  EXPECT_EQ(guaranteedEntryStackAlignment(Image->Arch, Image->Format), 16u);
  EXPECT_TRUE(Image->isCodeAddress(0));
  EXPECT_TRUE(Image->isCodeAddress(7));
  EXPECT_FALSE(Image->isCodeAddress(8));
  EXPECT_FALSE(Image->isCodeAddress(0x80));
  const auto *Bytes = Image->readVA(0x80, 4);
  ASSERT_NE(Bytes, nullptr);
  EXPECT_EQ(llvm::support::endian::read32be(Bytes), 0x12345678u);
  Decoder D;
  ASSERT_TRUE(D.init(*Image));
  auto F = CFGBuilder().build(*Image, D, 0, "sum");
  ASSERT_TRUE(F.hasCompleteLiftCoverage());
  ASSERT_EQ(F.Blocks.size(), 1u);
  EXPECT_EQ(F.Blocks.front().StartAddr, 0u);
  EXPECT_EQ(F.Blocks.front().EndAddr, 8u);
  ASSERT_FALSE(F.Blocks.front().Ops.empty());
  EXPECT_EQ(F.Blocks.front().Ops.back().Opcode, NdOp::RETURN);
}

ImageFile scalarProgram() {
  ImageFile File;
  File.Sections[1].sh_size = 72;
  File.Programs[0].p_filesz = File.Text.size();
  File.Programs[0].p_memsz = File.Text.size();
  llvm::support::endian::write32be(File.Text.data() + 8,
                                   0x1c00c183); // ai $3,$3,3
  llvm::support::endian::write32be(File.Text.data() + 12, 0x327ffe80); // br 0
  // Allocate 48 bytes, save and restore the first argument at SP+32.
  const uint32_t Spill[] = {0x1cf40081, 0x24008083, 0x40800003,
                            0x34008083, 0x1c0c0081, 0x35000000};
  // Save the link and back chain, allocate 32 bytes, call sum, add one,
  // restore the link and release the frame.
  const uint32_t Caller[] = {0x24004080, 0x24ff8081, 0x1cf80081, 0x337ff980,
                             0x1c004183, 0x3400c080, 0x1c080081, 0x35000000};
  auto *Next = File.Text.data() + 16;
  for (auto Words : {llvm::ArrayRef(Spill), llvm::ArrayRef(Caller)})
    for (uint32_t Word : Words) {
      llvm::support::endian::write32be(Next, Word);
      Next += spu::kInstructionBytes;
    }
  return File;
}

llvm::Expected<BinaryImage> loadScalarProgram(ImageFile &File) {
  auto Image = ELFLoader().loadBuffer(File.buffer());
  if (!Image)
    return Image.takeError();
  auto Add = Symbol::makeFunc(0, 8);
  Add.Name = "sum";
  Image->Symbols.push_back(std::move(Add));
  auto Forward = Symbol::makeFunc(8, 8);
  Forward.Name = "plus_three";
  Image->Symbols.push_back(std::move(Forward));
  auto Save = Symbol::makeFunc(16, 24);
  Save.Name = "identity";
  Image->Symbols.push_back(std::move(Save));
  auto Call = Symbol::makeFunc(40, 32);
  Call.Name = "plus_one";
  Image->Symbols.push_back(std::move(Call));
  return Image;
}

void addFunction(BinaryImage &Image, va_t Start, unsigned Bytes,
                 const char *Name) {
  auto S = Symbol::makeFunc(Start, Bytes);
  S.Name = Name;
  Image.Symbols.push_back(std::move(S));
}

void checkSource(const BinaryImage &Image, PipelineResult &R, bool LLVM,
                 const char *Driver) {
  CEmitterOptions Emit;
  Emit.Image = &Image;
  Emit.TheArch = Image.Arch;
  Emit.Format = Image.abiFormat();
  std::string Text;
  llvm::raw_string_ostream Out(Text);
  if (LLVM) {
    ASSERT_TRUE(R.LlvmModule);
    ASSERT_FALSE(llvm::verifyModule(*R.LlvmModule, &llvm::errs()));
    ASSERT_TRUE(LLVMCEmitter().emit(*R.LlvmModule, Out, Emit));
  } else {
    ASSERT_TRUE(HighCEmitter().emit(R.HighFuncs, Out, Emit));
  }
  ASSERT_EQ(Text.find("__builtin_trap"), std::string::npos) << Text;
  ASSERT_EQ(Text.find("vector_size"), std::string::npos) << Text;
  source_call_execution_test::compileAndRun(Text + Driver);
}

TEST(SPUImage, WordArgumentsSurviveSpillsAndCallsInBothSourceViews) {
  auto File = scalarProgram();
  auto Image = loadScalarProgram(File);
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PipelineOptions Options;
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Context;
    auto R = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 4u);
    for (const auto &F : R.MedFuncs) {
      ASSERT_EQ(F.Params.size(), F.Name == "identity" ? 1u : 2u) << F.Name;
      for (const auto &P : F.Params)
        EXPECT_EQ(P.Size, spu::kWordBytes) << F.Name;
    }
    checkSource(*Image, R, LLVM, R"c(
int main(void) {
    const uint32_t v[] = {0, 1, 2, 0x80000000u, 0xffffffffu};
    for (unsigned i = 0; i < sizeof(v) / sizeof(*v); ++i)
        for (unsigned j = 0; j < sizeof(v) / sizeof(*v); ++j) {
            uint32_t a = v[i], b = v[j];
            if ((uint32_t)sum(a,b) != a + b ||
                (uint32_t)plus_three(a,b) != a + b + 3 ||
                (uint32_t)identity(a) != a ||
                (uint32_t)plus_one(a,b) != a + b + 1)
                return 1;
        }
    return 0;
}
)c");
  }
}

TEST(SPUImage, KeepFrameWhenTheCalleeCanObserveItOrTheViewIsPhysical) {
  // lqd $3,0($1) reads the caller's back chain. or $3,$1,$1 can
  // publish its address. Neither permits the prologue to disappear.
  for (uint32_t First :
       {0x34000083u, 0x08204083u, 0x40800001u, 0x40800000u, 0x18010183u}) {
    SCOPED_TRACE(First);
    auto File = scalarProgram();
    llvm::support::endian::write32be(File.Text.data(), First);
    auto Image = loadScalarProgram(File);
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    PipelineOptions Options;
    Options.EmitDumpOutput = false;
    Options.MedAnalysisOnly = First == 0x18010183u;
    Options.SourceProjection = !Options.MedAnalysisOnly;
    llvm::LLVMContext Context;
    auto R = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    unsigned Saves = 0;
    for (const auto &F : R.MedFuncs)
      if (F.Entry == 40)
        for (const auto &B : F.Blocks)
          for (const auto &Op : B.Ops)
            if (!Op.Dead && !Op.PrologueSave)
              Saves += Options.MedAnalysisOnly
                           ? Op.Opcode == NdOp::STORE
                           : Op.Opcode == NdOp::INTRINSIC &&
                                 Op.NumInputs == 3 && Op.Inputs[0].isConst() &&
                                 Op.Inputs[0].ConstVal ==
                                     static_cast<uint64_t>(
                                         Intrinsic::SPUStoreQuadword);
    EXPECT_EQ(Saves, 2u);
  }
}

TEST(SPUImage, LocalStoreOffsetsAreNotHostPointers) {
  ImageFile File;
  File.instructions({// lqa $5,-16; stqa $5,-32; orx $3,$5; bi $0
                     0x30fffe05, 0x20fffc05, 0x3e000283, 0x35000000,
                     // stqd $4,16($3); lqd $5,-48($3); orx $3,$5; bi $0
                     0x24004184, 0x34ff4185, 0x3e000283, 0x35000000,
                     // lqa $5,0; orx $3,$5; bi $0
                     0x30800005, 0x3e000283, 0x35000000});
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  addFunction(*Image, 0, 16, "copy_last");
  addFunction(*Image, 16, 16, "indexed");
  addFunction(*Image, 32, 12, "read_zero");
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PipelineOptions Options;
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Context;
    auto R = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 3u);
    for (const auto &F : R.MedFuncs)
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          if (!Op.Dead) {
            ASSERT_NE(Op.Opcode, NdOp::LOAD) << F.Name;
            ASSERT_NE(Op.Opcode, NdOp::STORE) << F.Name;
          }
    checkSource(*Image, R, LLVM, R"c(
typedef unsigned __int128 quad;
static unsigned trace, from, to;
static quad sent, received;
quad neverd_spu_lq(unsigned offset) {
    trace = trace * 10 + 1;
    from = offset;
    return sent;
}
void neverd_spu_stq(unsigned offset, quad value) {
    trace = trace * 10 + 2;
    to = offset;
    received = value;
}
int main(void) {
    sent = ((quad)1 << 96) | ((quad)2 << 64) | ((quad)4 << 32) | 8;
    if (copy_last() != 15 || trace != 12 || from != 0x3fff0 ||
        to != 0x3ffe0 || received != sent)
        return 1;
    if (indexed(0x4002f, ~sent) != 15 || trace != 1221 ||
        from != 0x3fff0 || to != 0x30 || received != ~sent)
        return 2;
    if (read_zero() != 15 || trace != 12211 || from)
        return 3;
    return 0;
}
)c");
  }
}

TEST(SPUImage, IndexedTransferCanNameTheVerySameFrameSlot) {
  // Allocate 48 bytes. SP+32 can also be reached through SP+r4.
  ImageFile File;
  File.instructions(
      {// stqd $3,32($1); lqx $5,$1,$4
       0x1cf40081, 0x24008083, 0x38810085, 0x3e000283, 0x1c0c0081, 0x35000000,
       // stqx $3,$1,$4; lqd $5,32($1)
       0x1cf40081, 0x28810083, 0x34008085, 0x3e000283, 0x1c0c0081, 0x35000000});
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  addFunction(*Image, 0, 24, "mixed_read");
  addFunction(*Image, 24, 24, "mixed_write");
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PipelineOptions Options;
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Context;
    auto R = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 2u);
    checkSource(*Image, R, LLVM, R"c(
typedef unsigned __int128 quad;
static quad cells[16384];
static unsigned sp;
unsigned neverd_spu_sp(void) { return sp; }
quad neverd_spu_lq(unsigned a) {
    if (a & ~0x3fff0u) __builtin_trap();
    return cells[a >> 4];
}
void neverd_spu_stq(unsigned a, quad v) {
    if (a & ~0x3fff0u) __builtin_trap();
    cells[a >> 4] = v;
}
int main(void) {
    quad v = ((quad)1 << 96) | ((quad)2 << 64) | ((quad)4 << 32) | 8;
    for (sp = 0; sp < 0x40000; sp += 16) {
        unsigned slot = ((sp - 16) & 0x3fff0) >> 4;
        unsigned other = ((sp - 32) & 0x3fff0) >> 4;
        cells[other] = 16;
        if (mixed_read(v, 47) != 15 || cells[slot] != v) return 1;
        if (mixed_read(v, 16) != 16 || cells[slot] != v) return 2;
        cells[slot] = 32;
        if (mixed_write(v, 16) != 32 || cells[other] != v) return 3;
        if (mixed_write(v, 32) != 15 || cells[slot] != v) return 4;
    }
    return 0;
}
)c");
  }
}

TEST(SPUImage, HeaderReadNeedsTheEntryStackOffset) {
  // lqd $5,16($1); orx $3,$5; bi $0
  ImageFile File;
  File.instructions({0x34004085, 0x3e000283, 0x35000000});
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  addFunction(*Image, 0, 12, "read_header");
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PipelineOptions Options;
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Context;
    auto R = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 1u);
    bool Read = false;
    for (const auto &B : R.MedFuncs.front().Blocks)
      for (const auto &Op : B.Ops)
        if (!Op.Dead && Op.Opcode == NdOp::INTRINSIC && Op.NumInputs)
          Read |= Op.Inputs[0].isConst() &&
                  Op.Inputs[0].ConstVal ==
                      static_cast<uint64_t>(Intrinsic::SPULoadQuadword);
    ASSERT_TRUE(Read);
    checkSource(*Image, R, LLVM, R"c(
static unsigned offset;
unsigned neverd_spu_sp(void) { return offset; }
unsigned __int128 neverd_spu_lq(unsigned a) {
    if (a & ~0x3fff0u) __builtin_trap();
    return (unsigned __int128)(a ^ 0x8172u) << 32;
}
int main(void) {
    for (offset = 0; offset < 0x40000; offset += 16)
        if ((unsigned)read_header() != (((offset + 16) & 0x3fff0u) ^ 0x8172u))
            return 1;
    return 0;
}
)c");
  }
}

TEST(SPUImage, CallerSlotsAndBackChainsKeepEveryWord) {
  ImageFile File;
  File.instructions(
      {// stqd $3,0($1); lqd $5,16($1); orx $3,$5; bi $0
       0x24000083, 0x34004085, 0x3e000283, 0x35000000,
       // Save the link and back chain. lqa $5,-16 can read either save.
       0x24004080, 0x24ff8081, 0x1cf80081, 0x30fffe05, 0x3e000283, 0x3400c080,
       0x1c080081, 0x35000000,
       // ai $1,$1,-48; stqd $1,32($1); lqa $5,0; orx $3,$5; restore
       0x1cf40081, 0x24008081, 0x30800005, 0x3e000283, 0x1c0c0081, 0x35000000});
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  addFunction(*Image, 0, 16, "caller_slots");
  addFunction(*Image, 16, 32, "back_chain");
  addFunction(*Image, 48, 24, "shifted");
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PipelineOptions Options;
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Context;
    auto R = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 3u);
    checkSource(*Image, R, LLVM, R"c(
typedef unsigned __int128 quad;
static quad cells[16384], entry[2];
static unsigned sp, trace;
unsigned neverd_spu_sp(void) { return sp; }
quad neverd_spu_entry_register(unsigned r) {
    if (r > 1) __builtin_trap();
    return entry[r];
}
quad neverd_spu_lq(unsigned a) {
    if (a & ~0x3fff0u) __builtin_trap();
    trace = 10 * trace + 1;
    return cells[a >> 4];
}
void neverd_spu_stq(unsigned a, quad v) {
    if (a & ~0x3fff0u) __builtin_trap();
    trace = 10 * trace + 2;
    cells[a >> 4] = v;
}
int main(void) {
    quad v = ((quad)1 << 96) | ((quad)2 << 64) | ((quad)4 << 32) | 8;
    entry[0] = ((quad)0x9874 << 96) | (v << 4);
    for (sp = 0; sp < 0x40000; sp += 16) {
        unsigned link = ((sp + 16) & 0x3fff0) >> 4;
        unsigned chain = ((sp - 32) & 0x3fff0) >> 4;
        entry[1] = ((quad)sp << 96) | (v >> 32);
        cells[link] = v;
        trace = 0;
        if (caller_slots(~v) != 15 || trace != 21 ||
            cells[sp >> 4] != ~v || cells[link] != v) return 1;
        cells[16383] = v;
        trace = 0;
        unsigned r = back_chain();
        quad t = cells[16383];
        if (r != (unsigned)(t | t >> 32 | t >> 64 | t >> 96) ||
            trace != 2211 || cells[link] != entry[0] ||
            cells[chain] != entry[1]) return 2;
        unsigned slot = ((sp - 16) & 0x3fff0) >> 4;
        quad adjusted = 0;
        for (unsigned k = 0; k < 128; k += 32)
            adjusted |= (quad)((unsigned)(entry[1] >> k) - 48u) << k;
        cells[0] = v;
        trace = 0;
        r = shifted();
        t = cells[0];
        if (r != (unsigned)(t | t >> 32 | t >> 64 | t >> 96) ||
            trace != 21 || cells[slot] != adjusted) return 3;
    }
    return 0;
}
)c");
  }
}

TEST(SPUImage, TestingAnEventPreservesTheSampledCallTarget) {
  ImageFile File;
  File.instructions(
      {// AI at address zero is a complete callee.
       0x1c008183, 0x35000000,
       // Save the caller's frame, then ila $4,0; bisled $0,$4.
       0x24004080, 0x24ff8081, 0x1cf80081, 0x42000004, 0x35600200, 0x1c01c183,
       0x3400c080, 0x1c080081, 0x35000000,
       // Reuse the link as the target. Its old value selects the callee.
       0x24004080, 0x24ff8081, 0x1cf80081, 0x42000000, 0x35600000, 0x1c01c183,
       0x3400c080, 0x1c080081, 0x35000000});
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  addFunction(*Image, 0, 8, "increment");
  addFunction(*Image, 8, 36, "event_add");
  addFunction(*Image, 44, 36, "event_echo");
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PipelineOptions Options;
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Context;
    auto R = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 3u);
    checkSource(*Image, R, LLVM, R"c(
typedef unsigned __int128 quad;
static unsigned pending, trace;
static quad lr = (quad)0x3450 << 96;
static quad stack = (quad)0x3fff0 << 96;
quad neverd_spu_entry_register(unsigned r) {
    if (r > 1) __builtin_trap();
    return r ? stack : lr;
}
void neverd_spu_stq(unsigned a, quad v) {
    if ((trace == 0 && (a || v != lr)) ||
        (trace == 1 && (a != 0x3ffd0 || v != stack))) __builtin_trap();
    ++trace;
}
quad neverd_spu_lq(unsigned a) {
    if (a || trace != 3) __builtin_trap();
    ++trace;
    return lr;
}
unsigned neverd_spu_external_event(void) {
    if (trace != 2) __builtin_trap();
    ++trace;
    return pending;
}
int main(void) {
    unsigned samples[] = {0,1,0x7fffffff,0x80000000u,0xfffffffeu};
    for (unsigned i=0; i<sizeof(samples)/sizeof(*samples); ++i)
        for (pending=0; pending<=1; ++pending) {
            unsigned x=samples[i], want=x+7+pending*2;
            trace=0;
            if ((unsigned)event_add(x)!=want || trace!=4) return 1;
            trace=0;
            if ((unsigned)event_echo(x)!=want || trace!=4) return 2;
        }
    return 0;
}
)c");
  }
}

TEST(SPUImage, ALocalLinkUsedAsDataIsAnOffset) {
  ImageFile File;
  // BRSL to the following instruction materializes its local-store PC.
  // Copying it through OR must not turn it into a native code pointer.
  File.instructions(
      {0x33000083, 0x0820c183, 0x1c01c183, 0x35000000, 0x33000083, 0x35000000});
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  addFunction(*Image, 0, 16, "device_link");
  addFunction(*Image, 16, 8, "echo_link");
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PipelineOptions Options;
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Context;
    auto R = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 2u);
    checkSource(*Image, R, LLVM, R"c(
int main(void) {
    if (device_link() != 4 + 7) return 1;
    if (echo_link() != 20) return 2;
    return 0;
}
)c");
  }
}

TEST(SPUImage, PreservedWordsAreDeviceInputsAndNotCallParameters) {
  ImageFile File;
  File.instructions(
      {// Save the first and last nonvolatile registers. Read r80 twice.
       0x20804650, 0x2080487f, 0x20804a50, 0x3e003f83, 0x35000000,
       // A definition before the first read needs no incoming r80.
       0x408026d0, 0x20804c50, 0x3e002803, 0x35000000,
       // a $3,$3,$81 still has a single word parameter.
       0x18144183, 0x35000000});
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  addFunction(*Image, 0, 20, "save_pair");
  addFunction(*Image, 20, 16, "assigned");
  addFunction(*Image, 36, 8, "add_saved");
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PipelineOptions Options;
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Context;
    auto R = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 3u);
    for (const auto &F : R.MedFuncs)
      EXPECT_EQ(F.Params.size(), F.Entry == 36 ? 1u : 0u);
    checkSource(*Image, R, LLVM, R"c(
typedef unsigned __int128 quad;
static unsigned reads, writes;
static quad saved[128];
quad neverd_spu_entry_register(unsigned r) {
    if (r != 80 && r != 81 && r != 127) __builtin_trap();
    ++reads;
    return saved[r];
}
void neverd_spu_stq(unsigned a, quad v) {
    if (a != 0x230 + 16 * writes) __builtin_trap();
    if (writes < 3 && v != saved[writes == 1 ? 127 : 80]) __builtin_trap();
    if (writes == 3)
        for (unsigned k = 0; k < 128; k += 32)
            if ((unsigned)(v >> k) != 77) __builtin_trap();
    ++writes;
}
int main(void) {
    saved[80] = ((quad)0x80000000u << 96) | 0xff;
    saved[81] = (quad)13 << 96;
    saved[127] = ((quad)1 << 96) | ((quad)2 << 64) | ((quad)4 << 32) | 8;
    if (save_pair() != 15 || writes != 3 || reads != 2) return 1;
    if (assigned() != 77 || writes != 4 || reads != 2) return 2;
    if (add_saved(9) != 22 || reads != 3) return 3;
    return 0;
}
)c");
  }
}

TEST(SPUImage, IndirectCallsPassLocalPCAndRegisterWordsToTheDevice) {
  ImageFile File;
  File.instructions(
      {// bisled $0,$4. Both the frame and the call are conditional.
       0x24004080, 0x24ff8081, 0x1cf80081, 0x35600200, 0x1c01c183, 0x3400c080,
       0x1c080081, 0x35000000,
       // il $3,59 sets all four words before bisl $0,$4.
       0x24004080, 0x24ff8081, 0x1cf80081, 0x40801d83, 0x35200200, 0x1c01c183,
       0x3400c080, 0x1c080081, 0x35000000});
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  addFunction(*Image, 0, 32, "maybe_apply");
  addFunction(*Image, 32, 36, "apply_const");
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PipelineOptions Options;
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Context;
    auto R = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 2u);
    for (const auto &F : R.MedFuncs)
      for (const auto &B : F.Blocks)
        for (const auto &Op : B.Ops)
          ASSERT_NE(Op.Opcode, NdOp::INDIR_CALL);
    checkSource(*Image, R, LLVM, R"c(
typedef unsigned __int128 quad;
static unsigned pending, pc, depth, mask, called, link, input;
quad neverd_spu_entry_register(unsigned r) {
    if (r > 1) __builtin_trap();
    return r ? (quad)0x410 << 96 : 0;
}
void neverd_spu_stq(unsigned a, quad v) {
    if (a == 0x420 ? v != 0 : a != 0x3f0 || v != (quad)0x410 << 96)
        __builtin_trap();
}
quad neverd_spu_lq(unsigned a) {
    if (depth || a != 0x420) __builtin_trap();
    return 0;
}
unsigned neverd_spu_external_event(void) { return pending; }
void neverd_spu_enter_frame(unsigned lr, quad sp) {
    if (depth || link != lr || (sp >> 96) != 0x3f0) __builtin_trap();
    depth = 1;
    mask = 0;
}
void neverd_spu_call_word(unsigned slot, unsigned value) {
    if (depth != 1 || slot < 12 || slot > 16 ||
        value != (slot == 16 ? pc : input)) __builtin_trap();
    mask |= 1u << (slot - 12);
}
unsigned neverd_spu_call_indirect(unsigned target) {
    if (depth != 1 || target != (pc & 0x3fffc) ||
        mask != (link == 16 ? 17 : 31)) __builtin_trap();
    ++called;
    depth = 2;
    return target + input;
}
void neverd_spu_leave_frame(void) {
    if (depth != 2) __builtin_trap();
    depth = 0;
}
int main(void) {
    unsigned addresses[] = {0, 3, 0x40013, 0xffffffffu};
    for (unsigned i = 0; i < sizeof(addresses)/sizeof(*addresses); ++i) {
        pc = addresses[i];
        input = ~pc;
        called = 0;
        pending = 0;
        link = 16;
        if ((unsigned)maybe_apply(input,pc) != input+7 || called) return 1;
        pending = 1;
        if ((unsigned)maybe_apply(input,pc) != input+(pc&0x3fffc)+7 ||
            called != 1) return 2;
        link = 52;
        input = 59;
        if ((unsigned)apply_const(3,pc) != 59+(pc&0x3fffc)+7 ||
            called != 2 || depth) return 3;
    }
    return 0;
}
)c");
  }
}

TEST(SPUImage, LoopBackEdgeDoesNotInventAnIncomingCallbackArgument) {
  ImageFile File;
  File.instructions(
      {// Save the link, r80 and stack, then count down from two.
       0x24004080, 0x24ffc0d0, 0x24ff4081, 0x1cf40081, 0x40800150,
       // lqa $5,0x280; bisl $0,$5; il $3,37; ai $80,$80,-1; brnz $80,0x14
       0x30805005, 0x35200280, 0x40801283, 0x1cffe850, 0x217ffe50, 0x40800003,
       0x34010080, 0x340080d0, 0x1c0c0081, 0x35000000});
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  addFunction(*Image, 0, 60, "loop_device");
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PipelineOptions Options;
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Context;
    auto R = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 1u);
    EXPECT_TRUE(R.MedFuncs.front().Params.empty());
    checkSource(*Image, R, LLVM, R"c(
typedef unsigned __int128 quad;
static unsigned calls,mask;
quad neverd_spu_entry_register(unsigned r) {
    if (r == 1) return (quad)0x410 << 96;
    if (r == 3) return ((quad)11<<96)|((quad)12<<64)|((quad)13<<32)|14;
    if (r == 0 || r == 80) return 0;
    __builtin_trap();
}
void neverd_spu_stq(unsigned a, quad v) {}
quad neverd_spu_lq(unsigned a) {
    if (a == 0x280) return (quad)(0x40013+4*calls)<<96;
    if (a != 0x420 && a != 0x400) __builtin_trap();
    return 0;
}
void neverd_spu_enter_frame(unsigned lr, quad sp) {
    if (lr != 28 || (sp>>96) != 0x3e0) __builtin_trap();
    mask = 0;
}
void neverd_spu_call_word(unsigned slot, unsigned value) {
    if (slot >= 20 && slot < 24) {
        if (value != (slot == 20 ? 0x40013+4*calls : 0)) __builtin_trap();
    } else if (slot < 12 || slot >= 16 ||
               value != (calls ? 37 : slot-1)) __builtin_trap();
    if (mask & (1u<<slot)) __builtin_trap();
    mask |= 1u<<slot;
}
unsigned neverd_spu_call_indirect(unsigned pc) {
    if (pc != 16+4*calls || mask != 0xf0f000 || calls >= 2) __builtin_trap();
    ++calls;
    return 99;
}
void neverd_spu_leave_frame(void) {}
int main(void) { return loop_device() != 0 || calls != 2; }
)c");
  }
}

TEST(SPUImage, ConditionalCallbackKeepsTheEarlierScalarArgument) {
  ImageFile File;
  File.instructions(
      {// brz $4,join; il $3,23; join: lqa $5,0x380; bisl $0,$5
       0x24004080, 0x24ff8081, 0x1cf80081, 0x20000104, 0x40800b83, 0x30807005,
       0x35200280, 0x1c01c183, 0x3400c080, 0x1c080081, 0x35000000,
       // ori $3,$4,0 copies the preferred argument and three device words.
       0x24004080, 0x24ff8081, 0x1cf80081, 0x04000203, 0x30807005, 0x35200280,
       0x1c01c183, 0x3400c080, 0x1c080081, 0x35000000});
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  addFunction(*Image, 0, 44, "apply_select");
  addFunction(*Image, 44, 40, "apply_copy");
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PipelineOptions Options;
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Context;
    auto R = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 2u);
    for (const auto &F : R.MedFuncs)
      ASSERT_EQ(F.Params.size(), 2u);
    checkSource(*Image, R, LLVM, R"c(
typedef unsigned __int128 quad;
static unsigned a,b,copy,mask;
quad neverd_spu_entry_register(unsigned r) {
    if (r == 1) return (quad)0x410 << 96;
    if (r == 0) return 0;
    if (r != (copy ? 4 : 3)) __builtin_trap();
    return ((quad)99<<96) | ((quad)1<<64) | ((quad)2<<32) | 3;
}
void neverd_spu_stq(unsigned addr, quad value) {}
quad neverd_spu_lq(unsigned addr) { return addr==0x380 ? (quad)0x43<<96 : 0; }
void neverd_spu_enter_frame(unsigned lr,quad sp) { mask=0; }
void neverd_spu_call_word(unsigned slot,unsigned value) {
    unsigned lane=slot%4, wanted;
    if (slot>=12 && slot<16)
        wanted=copy ? (lane ? lane : b) : b ? 23 : lane ? lane : a;
    else if (slot==16) wanted=b;
    else if (slot>=20 && slot<24) wanted=lane ? 0 : 0x43;
    else __builtin_trap();
    if (value!=wanted || (mask & (1u<<slot))) __builtin_trap();
    mask |= 1u<<slot;
}
unsigned neverd_spu_call_indirect(unsigned pc) {
    if (pc!=0x40 || mask!=0xf1f000) __builtin_trap();
    return 17;
}
void neverd_spu_leave_frame(void) {}
int main(void) {
    a=41;
    for (b=0;b<2;++b) {
        copy=0;
        if (apply_select(a,b)!=24) return 1;
        copy=1;
        if (apply_copy(a,b)!=24) return 2;
    }
    return 0;
}
)c");
  }
}

TEST(SPUImage, SkippingAnEventCallKeepsTheIncomingResultWord) {
  ImageFile File;
  // Save link and stack. bisled $0,$4 can leave $3 unchanged.
  // ai $3,$3,7 must see either that input or the call result.
  File.instructions({0x24004080, 0x24ff8081, 0x1cf80081, 0x35600200, 0x1c01c183,
                     0x3400c080, 0x1c080081, 0x35000000});
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  addFunction(*Image, 0, 32, "on_event");
  PipelineOptions Options;
  Options.SourceProjection = true;
  Options.EmitDumpOutput = false;
  llvm::LLVMContext Context;
  auto R = Pipeline().run(*Image, Context, Options);
  ASSERT_TRUE(R.Success) << R.Error;
  ASSERT_EQ(R.MedFuncs.size(), 1u);
  bool Event = false, Frame = false, Joined = false;
  for (const auto &B : R.MedFuncs.front().Blocks) {
    Joined |= B.Preds.size() == 2 && !B.Phis.empty();
    for (const auto &Op : B.Ops) {
      if (Op.Dead || Op.Opcode != NdOp::INTRINSIC || !Op.NumInputs ||
          !Op.Inputs[0].isConst())
        continue;
      const auto Id = static_cast<Intrinsic>(Op.Inputs[0].ConstVal);
      if (Id == Intrinsic::SPUExternalEvent) {
        EXPECT_EQ(B.Succs.size(), 2u);
        Event = true;
      }
      if (Id == Intrinsic::SPUEnterFrame) {
        EXPECT_EQ(B.Role, MedBlockRole::PredicatedEffect);
        Frame = true;
      }
    }
  }
  EXPECT_TRUE(Event);
  EXPECT_TRUE(Frame);
  EXPECT_TRUE(Joined);
}

TEST(SPUImage, AForwardedLinkSaveCanStillBeUsedAsData) {
  ImageFile File;
  File.instructions({// stqd $0,16($1); lqd $3,16($1); orx $3,$3; bi $0.
                     0x24004080, 0x34004083, 0x3e000183, 0x35000000,
                     // Reload only for control flow. No entry value is needed.
                     0x24004080, 0x34004080, 0x35000000});
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  addFunction(*Image, 0, 16, "saved_link");
  addFunction(*Image, 16, 12, "restored_link");
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PipelineOptions Options;
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Context;
    auto R = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 2u);
    checkSource(*Image, R, LLVM, R"c(
static unsigned reads;
unsigned __int128 neverd_spu_entry_register(unsigned r) {
    if (r) __builtin_trap();
    ++reads;
    return ((unsigned __int128)0x10204080 << 96) |
           ((unsigned __int128)0x100 << 64) | 0x200000004ull;
}
int main(void) {
    restored_link();
    if (reads) return 1;
    return saved_link() != 0x10204186 || reads != 1;
}
)c");
  }
}

TEST(SPUImage, OnlyWellFormedRegisterEffectsCanPreserveArgumentSetup) {
  auto Id = [](Intrinsic I) {
    return MedVar::makeConst(static_cast<uint64_t>(I), sizeof(Intrinsic));
  };
  MedOp Mode;
  Mode.Opcode = NdOp::INTRINSIC;
  Mode.addInput(Id(Intrinsic::SPUSetInterrupts));
  Mode.addInput(MedVar::makeConst(1, 4));
  EXPECT_FALSE(endsCallArgumentSetup(Mode, /*RegistersOnly=*/true));
  Mode.Inputs[1].ConstVal = 3;
  EXPECT_TRUE(endsCallArgumentSetup(Mode, /*RegistersOnly=*/true));
  Mode.Inputs[0] = Id(Intrinsic::SPUInterruptReturn);
  Mode.Inputs[1].ConstVal = 1;
  EXPECT_TRUE(endsCallArgumentSetup(Mode, /*RegistersOnly=*/true));

  MedOp Store;
  Store.Opcode = NdOp::INTRINSIC;
  Store.addInput(Id(Intrinsic::SPUStoreQuadword));
  Store.addInput(MedVar::makeConst(0, 4));
  MedVar Value;
  Value.Size = 16;
  Value.Kind = MedVar::Temp;
  Value.TheArch = Arch::SPU;
  Store.addInput(Value);
  EXPECT_FALSE(endsCallArgumentSetup(Store, /*RegistersOnly=*/true));
  EXPECT_TRUE(endsCallStackSetup(Store));
  Store.DoesNotReturn = true;
  EXPECT_TRUE(endsCallArgumentSetup(Store, /*RegistersOnly=*/true));
  Store.DoesNotReturn = false;
  Store.Inputs[1].ConstVal = 1;
  EXPECT_TRUE(endsCallArgumentSetup(Store, /*RegistersOnly=*/true));
}

TEST(SPUImage, IncomingAndPreparedWordsReachAFrameReadingCallee) {
  ImageFile File;
  File.instructions({// use_link adds the preferred word of the incoming link.
                     0x18000183, 0x35000000,
                     // Forward the parameter through bisle $0,$4.
                     0x24004080, 0x24ff8081, 0x1cf80081, 0x42000004, 0x35240200,
                     0x1c01c183, 0x3400c080, 0x1c080081, 0x35000000,
                     // il $3,37 before bisld $0,$4.
                     0x24004080, 0x24ff8081, 0x1cf80081, 0x40801283, 0x42000004,
                     0x35280200, 0x1c01c183, 0x3400c080, 0x1c080081,
                     0x35000000});
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  addFunction(*Image, 0, 8, "use_link");
  addFunction(*Image, 8, 36, "framed");
  addFunction(*Image, 44, 40, "framed_imm");
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PipelineOptions Options;
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Context;
    auto R = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 3u);
    checkSource(*Image, R, LLVM, R"c(
typedef unsigned __int128 quad;
static unsigned trace, link;
quad neverd_spu_entry_register(unsigned r) {
    if (r > 1) __builtin_trap();
    return (quad)(r ? 0x400 : link) << 96;
}
void neverd_spu_stq(unsigned a, quad v) {
    if ((trace == 0 && (a != 0x410 || v != 0)) ||
        (trace == 1 && (a != 0x3e0 || v != (quad)0x400 << 96)))
        __builtin_trap();
    ++trace;
}
void neverd_spu_set_interrupts(unsigned mode) {
    if (trace != 2 || (mode != 1 && mode != 2)) __builtin_trap();
    trace += mode;
}
void neverd_spu_enter_frame(unsigned pc, quad sp) {
    if ((trace == 3 && pc != 28) || (trace == 4 && pc != 68) ||
        (trace != 3 && trace != 4) || (sp >> 96) != 0x3e0) __builtin_trap();
    link = pc;
    trace = 5;
}
void neverd_spu_leave_frame(void) {
    if (trace != 5) __builtin_trap();
    link = 0;
    ++trace;
}
quad neverd_spu_lq(unsigned a) {
    if (trace != 6 || a != 0x410) __builtin_trap();
    ++trace;
    return 0;
}
int main(void) {
    if ((unsigned)framed(0xfffffff0u) != 0xfffffff0u + 28 + 7 || trace != 7)
        return 1;
    trace = 0;
    if (framed_imm() != 37 + 68 + 7 || trace != 7) return 2;
    return 0;
}
)c");
  }
}

TEST(SPUImage, TheCalleeSeesTheAdjustedStackAndTheCallerRecoversItsOwn) {
  ImageFile File;
  File.instructions({// consume reads the back chain through its incoming r1.
                     0x34000083, 0x35000000,
                     // Save link and r1, adjust all four words by -32, call
                     // consume, increment the result and restore the frame.
                     0x24004080, 0x24ff8081, 0x1cf80081, 0x337ffd80, 0x1c004183,
                     0x3400c080, 0x1c080081, 0x35000000,
                     // The callee can read the link without touching memory.
                     0x3e000003, 0x35000000, // orx $3,$0; bi $0
                     0x24004080, 0x24ff8081, 0x1cf80081, 0x337ffd80, 0x1c004183,
                     0x3400c080, 0x1c080081, 0x35000000, 0x08200003,
                     0x35000000,               // or $3,$0,$0; bi $0
                     0x08204083, 0x35000000}); // or $3,$1,$1; bi $0
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  addFunction(*Image, 0, 8, "consume");
  addFunction(*Image, 8, 32, "caller");
  addFunction(*Image, 40, 8, "link_words");
  addFunction(*Image, 48, 32, "link_caller");
  addFunction(*Image, 80, 8, "link_word");
  addFunction(*Image, 88, 8, "stack_word");
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PipelineOptions Options;
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Context;
    auto R = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 6u);
    checkSource(*Image, R, LLVM, R"c(
typedef unsigned __int128 quad;
static quad cells[16384], entry[2], saved[2];
static unsigned depth, trace;
unsigned neverd_spu_sp(void) { return entry[1] >> 96; }
quad neverd_spu_entry_register(unsigned r) {
    if (r > 1) __builtin_trap();
    return entry[r];
}
quad neverd_spu_lq(unsigned a) {
    if (a & ~0x3fff0u) __builtin_trap();
    trace = 10 * trace + 1;
    return cells[a >> 4];
}
void neverd_spu_stq(unsigned a, quad v) {
    if (a & ~0x3fff0u) __builtin_trap();
    trace = 10 * trace + 2;
    cells[a >> 4] = v;
}
void neverd_spu_enter_frame(unsigned link, quad stack) {
    if (depth || (link != 24 && link != 64)) __builtin_trap();
    for (unsigned k = 0; k < 128; k += 32)
        if ((unsigned)(stack >> k) != (unsigned)(entry[1] >> k) - 32u)
            __builtin_trap();
    saved[0] = entry[0]; saved[1] = entry[1];
    entry[0] = (quad)link << 96; entry[1] = stack;
    depth = 1; trace = 10 * trace + 3;
}
void neverd_spu_leave_frame(void) {
    if (!depth) __builtin_trap();
    entry[0] = saved[0]; entry[1] = saved[1];
    depth = 0; trace = 10 * trace + 4;
}
int main(void) {
    quad lr = ((quad)0x3818 << 96) | 0xff;
    for (unsigned sp = 0; sp < 0x40000; sp += 16) {
        quad stack = ((quad)sp << 96) | ((quad)7 << 64) | 0xfeedfaceu;
        entry[0] = lr; entry[1] = stack; trace = 0;
        cells[sp >> 4] = ~stack;
        if ((unsigned)caller() != sp + 1 || depth || trace != 223141 ||
            entry[0] != lr || entry[1] != stack ||
            cells[((sp + 16) & 0x3fff0) >> 4] != lr ||
            cells[((sp - 32) & 0x3fff0) >> 4] != stack) return 1;
        trace = 0;
        if (link_caller() != 65 || depth || trace != 22341 ||
            link_word() != 0x3818 || link_words() != 0x38ff ||
            (unsigned)stack_word() != sp) return 2;
    }
    return 0;
}
)c");
  }
}

TEST(SPUImage, FrameProofIsBoundedByBothHeadersAndTheLocalStore) {
  EXPECT_TRUE(spu::inFrame(-48, 48));
  EXPECT_TRUE(spu::inFrame(16, 48));
  EXPECT_FALSE(spu::inFrame(-64, 48));
  EXPECT_FALSE(spu::inFrame(-1, 48));
  EXPECT_FALSE(spu::inFrame(32, 48));
  EXPECT_FALSE(spu::inFrame(0, 49));
  EXPECT_FALSE(spu::inFrame(0, spu::kLocalStoreBytes));
  EXPECT_FALSE(spu::inFrame(0, -16));
}

TEST(SPUImage, ReductionAndPermutationReadAllRequiredArgumentWords) {
  ImageFile File;
  const uint32_t Code[] = {
      0x3e000183, 0x35000000,             // orx $3,$3; bi $0
      0x3f810183, 0x35000000,             // rotqbyi $3,$3,4; bi $0
      0x3e000205, 0x18014183, 0x35000000, // orx $5,$4; a $3,$3,$5; bi $0
      0x18010183, 0x3e000183, 0x35000000, // a $3,$3,$4; orx $3,$3; bi $0
      // orx $12,$4 is dead. Keep r4 only where r5 is an argument.
      0x3e00020c, 0x1c004183, 0x35000000, // ai $3,$3,1; bi $0
      0x3e00020c, 0x3e000183, 0x35000000, // orx $3,$3; bi $0
      0x3e00020c, 0x18014183, 0x35000000  // a $3,$3,$5; bi $0
  };
  File.instructions(Code);
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  addFunction(*Image, 0, 8, "reduce_words");
  addFunction(*Image, 8, 8, "second_word");
  addFunction(*Image, 16, 12, "mixed");
  addFunction(*Image, 28, 12, "sum_words");
  addFunction(*Image, 40, 12, "discarded");
  addFunction(*Image, 52, 12, "discarded_packed");
  addFunction(*Image, 64, 12, "gap");
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PipelineOptions Options;
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Context;
    auto R = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 7u);
    for (const auto &F : R.MedFuncs) {
      const unsigned Count = F.Name == "gap"                              ? 3u
                             : F.Name == "mixed" || F.Name == "sum_words" ? 2u
                                                                          : 1u;
      ASSERT_EQ(F.Params.size(), Count) << F.Name;
      ASSERT_EQ(F.TypedParams.size(), Count) << F.Name;
      ASSERT_TRUE(F.ReturnType);
      EXPECT_EQ(F.ReturnType->Size, spu::kWordBytes) << F.Name;
      for (unsigned I = 0; I < F.Params.size(); ++I) {
        const bool Scalar = F.Name == "gap" || F.Name == "discarded" ||
                            (F.Name == "mixed" && !I);
        EXPECT_EQ(F.Params[I].Size,
                  Scalar ? spu::kWordBytes : spu::kQuadwordBytes)
            << F.Name;
      }
    }
    checkSource(*Image, R, LLVM, R"c(
int main(void) {
    for(unsigned i=0;i<4;++i) {
        uint32_t v = 0x83070011u + i;
        unsigned __int128 arg = (unsigned __int128)v << ((3-i)*32);
        if ((uint32_t)reduce_words(arg) != v ||
            (uint32_t)second_word(arg) != (i==1?v:0) ||
            (uint32_t)mixed(19,arg) != v+19 ||
            (uint32_t)discarded(v) != v+1 ||
            (uint32_t)discarded_packed(arg) != v ||
            (uint32_t)gap(v,v+1,19) != v+19 ||
            (uint32_t)sum_words(arg, arg) != v+v ||
            (uint32_t)sum_words(arg, (unsigned __int128)(0u-v)<<((3-i)*32)) != 0)
            return 1;
    }
    return 0;
}
)c");
  }
}

TEST(SPUImage, InsertionsExposeOnlyTheWordsReadByTheSource) {
  ImageFile File;
  const uint32_t Code[] = {
      // il $5,0; cwd $6,0($4); shufb $3,$3,$5,$6; bi $0
      0x40800005, 0x3ec00206, 0xb0614186, 0x35000000,
      // il $5,0; cdd $6,0($4); shufb $3,$3,$5,$6; orx $3,$3; bi $0
      0x40800005, 0x3ee00206, 0xb0614186, 0x3e000183, 0x35000000};
  File.instructions(Code);
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  auto First = Symbol::makeFunc(0, 16);
  First.Name = "inserted";
  Image->Symbols.push_back(std::move(First));
  auto Second = Symbol::makeFunc(16, 20);
  Second.Name = "two_words";
  Image->Symbols.push_back(std::move(Second));
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PipelineOptions Options;
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Context;
    auto R = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 2u);
    for (const auto &F : R.MedFuncs) {
      ASSERT_EQ(F.Params.size(), 2u) << F.Name;
      EXPECT_EQ(F.Params[0].Size,
                F.Entry ? spu::kQuadwordBytes : spu::kWordBytes)
          << F.Name;
      EXPECT_EQ(F.Params[1].Size, spu::kWordBytes) << F.Name;
    }
    checkSource(*Image, R, LLVM, R"c(
int main(void) {
    unsigned __int128 pair = ((unsigned __int128)0x10608420u << 96) |
                             ((unsigned __int128)0x80010004u << 64) | 0xffffffffu;
    for (unsigned i = 0; i < 32; ++i)
        if ((uint32_t)inserted(0x82100408u, i) != ((i & 12) ? 0 : 0x82100408u) ||
            (uint32_t)two_words(pair, i) != 0x90618424u)
            return 1;
    return 0;
}
)c");
  }
}

TEST(SPUImage, BranchesAndLoopsReturnWordsFromPackedArguments) {
  ImageFile File;
  File.instructions({// brz $3,other; rotqbyi $3,$4,4; br join
                     // other: rotqbyi $3,$5,8; join: ai $3,$3,-5; bi $0
                     0x20000183, 0x3f810203, 0x32000100, 0x3f820283, 0x1cfec183,
                     0x35000000,
                     // andi $3,$3,7; brz $3,done
                     // loop: rotqbyi $4,$4,4; ai $3,$3,-1; brnz $3,loop
                     // done: ori $3,$4,0; bi $0
                     0x1401c183, 0x20000203, 0x3f810204, 0x1cffc183, 0x217fff03,
                     0x04000203, 0x35000000,
                     // biz $4,$0; rotqbyi $3,$3,4; bi $0
                     0x25000004, 0x3f810183, 0x35000000});
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  addFunction(*Image, 0, 24, "merge_words");
  addFunction(*Image, 24, 28, "rotate_words");
  addFunction(*Image, 52, 12, "guard_word");
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PipelineOptions Options;
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Context;
    auto R = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 3u);
    for (const auto &F : R.MedFuncs) {
      ASSERT_EQ(F.Params.size(), F.Name == "merge_words" ? 3u : 2u) << F.Name;
      for (unsigned I = 0; I < F.Params.size(); ++I) {
        const bool Packed = F.Name == "guard_word" ? I == 0 : I != 0;
        EXPECT_EQ(F.Params[I].Size,
                  Packed ? spu::kQuadwordBytes : spu::kWordBytes)
            << F.Name;
      }
    }
    checkSource(*Image, R, LLVM, R"c(
int main(void) {
    typedef unsigned __int128 quad;
    quad a = (quad)0xaaff3300u << 96 | (quad)0x80000001u << 64 |
             (quad)0x23456789u << 32 | 0x12345678u;
    quad b = (quad)9 << 32;
    for (unsigned i = 0; i != 16; ++i) {
        uint32_t r = a >> (32 * (3 - (i & 3)));
        if ((uint32_t)merge_words(i,a,b) != (i ? 0x7ffffffcu : 4u) ||
            (uint32_t)rotate_words(i,a) != r ||
            (uint32_t)guard_word(a,i) != (i ? 0x80000001u : 0xaaff3300u))
            return 1;
    }
    return 0;
}
)c");
  }
}

TEST(SPUImage, DoubleArithmeticKeepsFullArgumentsAndOrderedStatusEffects) {
  ImageFile File;
  File.instructions({// dfm $3,$3,$4; bi $0
                     0x59c10183, 0x35000000,
                     // dfnms $3,$4,$5; bi $0
                     0x6bc14203, 0x35000000,
                     // dfma $3,$4,$5; il $3,42; bi $0
                     0x6b814203, 0x40801503, 0x35000000,
                     // fesd $3,$3; frds $3,$3; bi $0
                     0x77000183, 0x77200183, 0x35000000,
                     // frds $3,$3; fscrrd $3; orx $3,$3; bi $0
                     0x77200183, 0x73000003, 0x3e000183, 0x35000000});
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  addFunction(*Image, 0, 8, "product");
  addFunction(*Image, 8, 8, "subtract_product");
  addFunction(*Image, 16, 12, "discard_product");
  addFunction(*Image, 28, 12, "round_trip");
  addFunction(*Image, 40, 16, "round_flags");
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PipelineOptions Options;
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Context;
    auto R = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 5u);
    for (const auto &F : R.MedFuncs) {
      const bool Fused =
          F.Name == "subtract_product" || F.Name == "discard_product";
      ASSERT_EQ(F.Params.size(), Fused                 ? 3u
                                 : F.Name == "product" ? 2u
                                                       : 1u)
          << F.Name;
      for (const auto &Param : F.Params)
        EXPECT_EQ(Param.Size, spu::kQuadwordBytes) << F.Name;
    }
    checkSource(*Image, R, LLVM, R"c(
typedef unsigned __int128 quad;
static unsigned trace;
static quad left, right, accumulator, status;
quad neverd_spu_dfm(quad a, quad b) {
    trace = 1;
    return a == left && b == right ? b : 0;
}
quad neverd_spu_dfnms(quad a, quad b, quad c) {
    trace = 2;
    return a == left && b == right && c == accumulator ? c : 0;
}
quad neverd_spu_dfma(quad a, quad b, quad c) {
    trace = a == left && b == right && c == accumulator ? 3 : 4;
    return a;
}
quad neverd_spu_fscrrd(void) { trace = trace * 10 + 5; return status; }
void neverd_spu_raise_fpscr(quad mask) { trace = trace * 10 + 6; status |= mask; }
int main(void) {
    left = (quad)7 << 96 | (quad)9 << 32 | 1;
    right = (quad)19 << 96 | (quad)11 << 64 | 2;
    accumulator = (quad)23 << 96 | (quad)13 << 32 | 3;
    if (product(left, right) != 19 || trace != 1)
        return 1;
    if (subtract_product(accumulator, left, right) != 23 || trace != 2)
        return 2;
    if (discard_product(accumulator, left, right) != 42 || trace != 3)
        return 3;
    trace = 0;
    quad singles = (quad)0x3f800005 << 96 | (quad)0x80000001u << 32;
    if (round_trip(singles) != 0x3f800005 || trace != 656 ||
        status != (quad)0x100 << 32)
        return 4;
    trace = 0;
    quad doubles = (quad)0x3ff00000 << 96 | (quad)1 << 64 | 0x7ff0000000000001ULL;
    if (round_flags(doubles) != 0xf00 || trace != 565 ||
        status != ((quad)0x800 << 64 | (quad)0x700 << 32))
        return 5;
    return 0;
}
)c");
  }
}

TEST(SPUImage, SourceKeepsChannelOrderStatusAndStopBoundaries) {
  ImageFile File;
  File.instructions({// rdch $3,$ch29; wrch $ch28,$3; rchcnt $3,$ch24; bi $0
                     0x01a00e83, 0x21a00e03, 0x01e00c03, 0x35000000,
                     // rdch $3,$ch29; il $3,37; bi $0
                     0x01a00e83, 0x40801283, 0x35000000,
                     // fscrwr $5,$3; fscrrd $3; bi $0
                     0x77400185, 0x73000003, 0x35000000,
                     // csflt $3,$3,127; fscrrd $3; orx $3,$3; bi $0
                     0x76870183, 0x73000003, 0x3e000183, 0x35000000,
                     // rchcnt $4,$ch24; rchcnt $3,$ch24; a $3,$3,$4; bi $0
                     0x01e00c04, 0x01e00c03, 0x18010183, 0x35000000,
                     // wrch $ch126,$3; stop 0x102; invalid encoding
                     0x21a03f03, 0x00000102, 0x01a04000});
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  addFunction(*Image, 0, 16, "forward_event");
  addFunction(*Image, 16, 12, "discard_event");
  addFunction(*Image, 28, 12, "replace_status");
  addFunction(*Image, 40, 16, "update_status");
  addFunction(*Image, 56, 16, "check_twice");
  addFunction(*Image, 72, 12, "send_and_stop");
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PipelineOptions Options;
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Context;
    auto R = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 6u);
    for (const auto &F : R.MedFuncs) {
      const bool Packed = F.Name == "replace_status" ||
                          F.Name == "update_status" ||
                          F.Name == "send_and_stop";
      ASSERT_EQ(F.Params.size(), Packed ? 1u : 0u) << F.Name;
      if (Packed)
        EXPECT_EQ(F.Params.front().Size, spu::kQuadwordBytes) << F.Name;
    }
    checkSource(*Image, R, LLVM, R"c(
#include <setjmp.h>
typedef unsigned __int128 quad;
static jmp_buf stopped;
static unsigned count, path, signal_code;
static quad event, saved, status;
quad neverd_spu_rdch(unsigned channel) {
    path = path * 10 + (channel == 29 ? 1 : 9);
    return event;
}
void neverd_spu_wrch(unsigned channel, quad value) {
    path = path * 10 + (channel == 28 ? 2 : channel == 126 ? 4 : 9);
    saved = value;
}
unsigned neverd_spu_rchcnt(unsigned channel) {
    path = path * 10 + (channel == 24 ? 3 : 9);
    return ++count;
}
quad neverd_spu_fscrrd(void) { return status; }
void neverd_spu_fscrwr(quad value) { status = value; }
void neverd_spu_raise_fpscr(quad value) { status |= value; }
_Noreturn void neverd_spu_stop(unsigned code) {
    signal_code = code;
    longjmp(stopped, 1);
}
int main(void) {
    event = (quad)0xf1234567u << 96 | (quad)0x33333333u << 32 | 5;
    if (forward_event() != 1 || path != 123 ||
        saved != (quad)0xf1234567u << 96)
        return 1;
    if (discard_event() != 37 || path != 1231)
        return 2;
    if (check_twice() != 5 || path != 123133)
        return 3;
    if (replace_status(event) != (0xf1234567u & 0xf07u))
        return 4;
    status = (quad)0x400 << 96;
    if (update_status((quad)1 << 32) != 0x403 ||
        status != ((quad)0x400 << 96 | (quad)3 << 32))
        return 5;
    saved = 0;
    if (!setjmp(stopped)) {
        send_and_stop(event);
        return 6;
    }
    if (signal_code != 0x102 || saved != event || path != 1231334)
        return 7;
    return 0;
}
)c");
  }
}

bool hasDynamicTransferAt(const LowFunc &F, va_t At) {
  // A final indirect branch can already be an indirect tail call.
  for (const auto &Block : F.Blocks)
    for (const auto &Op : Block.Ops)
      if (Op.Addr == At &&
          (Op.Opcode == NdOp::INDIR_BR || Op.Opcode == NdOp::INDIR_CALL) &&
          Op.NumInputs && !Op.Inputs[0].isConst())
        return true;
  return false;
}

TEST(SPUImage, IndirectBranchesRequireACompleteLocalProof) {
  // il $4,0; ai $4,$4,19; bi $4; <unreachable>; bi $0
  ImageFile File;
  File.instructions(
      {0x40800004, 0x1c04c204, 0x35000200, 0xffffffff, 0x35000000});
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  addFunction(*Image, 0, 20, "local");
  Decoder D;
  ASSERT_TRUE(D.init(*Image));
  auto F = CFGBuilder().build(*Image, D, 0, "local");
  ASSERT_TRUE(F.hasCompleteLiftCoverage());
  ASSERT_EQ(F.Blocks.size(), 2u);
  EXPECT_EQ(F.Blocks.back().StartAddr, 16u);
  ASSERT_FALSE(F.Blocks.back().Ops.empty());
  EXPECT_EQ(F.Blocks.back().Ops.back().Opcode, NdOp::RETURN);

  // Truncate the file inside the destination instruction. Reading zeroes
  // from the segment's in-memory extent must not manufacture a STOP.
  Image->Segments.front().FileSz = 17;
  auto Short = CFGBuilder().build(*Image, D, 0, "local");
  ASSERT_EQ(Short.Blocks.size(), 1u);
  EXPECT_TRUE(hasDynamicTransferAt(Short, 8));
}

TEST(SPUImage, AClobberedLocalAddressDoesNotAddAnEdge) {
  // ila $4,19; <clobber>; bi $4; <unreachable>; bi $0; bi $0
  // Clobbers are ai $4,$3,0, lqa $4,128 and brsl $0,.+16 respectively.
  for (uint32_t Clobber : {0x1c000184, 0x30801004, 0x33000200}) {
    SCOPED_TRACE(Clobber);
    ImageFile File;
    File.instructions(
        {0x42000984, Clobber, 0x35000200, 0xffffffff, 0x35000000, 0x35000000});
    llvm::support::endian::write32be(File.Data.data(), 16);
    auto Image = ELFLoader().loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    addFunction(*Image, 0, 20, "indirect");
    addFunction(*Image, 20, 4, "callee");
    Decoder D;
    ASSERT_TRUE(D.init(*Image));
    auto F = CFGBuilder().build(*Image, D, 0, "indirect");
    ASSERT_TRUE(F.hasCompleteLiftCoverage());
    for (const auto &Block : F.Blocks)
      EXPECT_NE(Block.StartAddr, 16u);
    EXPECT_TRUE(hasDynamicTransferAt(F, 8));
  }
}

TEST(SPUImage, EventDispatchKeepsBothLocalSuccessors) {
  // ila $4,19; bislede $4,$4; ai $3,$3,9; bi $0
  // at 16: ai $3,$3,-17; bi $0. The event reads the old $4.
  ImageFile File;
  File.instructions(
      {0x42000984, 0x35640204, 0x1c024183, 0x35000000, 0x1cfbc183, 0x35000000});
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  addFunction(*Image, 0, 24, "dispatch");
  Decoder D;
  ASSERT_TRUE(D.init(*Image));
  auto F = CFGBuilder().build(*Image, D, 0, "dispatch");
  ASSERT_TRUE(F.hasCompleteLiftCoverage());
  std::set<va_t> Starts;
  for (const auto &Block : F.Blocks)
    Starts.insert(Block.StartAddr);
  ASSERT_TRUE(Starts.count(8));
  ASSERT_TRUE(Starts.count(16));
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PipelineOptions Options;
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Context;
    auto R = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 1u);
    checkSource(*Image, R, LLVM, R"c(
static unsigned pending, reads, mode;
unsigned neverd_spu_external_event(void) {
    reads++;
    return pending;
}
void neverd_spu_set_interrupts(unsigned value) { mode = mode * 10 + value; }
int main(void) {
    if (dispatch(25) != 34 || mode || reads != 1)
        return 1;
    pending = 0x80000000;
    if (dispatch(25) != 8 || mode != 1 || reads != 2)
        return 2;
    return 0;
}
)c");
  }
}

TEST(SPUImage, TailRecoveryPreservesInterruptAndLinkWrites) {
  // bie $4, bid $3, bisld $3,$3, bisle $5,$3, brsl $3,8.
  // A link outside $0 is an explicit register definition.
  struct Case {
    uint32_t Word;
    unsigned Interrupt, Link;
  };
  constexpr Case Cases[] = {{0x35040200, 1, 0},
                            {0x35080180, 2, 0},
                            {0x35280183, 2, 3},
                            {0x35240185, 1, 5},
                            {0x33000103, 0, 3}};
  for (auto [Word, Interrupt, Reg] : Cases) {
    SCOPED_TRACE(Word);
    ImageFile File;
    File.instructions({Word, 0x35000000, 0x35000000});
    auto Image = ELFLoader().loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    Decoder D;
    ASSERT_TRUE(D.init(*Image));
    const std::set<va_t> Entries{0, 8};
    CFGBuilder Builder;
    Builder.setKnownFuncEntries(&Entries);
    const auto F = Builder.build(*Image, D, 0, "forward");
    ASSERT_TRUE(F.hasCompleteLiftCoverage());
    ASSERT_EQ(F.Blocks.size(), 1u);
    bool Transfer = false;
    unsigned Mode = 0, Writes = 0;
    for (const auto &Op : F.Blocks.front().Ops) {
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
          Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::INDIR_BR) {
        Transfer = true;
        break;
      }
      if (Op.Opcode == NdOp::INTRINSIC) {
        ASSERT_EQ(Op.NumInputs, 2u);
        EXPECT_EQ(Mode, 0u);
        Mode = Op.Inputs[1].Offset;
      }
      if (Op.Opcode == NdOp::COPY && Op.Output.isReg() && Reg) {
        ASSERT_LT(Writes, 4u);
        EXPECT_EQ(Op.Output.Offset, spu::word(Reg, Writes));
        EXPECT_TRUE(Op.Inputs[0].isConst());
        EXPECT_EQ(Op.Inputs[0].Offset, Writes ? 0u : 4u);
        ++Writes;
      }
    }
    EXPECT_TRUE(Transfer);
    EXPECT_EQ(Mode, Interrupt);
    EXPECT_EQ(Writes, Reg ? 4u : 0u);
  }
}

TEST(SPUImage, InterruptReturnDelegatesTheTransferAndModeTogether) {
  ImageFile File;
  File.instructions({0x35400200, 0x35440380, 0x35480300, 0x01a04000});
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  addFunction(*Image, 0, 4, "resume");
  addFunction(*Image, 4, 4, "enable_then_resume");
  addFunction(*Image, 8, 8, "disable_then_resume");
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PipelineOptions Options;
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Context;
    auto R = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 3u);
    checkSource(*Image, R, LLVM, R"c(
#include <setjmp.h>
static jmp_buf target;
static unsigned trace = 1;
_Noreturn void neverd_spu_iret(unsigned mode) {
    trace = trace * 10 + mode;
    longjmp(target, 1);
}
int main(void) {
    if (!setjmp(target))
        resume();
    if (!setjmp(target))
        enable_then_resume();
    if (!setjmp(target))
        disable_then_resume();
    return trace == 1012 ? 0 : 1;
}
)c");
  }
}

TEST(SPUImage, InterruptStateFollowsOnlyTheSelectedReturn) {
  ImageFile File;
  // bize $3,$0; ai $3,$4,9; bid $0
  File.instructions({0x25040003, 0x1c024203, 0x35080000});
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  addFunction(*Image, 0, 12, "choose");
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PipelineOptions Options;
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Context;
    auto R = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 1u);
    checkSource(*Image, R, LLVM, R"c(
static unsigned trace;
void neverd_spu_set_interrupts(unsigned mode) { trace = trace * 10 + mode; }
int main(void) {
  if (choose(0, 55) != 0 || trace != 1)
    return 1;
  if (choose(0x10000, 5) != 14 || trace != 12)
    return 2;
  return 0;
}
)c");
  }
}

TEST(SPUImage, ConditionalHaltsKeepTheFallthroughAndTheOldTarget) {
  ImageFile File;
  File.instructions({// heq $3,$3,$4; ai $3,$3,9; bi $0
                     0x7b010183, 0x1c024183, 0x35000000,
                     // hgti $3,$3,0; ai $3,$3,9; bi $0
                     0x4f000183, 0x1c024183, 0x35000000,
                     // hlgti $3,$3,-2; ai $3,$3,9; bi $0
                     0x5fff8183, 0x1c024183, 0x35000000});
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  addFunction(*Image, 0, 12, "on_equal");
  addFunction(*Image, 12, 12, "on_positive");
  addFunction(*Image, 24, 12, "on_max");
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PipelineOptions Options;
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Context;
    auto R = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 3u);
    checkSource(*Image, R, LLVM, R"c(
#include <setjmp.h>
static jmp_buf stopped;
static unsigned halts;
void neverd_spu_halt_if(unsigned condition) {
    if (condition) {
        ++halts;
        longjmp(stopped, 1);
    }
}
int main(void) {
    if (on_equal(1, 2) != 10 || on_positive(-1) != 8 ||
        on_max(-2) != 7 || halts)
        return 1;
    if (!setjmp(stopped)) {
        on_equal(5, 5);
        return 2;
    }
    if (!setjmp(stopped)) {
        on_positive(4);
        return 3;
    }
    if (!setjmp(stopped)) {
        on_max(-1);
        return 4;
    }
    return halts == 3 ? 0 : 5;
}
)c");
  }
}

TEST(SPUImage, CellMailboxesTransferOnlyThePreferredWord) {
  ImageFile File;
  File.instructions({// wrch $ch28,$3; wrch $ch30,$4; il $3,42; bi $0
                     0x21a00e03, 0x21a00f04, 0x40801503, 0x35000000,
                     // rdch $3,$ch29; orx $3,$3; bi $0
                     0x01a00e83, 0x3e000183, 0x35000000,
                     // rdch $3,$ch127; orx $3,$3; bi $0
                     0x01a03f83, 0x3e000183, 0x35000000});
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
  addFunction(*Image, 0, 16, "send_mail");
  addFunction(*Image, 16, 12, "read_mail");
  addFunction(*Image, 28, 12, "read_other");
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    PipelineOptions Options;
    Options.LiftMode = LLVM;
    Options.SourceProjection = true;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Context;
    auto R = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_EQ(R.MedFuncs.size(), 3u);
    for (const auto &F : R.MedFuncs) {
      ASSERT_EQ(F.Params.size(), F.Name == "send_mail" ? 2u : 0u) << F.Name;
      for (const auto &P : F.Params)
        EXPECT_EQ(P.Size, spu::kWordBytes) << F.Name;
    }
    checkSource(*Image, R, LLVM, R"c(
typedef unsigned __int128 quad;
static unsigned path;
static quad first, second;
void neverd_spu_wrch(unsigned channel, quad value) {
    path = path * 10 + (channel == 28 ? 1 : channel == 30 ? 2 : 9);
    if (channel == 28) first = value;
    if (channel == 30) second = value;
}
quad neverd_spu_rdch(unsigned channel) {
    path = path * 10 + (channel == 29 ? 3 : channel == 127 ? 4 : 9);
    return (quad)0x81234560u << 96 | (quad)1 << 64 | (quad)2 << 32 | 4;
}
int main(void) {
    if (send_mail(0x80000001u, 0xabcdu) != 42 || path != 12 ||
        first != (quad)0x80000001u << 96 || second != (quad)0xabcdu << 96)
        return 1;
    if (read_mail() != 0x81234560u || path != 123)
        return 2;
    if (read_other() != 0x81234567u || path != 1234)
        return 3;
    return 0;
}
)c");
  }
}

TEST(SPUImage, MachineWordsAndKnownDirectCallsKeepTheirArgumentBindings) {
  for (bool Called : {false, true}) {
    SCOPED_TRACE(Called);
    auto File = Called ? scalarProgram() : ImageFile{};
    // Replace sum with orx $3,$3. In the complete program its callers
    // already pass ordinary words. In isolation request physical MedIR.
    llvm::support::endian::write32be(File.Text.data(), 0x3e000183);
    auto Image = Called ? loadScalarProgram(File)
                        : ELFLoader().loadBuffer(File.buffer());
    ASSERT_TRUE(bool(Image)) << llvm::toString(Image.takeError());
    PipelineOptions Options;
    if (!Called) {
      auto S = Symbol::makeFunc(0, 8);
      S.Name = "reduce";
      Image->Symbols.push_back(std::move(S));
    }
    Options.MedAnalysisOnly = !Called;
    Options.SourceProjection = Called;
    Options.EmitDumpOutput = false;
    llvm::LLVMContext Context;
    auto R = Pipeline().run(*Image, Context, Options);
    ASSERT_TRUE(R.Success) << R.Error;
    ASSERT_FALSE(R.MedFuncs.empty());
    bool Seen = false;
    for (const auto &F : R.MedFuncs) {
      if (F.Entry)
        continue;
      Seen = true;
      ASSERT_FALSE(F.Params.empty());
      EXPECT_EQ(F.Params.front().Size, spu::kWordBytes);
    }
    EXPECT_TRUE(Seen);
  }
}

TEST(SPUImage, AdjacentFinalizerAndImageIdentifierAreDistinct) {
  ImageFile File;
  File.Sections[4] = File.Sections[1];
  auto &Extra = File.Sections[4];
  Extra.sh_name = 23; // .fini
  Extra.sh_addr = 8;
  Extra.sh_offset = offsetof(ImageFile, Text) + 8;
  Extra.sh_size = 4;
  llvm::support::endian::write32be(File.Text.data() + 8, 0x35000000);
  auto Image = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(static_cast<bool>(Image)) << llvm::toString(Image.takeError());
  EXPECT_TRUE(Image->isCodeAddress(8));
  EXPECT_FALSE(Image->isCodeAddress(12));

  File.Text[8] = 0;
  File.Programs[0].p_filesz = 32;
  File.Programs[0].p_memsz = 32;
  Extra.sh_name = 29; // .SpuGUID
  Extra.sh_addr = 16;
  Extra.sh_offset = offsetof(ImageFile, Text) + 16;
  Extra.sh_size = 16;
  llvm::support::endian::write32be(File.Text.data() + 16, 0x35000000);
  auto WithID = ELFLoader().loadBuffer(File.buffer());
  ASSERT_TRUE(static_cast<bool>(WithID)) << llvm::toString(WithID.takeError());
  EXPECT_FALSE(WithID->isCodeAddress(16));
  EXPECT_NE(WithID->readVA(16, 16), nullptr);
  File.Header.e_entry = 16;
  auto BadEntry = ELFLoader().loadBuffer(File.buffer());
  EXPECT_FALSE(static_cast<bool>(BadEntry));
  if (!BadEntry)
    llvm::consumeError(BadEntry.takeError());
}

TEST(SPUImage, InspectionAndLoadingRejectUnsupportedLayouts) {
  const auto Reject = [](const char *Name, auto Change) {
    SCOPED_TRACE(Name);
    ImageFile File;
    Change(File);
    std::vector<LoadCandidate> Rows;
    ELFLoader::identify(File.buffer(), Rows);
    ASSERT_EQ(Rows.size(), 1u);
    EXPECT_FALSE(Rows.front().Loadable);
    EXPECT_FALSE(Rows.front().Reason.empty());
    auto Image = ELFLoader().loadBuffer(File.buffer());
    EXPECT_FALSE(static_cast<bool>(Image));
    if (!Image)
      llvm::consumeError(Image.takeError());
  };
  Reject("unknown machine", [](ImageFile &F) { F.Header.e_machine = EM_NONE; });
  Reject("relocatable", [](ImageFile &F) { F.Header.e_type = ET_REL; });
  Reject("shared", [](ImageFile &F) { F.Header.e_type = ET_DYN; });
  Reject("flags", [](ImageFile &F) { F.Header.e_flags = 1; });
  Reject("platform",
         [](ImageFile &F) { F.Header.e_ident[EI_OSABI] = ELFOSABI_LINUX; });
  Reject("version", [](ImageFile &F) { F.Header.e_ident[EI_ABIVERSION] = 1; });
  Reject("unaligned entry", [](ImageFile &F) { F.Header.e_entry = 2; });
  Reject("entry in padding", [](ImageFile &F) { F.Header.e_entry = 8; });
  Reject("entry in data", [](ImageFile &F) { F.Header.e_entry = 0x80; });
  Reject("outside local store", [](ImageFile &F) {
    F.Programs[1].p_vaddr = spu::kLocalStoreBytes;
    F.Programs[1].p_paddr = F.Programs[1].p_vaddr;
    F.Sections[2].sh_addr = F.Programs[1].p_vaddr;
  });
  Reject("overlay", [](ImageFile &F) {
    F.Programs[1].p_vaddr = 0;
    F.Programs[1].p_paddr = F.Programs[1].p_vaddr;
    F.Sections[2].sh_addr = F.Programs[1].p_vaddr;
  });
  Reject("truncated load", [](ImageFile &F) { F.Programs[0].p_filesz = 0; });
  Reject("excess file data", [](ImageFile &F) { F.Programs[0].p_filesz = 32; });
  Reject("unaligned segment", [](ImageFile &F) { F.Programs[0].p_memsz = 17; });
  Reject("dynamic linkage",
         [](ImageFile &F) { F.Programs[1].p_type = PT_DYNAMIC; });
  Reject("missing execute permission",
         [](ImageFile &F) { F.Programs[0].p_flags = PF_R; });
  // A program header alone cannot separate instructions from .SpuGUID.
  Reject("missing directory", [](ImageFile &F) { F.Header.e_shoff = 0; });
  Reject("unreadable section names",
         [](ImageFile &F) { F.Header.e_shstrndx = F.Sections.size(); });
  Reject("section offset", [](ImageFile &F) {
    F.Sections[1].sh_offset = F.Programs[1].p_offset;
  });
  Reject("partial instruction",
         [](ImageFile &F) { F.Sections[1].sh_size = 7; });
  Reject("zero fill code",
         [](ImageFile &F) { F.Sections[1].sh_type = SHT_NOBITS; });
  Reject("relocations", [](ImageFile &F) { F.Sections[2].sh_type = SHT_RELA; });
  Reject("nonzero padding", [](ImageFile &F) { F.Text[8] = 1; });
}

TEST(SPUImage, ParameterPositionsAndPreservationAreQuadwordBased) {
  const auto &Info = getTargetRegInfo(Arch::SPU);
  ASSERT_EQ(Info.TheArch, Arch::SPU);
  EXPECT_EQ(Info.MinInsnAlign, 4u);
  EXPECT_EQ(Info.PointerSize, 4u);
  EXPECT_EQ(Info.IntReturnReg, spu::word(3));
  EXPECT_EQ(Info.LinkRegister, spu::word(0));
  EXPECT_EQ(Info.StackPointer, spu::word(1));
  EXPECT_EQ(Info.ProgramCounter, spu::kPC);
  ASSERT_NE(Info.GetRegName, nullptr);
  EXPECT_STREQ(Info.GetRegName(spu::word(3), 4), "r3");
  EXPECT_STREQ(Info.GetRegName(spu::word(127, 3), 4), "r127_3");
  EXPECT_STREQ(Info.GetRegName(spu::kPC, 4), "pc");
  const auto Layout = Info.integerArgumentLayout(BinaryFormat::ELF);
  ASSERT_EQ(Layout.Registers.size(), 72u);
  EXPECT_EQ(Layout.Registers.front(), spu::word(3));
  EXPECT_EQ(Layout.Registers.back(), spu::word(74));
  EXPECT_EQ(Layout.registerIndex(spu::word(4, 1)), -1);
  EXPECT_EQ(Layout.CallStackBase, 32);
  EXPECT_EQ(Layout.EntryStackBase, 32);
  EXPECT_EQ(Layout.SlotBytes, 16);
  EXPECT_EQ(Info.integerRegisterWordBytes(), 4u);
  for (unsigned R = 0; R != 128; ++R)
    for (unsigned L = 0; L != 4; ++L) {
      SCOPED_TRACE(spu::word(R, L));
      EXPECT_TRUE(Info.isGeneralReg(spu::word(R, L)));
      EXPECT_EQ(Info.isCallPreserved(spu::word(R, L), 4), R == 1 || R >= 80);
    }
  EXPECT_EQ(getTriple(Arch::SPU, BinaryFormat::ELF), nullptr);
}

TEST(SPUImage, NativeDecoderAdmitsOnlyAlignedLocalWords) {
  Decoder D;
  ASSERT_TRUE(D.init(Arch::SPU));
  DecodedInsn I;
  std::array<uint8_t, 4> Bytes{};
  llvm::support::endian::write32be(Bytes.data(), 0x35000000);
  EXPECT_EQ(D.decodeOne(Bytes.data(), 3, 0, I), 0);
  EXPECT_EQ(D.decodeOne(Bytes.data(), 4, 2, I), 0);
  EXPECT_EQ(D.decodeOne(Bytes.data(), 4, uint64_t(1) << 32, I), 0);
  EXPECT_EQ(D.decodeOne(Bytes.data(), 4, spu::kLocalStoreBytes, I), 0);
  ASSERT_EQ(D.decodeOne(Bytes.data(), 4, spu::kInstructionMask, I), 4);
  EXPECT_EQ(D.returnsToCaller(I), true);
  EXPECT_FALSE(D.isAlignmentNop(I));
  for (uint32_t Code : {0x00200000u, 0x40200000u}) {
    llvm::support::endian::write32be(Bytes.data(), Code);
    ASSERT_EQ(D.decodeOne(Bytes.data(), 4, 0, I), 4);
    EXPECT_TRUE(D.isAlignmentNop(I));
  }
  for (uint32_t Code : {0u, 0x102u, 0x28014203u}) {
    llvm::support::endian::write32be(Bytes.data(), Code);
    ASSERT_EQ(D.decodeOne(Bytes.data(), 4, 0, I), 4);
    EXPECT_FALSE(D.isAlignmentNop(I));
    EXPECT_TRUE(D.isFunctionTerminator(I));
    EXPECT_EQ(D.returnsToCaller(I), false);
  }
}

} // namespace
