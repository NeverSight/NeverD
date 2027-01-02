//===- MedFrameRegionsTests.cpp - Frame bytes that hold objects ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Which bytes of a machine frame hold objects of the program, and how the
/// runs of them lie in the storage both C views print.
///
//===----------------------------------------------------------------------===//

#include "MedBodyBuilder.h"
#include "gtest/gtest.h"

#include "neverd/ir/FrameRegion.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/med/MedFrameRegions.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/ir/med/MedPrologueSaves.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/RichHeader.h"
#include "neverd/loader/ExceptionWindowsEH.h"
#include "neverd/loader/LanguageEHGo.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace neverd;
using namespace med_body;
using med_body::reg;

/// A function whose prologue lays out its frame. Places are displacements from
/// the stack pointer it is entered with, which the return address lies at.
struct Frame : Body {
  MedVar SP = StackPointer;
  int64_t Stack = 0;
  int Versions = 1;

  /// Moves the stack pointer to \p To.
  void moveStack(int64_t To) {
    MedVar Moved = SP;
    Moved.SSAVer = Versions++;
    SP = add(NdOp::INT_SUB, Moved, {SP, distance(Stack - To)});
    Stack = To;
    Func.FrameSize = std::max(Func.FrameSize, -To);
  }
  MedVar place(int64_t Disp) {
    return add(NdOp::INT_ADD, value(SP.Size), {SP, distance(Disp - Stack)});
  }
  MedVar distance(int64_t Bytes) const {
    return MedVar::makeConst(static_cast<uint64_t>(Bytes), SP.Size);
  }
  /// Saves the caller's \p RegOff at \p Disp.
  void save(uint64_t RegOff, int64_t Disp, uint16_t Size = 8) {
    MedVar Saved = reg(kOther + static_cast<int>(RegOff) + 50, RegOff, 0);
    Saved.Size = Size;
    store(place(Disp), Saved);
    Func.Blocks[At].Ops.back().PrologueSave = true;
  }
  /// `push RegOff`, which the views leave out, or `str RegOff, [sp, #-Room]!`.
  void push(uint64_t RegOff, int64_t Room = 8) {
    moveStack(Stack - Room);
    SameInstruction = true;
    store(SP, reg(kOther + static_cast<int>(RegOff) + 50, RegOff, 0));
    SameInstruction = false;
    Func.Blocks[At].Ops.back().PrologueSave = true;
  }
  /// Calls a routine with \p Arguments, the ones after the fourth in \p Words
  /// words behind the home slots, which it takes for sure if \p Counted.
  void pass(std::vector<MedVar> Arguments, unsigned Words = 0,
            const std::string &Name = "sub_140009000", bool Counted = true) {
    call(Name);
    MedCallInfo &Call = Func.CallInfos.back();
    Call.Args = std::move(Arguments);
    Call.StackArgumentsCounted = Counted;
    for (unsigned I = 0; I < Words; ++I)
      Call.StackArgumentOffsets.push_back(8 * I);
  }
};

std::string text(const std::vector<FrameRegion> &Regions) {
  std::string Text;
  for (const FrameRegion &R : Regions)
    Text += "[" + std::to_string(R.Begin) + "," + std::to_string(R.End) + ")";
  return Text;
}

FrameRegions settled(Frame &F, const BinaryImage &Image = image()) {
  F.add(NdOp::RETURN, none(), {});
  return settleFrameRegions(F.Func, {}, Image, {});
}

/// The regions of \p F's frame, or "whole" where it keeps the original's, and
/// whether a number made of an address may lead to them.
std::string regions(Frame &F, const BinaryImage &Image = image()) {
  const FrameRegions Objects = settled(F, Image);
  if (!Objects)
    return "whole";
  return (Objects->ByNumber ? "by number " : "") + text(Objects->Regions);
}

/// An ELF image for \p TheArch whose stub at 0x140009000 calls \p Name.
BinaryImage importing(const std::string &Name, Arch TheArch = Arch::X64) {
  BinaryImage Image = image(BinaryFormat::ELF);
  Image.Arch = TheArch;
  if (TheArch == Arch::X86 || TheArch == Arch::ARM)
    Image.Bits = Bitness::Bits32;
  Image.Segments.push_back(
      segment(0x140009000, SegmentFlags::Readable | SegmentFlags::Executable));
  Image.Imports.emplace_back().Name = Name;
  Image.ImportStubIndices.emplace(0x140009000, 0);
  return Image;
}

/// The stack pointer a function of \p TheArch is entered with.
MedVar stackPointer(Arch TheArch) {
  const TargetRegInfo &TRI = getTargetRegInfo(TheArch);
  MedVar SP = reg(kSP, TRI.StackPointer, 0);
  SP.TheArch = TheArch;
  SP.Size = TRI.PointerSize;
  return SP;
}

TEST(MedFrameRegions, OutgoingWordsBelowARealignment) {
  enum Change {
    None,
    LaterByte,
    EarlierBase,
    PassedAddress,
    Observed,
    Indexed,
    SecondMask,
    ReturnsTwice,
    UnknownLoad,
    IdleLoad,
    PartialPointer,
    MissingWord,
    BeyondMask,
    AlignedLocal,
    ChangedOrigin,
    SegmentStore,
    OrderedStore,
    LowWord
  };
  BinaryImage Image = image(BinaryFormat::COFF);
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  for (auto Edit : {None, LaterByte, EarlierBase, PassedAddress, Observed,
                    Indexed, SecondMask, ReturnsTwice, UnknownLoad, IdleLoad,
                    PartialPointer, MissingWord, BeyondMask, AlignedLocal,
                    ChangedOrigin, SegmentStore, OrderedStore, LowWord}) {
    SCOPED_TRACE(Edit);
    Frame F;
    F.Func.CC = CallingConv::CDECL;
    F.SP = stackPointer(Arch::X86);
    F.add(NdOp::COPY, F.SP, {F.SP});
    F.moveStack(-8);
    const auto Saved = F.SP;
    const auto Mask = [&](uint32_t Alignment) {
      auto Next = F.SP;
      Next.SSAVer = F.Versions++;
      F.SP = F.add(NdOp::INT_AND, Next, {F.SP, F.distance(-Alignment)});
    };
    Mask(8);
    if (Edit == SecondMask)
      Mask(16);
    F.moveStack(-40);
    const auto Out = F.add(NdOp::COPY, F.value(4), {F.SP});
    const auto First = F.add(NdOp::INT_ZEXT, F.value(), {Out});
    const auto Value = F.distance(19);
    const size_t Write = F.Func.Blocks.front().Ops.size();
    F.store(First, Value);
    F.Func.Blocks.front().Ops.back().SourceObserved = Edit == Observed;
    if (Edit == OrderedStore)
      F.Func.Blocks.front().Ops.back().MemoryOrdering =
          NdMemoryOrdering::Release;
    if (Edit == SegmentStore)
      F.Func.Blocks.front().Ops.back().MemoryAddressSpace =
          NdMemoryAddressSpace::X86GS;
    auto Local = Edit == PassedAddress    ? Out
                 : Edit == PartialPointer ? F.place(-38)
                 : Edit == BeyondMask     ? F.place(-4)
                                          : F.place(-12);
    if (Edit == ChangedOrigin)
      Local = F.add(NdOp::INT_XOR, F.value(4), {Out, F.distance(1)});
    if (Edit == LowWord) {
      const auto Wide = F.add(NdOp::INT_ZEXT, F.value(), {Local});
      Local = F.add(NdOp::SUBBYTES, F.value(4), {Wide, F.distance(0)});
    }
    F.store(F.place(-36), Local);
    F.pass({Value, Local}, 0, Edit == ReturnsTwice ? "setjmp" : "sink");
    F.Func.CallInfos.back().StackArgumentOffsets = {0, 4};
    if (Edit == MissingWord)
      F.Func.CallInfos.back().StackArgumentOffsets = {4};
    if (Edit == IdleLoad)
      F.load(F.place(-39), 1);
    // Read through the original base. With no padding -32 reaches the
    // outgoing word. The saved register at 0 never does.
    const auto Old = F.add(NdOp::INT_ADD, F.value(4),
                           {Saved, F.distance(Edit == EarlierBase ? -32 : 0)});
    MedVar Read = Old;
    if (Edit == LaterByte)
      Read = F.place(-37);
    if (Edit == AlignedLocal)
      Read = F.place(-36);
    if (Edit == Indexed)
      Read = F.add(NdOp::INT_ADD, F.value(4), {Out, F.value(4)});
    if (Edit == UnknownLoad)
      Read = F.value(4);
    F.store(F.place(-16), F.load(Read, 1));
    EXPECT_FALSE(settled(F, Image));
    const auto &Op = F.Func.Blocks.front().Ops[Write];
    EXPECT_EQ(Op.PrologueSave,
              Edit == None || Edit == AlignedLocal || Edit == LowWord);
  }
}

TEST(MedFrameRegions, WhatTheCompilerAllocatesAgainHoldsNoObject) {
  // The home slots a call leaves its callee, a saved register, the return
  // address.
  Frame F;
  F.moveStack(-0x38);
  F.save(x86reg::RBX, -8);
  F.store(F.place(-0x10), number(1));
  F.pass({F.place(-0x18)});
  EXPECT_EQ(regions(F), "[-24,-8)");

  // What lies between two saved registers is an object of its own.
  Frame Apart;
  Apart.moveStack(-0x40);
  Apart.save(x86reg::RBX, -8);
  Apart.save(x86reg::RSI, -0x18);
  Apart.pass({Apart.place(-0x10)});
  Apart.pass({Apart.place(-0x20)});
  EXPECT_EQ(regions(Apart), "[-32,-24)[-16,-8)");

  // A store the views leave out for another reason saves none.
  Frame Unread;
  Unread.moveStack(-0x58);
  Unread.pass({Unread.place(-0x38)});
  Unread.store(Unread.place(-0x20), number(1));
  Unread.Func.Blocks[0].Ops.back().PrologueSave = true;
  EXPECT_EQ(regions(Unread), "[-56,0)");

  // Nor does an argument's, and the callee gets the slot's address.
  Frame Argument;
  Argument.Func.FrameHeadroom = 0x10;
  Argument.save(First.RegOff, 8);
  Argument.moveStack(-0x38);
  Argument.pass({Argument.place(-0x10), Argument.place(8)});
  EXPECT_EQ(regions(Argument), "[-24,0)[8,16)");
}

TEST(MedFrameRegions, APushThatMakesRoomSavesNoRegister) {
  const BinaryImage Unix = image(BinaryFormat::ELF);
  const auto Regions = [&](std::initializer_list<uint64_t> Pushed) {
    Frame F;
    F.Func.CC = CallingConv::SysV_AMD64;
    for (const uint64_t RegOff : Pushed)
      F.push(RegOff);
    F.pass({F.place(F.Stack)});
    return regions(F, Unix);
  };
  // `push rbx; push rax; mov rdi, rsp`: a word between the callee's object and
  // the return address holds RBX.
  EXPECT_EQ(Regions({x86reg::RBX, x86reg::RAX}), "[-16,-8)");
  // An object can take the room of two pushes.
  EXPECT_EQ(Regions({x86reg::RBX, x86reg::RAX, x86reg::RCX}), "[-24,-8)");
  // Nothing says why the address of a saved register would go on.
  EXPECT_EQ(Regions({x86reg::RAX, x86reg::RBX}), "[-16,0)");
  // Nor does a store of what a caller does not get back: a compiler fills a
  // field with the argument it already holds, and nothing here reads it.
  for (const uint64_t RegOff : {x86reg::RDI, x86reg::RAX, x86reg::RBX}) {
    Frame F;
    F.Func.CC = CallingConv::SysV_AMD64;
    F.moveStack(-0x18);
    F.save(RegOff, -8);
    F.pass({F.place(-0x18)});
    EXPECT_EQ(regions(F, Unix), RegOff == x86reg::RBX ? "[-24,-8)" : "[-24,0)");
  }
  // Win64 code gets RDI back as well, unless another value took its place or
  // the routine takes an argument there.
  enum Source { Entered, Seeded, Replaced, Parameter };
  const auto Stores = [](Source From) {
    Frame F;
    const MedVar Before = reg(kOther, x86reg::RDI, 0);
    MedVar Kept = Before;
    if (From == Seeded || From == Replaced) {
      Kept.SSAVer = 1;
      F.add(NdOp::COPY, Kept, {From == Seeded ? Before : First});
    }
    if (From == Parameter)
      F.Func.Params = {Before};
    F.moveStack(-0x18);
    F.store(F.place(-8), Kept);
    F.Func.Blocks[0].Ops.back().PrologueSave = true;
    F.pass({F.place(-0x18)});
    return regions(F);
  };
  EXPECT_EQ(Stores(Entered), "[-24,-8)");
  EXPECT_EQ(Stores(Seeded), "[-24,-8)");
  EXPECT_EQ(Stores(Replaced), "[-24,0)");
  EXPECT_EQ(Stores(Parameter), "[-24,0)");
  // `str x30, [sp, #-16]!` keeps the address the function returns to.
  for (const bool Links : {true, false}) {
    const TargetRegInfo &TRI = getTargetRegInfo(Arch::AArch64);
    Frame F;
    F.SP = stackPointer(Arch::AArch64);
    F.Func.CC = CallingConv::Unknown;
    F.push(Links ? TRI.LinkRegister : TRI.IntReturnReg, 16);
    F.moveStack(-0x30);
    F.pass({F.place(-0x30)});
    EXPECT_EQ(regions(F, importing("free", Arch::AArch64)),
              Links ? "[-48,-16)" : "[-48,0)");
  }
}

TEST(MedFrameRegions, ACallBoundsOnlyTheObjectsAliveAtIt) {
  // `push 7; call seven; pop; sub rsp, 24; mov rdi, rsp; call fill`: the object
  // takes the word that held the seventh argument.
  const auto Regions = [](bool First) {
    Frame F;
    F.Func.CC = CallingConv::SysV_AMD64;
    if (First) {
      F.moveStack(-8);
      F.store(F.SP, number(7));
      F.pass({}, 1);
      F.moveStack(0);
    }
    F.moveStack(-0x18);
    F.pass({F.place(-0x18)});
    return regions(F, image(BinaryFormat::ELF));
  };
  EXPECT_EQ(Regions(false), "[-24,0)");
  EXPECT_EQ(Regions(true), "[-24,0)");

  // The register saved behind the object is one where the words the callee
  // takes reach up to it, and where only a guess says that it takes them.
  for (const bool Counted : {true, false}) {
    Frame F;
    F.Func.CC = CallingConv::SysV_AMD64;
    F.moveStack(-0x38);
    F.save(x86reg::RBX, -8);
    F.pass({F.place(-0x20)}, 6, "sub_140009000", Counted);
    EXPECT_EQ(regions(F, image(BinaryFormat::ELF)),
              Counted ? "[-32,-8)" : "[-56,-8)");
  }
}

TEST(MedFrameRegions, OnlyAWindowsPersonalityHandsOutTheFrame) {
  // An unknown one may give any handler the address of the frame, while on ELF
  // the landing pads are code of the function itself.
  const auto Regions = [](BinaryFormat Format, bool Handled) {
    Frame F;
    if (Format == BinaryFormat::ELF)
      F.Func.CC = CallingConv::SysV_AMD64;
    if (Handled)
      F.Func.ExceptionMetadata.emplace().Personality =
          ExceptionPersonality::Unknown;
    F.moveStack(-0x48);
    // The first word past the registers and the words kept free for them.
    F.store(F.place(Format == BinaryFormat::ELF ? -0x48 : -0x28), number(5));
    F.pass({}, 1);
    F.pass({F.place(-0x10)});
    return regions(F, image(Format));
  };
  EXPECT_EQ(Regions(BinaryFormat::ELF, true), "[-64,0)");
  EXPECT_EQ(Regions(BinaryFormat::ELF, false), "[-64,0)");
  EXPECT_EQ(Regions(BinaryFormat::COFF, false), "[-32,0)");
  EXPECT_EQ(Regions(BinaryFormat::COFF, true), "[-40,-32)[-32,0)");
}

TEST(MedFrameRegions, TheAddressPastAnObjectIsStillItsOwn) {
  // `f(buffer, buffer + 32)`, with saved registers right behind the buffer.
  Frame F;
  F.moveStack(-0x68);
  F.save(x86reg::RSI, -0x20);
  F.save(x86reg::RDI, -0x18);
  F.pass({F.place(-0x40), F.place(-0x20)});
  F.pass({F.place(-0x10)});
  EXPECT_EQ(regions(F), "[-72,-32)[-16,0)");
}

TEST(MedFrameRegions, BorrowedAddressesKeepTheEntryABIsLowBits) {
  // The same synthetic stack buffer backs all three targets. An unbound
  // reader of its last byte can rely only on the incoming ABI's residue.
  for (const auto [A, Bytes] :
       {std::pair{Arch::X86, 4}, std::pair{Arch::ARM, 8},
        std::pair{Arch::AArch64, 16}}) {
    SCOPED_TRACE(Bytes);
    Frame F;
    F.SP = stackPointer(A);
    F.Func.CC = CallingConv::Unknown;
    F.moveStack(-Bytes);
    F.pass({F.place(-1)});
    const auto Objects = settled(F, importing("observe", A));
    ASSERT_TRUE(Objects);
    ASSERT_EQ(Objects->Regions.size(), 1u);
    const FrameRegion &Region = Objects->Regions.front();
    EXPECT_EQ(Region.BorrowAlignment, static_cast<uint64_t>(Bytes));
    EXPECT_EQ(frameRegionAlignment(Region, 0, false),
              static_cast<uint64_t>(Bytes));
  }
}

TEST(MedFrameRegions, TheCallersPartOfTheFrameIsNotTheFunctions) {
  // AArch64 pushes no return address: the first argument on the stack lies
  // where the stack pointer is at entry.
  const auto Regions = [](int64_t Stored, uint16_t Bytes,
                          Arch TheArch = Arch::AArch64) {
    Frame F;
    F.SP = stackPointer(TheArch);
    F.Func.CC = CallingConv::Unknown;
    F.Func.FrameHeadroom = 8;
    F.moveStack(-0x20);
    F.pass({F.place(-0x10)});
    F.store(F.place(Stored), MedVar::makeConst(1, Bytes));
    return regions(F, importing("free", TheArch));
  };
  EXPECT_EQ(Regions(0, 8), "[-32,0)[0,8)");
  EXPECT_EQ(Regions(-8, 16), "[-32,8)");
  // RISC-V passes the first half of a record in the last register and the rest
  // there, which a callee puts together below it.
  EXPECT_EQ(Regions(0, 8, Arch::RISCV64), "[-32,8)");
}

/// A Rich header with a record of each of \p Products.
RichHeader rich(std::initializer_list<uint16_t> Products) {
  RichHeader Header;
  Header.ChecksumMatches = true;
  for (const uint16_t Product : Products)
    Header.Entries.push_back({Product, 30133, 1});
  return Header;
}

/// `push rbp; lea Pointer, [rsp + Distance]; sub rsp, 60h`, as lifted, or
/// with the room taken first.
LowBlock prologue(int64_t Distance, uint64_t Pointer = reg::RBP,
                  bool TakesFirst = false) {
  const NdVar SP = NdVar::reg(reg::RSP, 8), FP = NdVar::reg(reg::RBP, 8);
  const NdVar Below = NdVar::tmp(0, 8), Pointed = NdVar::tmp(8, 8);
  LowBlock Block;
  const auto Add = [&](NdOp Opcode, NdVar Output,
                       std::initializer_list<NdVar> Inputs) {
    LowOp Op;
    Op.Opcode = Opcode;
    Op.Output = Output;
    for (const NdVar &Input : Inputs)
      Op.addInput(Input);
    Block.Ops.push_back(Op);
  };
  Add(NdOp::INT_SUB, Below, {SP, NdVar::cst(8, 8)});
  Add(NdOp::STORE, {}, {Below, FP});
  Add(NdOp::COPY, SP, {Below});
  if (TakesFirst)
    Add(NdOp::INT_SUB, SP, {SP, NdVar::cst(0x60, 8)});
  Add(NdOp::COPY, Pointed, {SP});
  Add(NdOp::INT_ADD, Pointed,
      {Pointed, NdVar::cst(static_cast<uint64_t>(Distance), 8)});
  Add(NdOp::COPY, NdVar::reg(Pointer, 8), {Pointed});
  if (!TakesFirst)
    Add(NdOp::INT_SUB, SP, {SP, NdVar::cst(0x60, 8)});
  return Block;
}

/// \p Block with the \p Instructions of its code, which \p Image holds.
LowBlock coded(LowBlock Block, BinaryImage &Image,
               std::initializer_list<std::vector<uint8_t>> Instructions) {
  const va_t Begin = 0x140001000 + 0x1000 * Image.Segments.size();
  Segment &Code = Image.Segments.emplace_back();
  Code.VA = Begin;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  for (const std::vector<uint8_t> &Bytes : Instructions) {
    LowInstructionBoundary At;
    At.Address = Code.VA + Code.Data.size();
    At.Size = static_cast<uint16_t>(Bytes.size());
    Block.InstructionBoundaries.push_back(At);
    llvm::append_range(Code.Data, Bytes);
  }
  Code.Size = Code.FileSz = Code.Data.size();
  return Block;
}

TEST(MedFrameRegions, MicrosoftsArgumentAreaIsAsLargeAsTheStackIsAligned) {
  // Eight bytes lie between an argument area of five words, or of six, and
  // the first byte the function touches. Microsoft's compiler rounds the area
  // of five; another puts an object right behind it, whose first field a
  // callee can reach from the address of the second.
  enum Evidence {
    None,
    HomeSave,
    LowFrame,
    HighFrame,
    LateFrame,
    OtherLow,
    Header,
    Unnamed,
    Bad,
    Loads,
    LoadsBare,
    LoadsForeign,
    LoadsUnread,
    Stores,
    Both,
    Clears,
    Narrow,
    Neither
  };
  const auto Regions = [](unsigned Words, Evidence Has) {
    Frame F;
    BinaryImage Image = image();
    if (Has == HomeSave)
      F.save(x86reg::RBX, 0x10);
    F.moveStack(-0x68);
    // The C compiler, and what another one's objects are counted under.
    if (Has == Header || Has == Bad)
      Image.COFFRichHeader = rich({0x0104, 0x0001});
    if (Has == Unnamed || (Has >= Loads && Has != LoadsBare))
      Image.COFFRichHeader = rich({0x0104, 0x0001, 0x0000});
    // Imported names alone are no code.
    if (Has == LoadsForeign)
      Image.COFFRichHeader = rich({0x0001, 0x0000});
    if (Has == Bad)
      Image.COFFRichHeader->ChecksumMatches = false;
    const int64_t Behind = -0x68 + 0x20 + 8 * int64_t(Words);
    F.pass({F.place(Behind + 8)}, Words);
    F.add(NdOp::RETURN, none(), {});
    LowBlock Original =
        prologue(Has == LowFrame || Has == OtherLow ? -0x20 : 0x20,
                 Has == OtherLow ? x86reg::R11 : reg::RBP, Has == LateFrame);
    // `mov [rax], ecx; mov [rsp+8], rbx; test eax, eax; and al, 0C0h;
    // jo; call rax; bswap ecx; mov eax, ds`: these have one encoding, or none
    // to choose.
    Original = coded(std::move(Original), Image,
                     {{0x89, 0x08},
                      {0x48, 0x89, 0x5C, 0x24, 0x08},
                      {0x85, 0xC0},
                      {0x24, 0xC0},
                      {0x70, 0xC0},
                      {0xFF, 0xD0},
                      {0x0F, 0xC9},
                      {0x8C, 0xD8}});
    // `xor eax, eax; mov rbx, rcx; mov ax, cx`, from the second operand.
    if (Has >= Loads && Has != Stores && Has != Neither)
      Original = coded(std::move(Original), Image,
                       {{0x33, 0xC0}, {0x48, 0x8B, 0xD9}, {0x66, 0x8B, 0xC1}});
    // The image does not hold all of the function.
    if (Has == LoadsUnread)
      Image.Segments.erase(Image.Segments.end() - 2);
    // `mov rbx, rcx`, `xor eax, eax` and `mov ax, cx`, to the first one.
    if (Has == Stores || Has == Both)
      Original = coded(std::move(Original), Image, {{0x48, 0x89, 0xCB}});
    if (Has == Clears)
      Original = coded(std::move(Original), Image, {{0x31, 0xC0}});
    if (Has == Narrow)
      Original = coded(std::move(Original), Image, {{0x66, 0x89, 0xC8}});
    return text(settleFrameRegions(F.Func, Original, Image, {})->Regions);
  };
  for (const Evidence Has :
       {None, HighFrame, LateFrame, OtherLow, Unnamed, Bad, LoadsBare,
        LoadsForeign, LoadsUnread, Stores, Both, Clears, Narrow, Neither}) {
    EXPECT_EQ(Regions(1, Has), "[-64,0)") << Has;
    EXPECT_EQ(Regions(2, Has), "[-56,0)") << Has;
  }
  for (const Evidence Has : {HomeSave, LowFrame, Header, Loads}) {
    EXPECT_EQ(Regions(1, Has), "[-56,0)") << Has;
    EXPECT_EQ(Regions(2, Has), "[-56,0)") << Has;
  }
}

/// `movaps [Address], xmm6` checks its operand first.
void checkAlignment(
    Frame &F, const MedVar &Address, uint64_t Bytes,
    NdMemoryAddressSpace Space = NdMemoryAddressSpace::Default) {
  F.add(NdOp::INTRINSIC, none(),
        {MedVar::makeConst(uint64_t(Intrinsic::RequireAligned), 2), Address,
         number(Bytes)});
  F.Func.Blocks[F.At].Ops.back().MemoryAddressSpace = Space;
}

TEST(MedFrameRegions, TheStacksAlignmentAnswersACheckOfAFrameAddress) {
  const auto Saves = [](int64_t Disp, uint64_t Bytes,
                        NdMemoryAddressSpace Space =
                            NdMemoryAddressSpace::Default) {
    Frame F;
    F.moveStack(-0x68);
    std::vector<size_t> Checks;
    for (const int Register : {6, 7}) {
      const MedVar Address = F.place(Disp + 16 * (Register - 6));
      checkAlignment(F, Address, Bytes, Space);
      Checks.push_back(F.Func.Blocks[0].Ops.size() - 1);
      F.save(x86reg::XMM0 + 0x40 * Register, Disp + 16 * (Register - 6), 16);
    }
    F.pass({F.place(-0x48)});
    std::string Text = regions(F);
    for (const size_t Check : Checks)
      Text += F.Func.Blocks[0].Ops[Check].Dead ? " answered" : " asked";
    return Text;
  };
  // The registers' bytes hold no object.
  EXPECT_EQ(Saves(-0x28, 16), "[-72,-40) answered answered");
  // The entry stack pointer lies eight bytes past an aligned address: these
  // checks ask about a place in the frame, which then has to be one.
  EXPECT_EQ(Saves(-0x30, 16), "[-72,0) asked asked");
  // The ABI promises no more than sixteen.
  EXPECT_EQ(Saves(-0x28, 32), "[-72,0) asked asked");
  // Where a segment begins nothing here says.
  EXPECT_EQ(Saves(-0x28, 16, NdMemoryAddressSpace::X86GS),
            "[-72,0) asked asked");
}

TEST(MedFrameRegions, UnnamedArgumentsAreOneObject) {
  // `f(x, ...)` spills its registers where the caller left room, and hands on
  // the address of the second: a walk goes from there to the last word.
  const auto Regions = [](int Overflow, BinaryImage Image) {
    Frame F;
    F.Func.IsVariadic = true;
    F.Func.FrameHeadroom = 0x28;
    F.Func.VariadicOverflowBase = 0x28;
    F.Func.VariadicOverflowCount = Overflow;
    F.store(F.place(0x10), Second);
    F.store(F.place(0x18), number(3));
    F.store(F.place(0x20), number(4));
    F.moveStack(-0x38);
    F.store(F.place(-0x10), number(1));
    F.pass({F.place(0x10)});
    return regions(F, Image);
  };
  EXPECT_EQ(Regions(0, image()), "[-24,0)[16,40)");
  EXPECT_EQ(Regions(3, image()), "[-24,0)[16,64)");
  // Elsewhere a walk also reads the registers a prologue saved.
  EXPECT_EQ(Regions(3, image(BinaryFormat::ELF)), "whole");
}

TEST(MedFrameRegions, EachAbiKeepsItsOwnWordsForACall) {
  // System V passes the seventh argument where the stack pointer is, and a
  // routine that calls none uses what lies below it.
  const BinaryImage Unix = image(BinaryFormat::ELF);
  Frame F;
  F.Func.CC = CallingConv::SysV_AMD64;
  F.moveStack(-0x38);
  F.save(x86reg::RBX, -8);
  F.store(F.place(-0x38), number(7));
  F.pass({F.place(-0x20)}, 1);
  EXPECT_EQ(regions(F, Unix), "[-48,-8)");
  EXPECT_TRUE(F.Func.Blocks[0].Ops[4].PrologueSave);
  Frame Leaf;
  Leaf.Func.CC = CallingConv::SysV_AMD64;
  Leaf.Func.FrameSize = 0x28;
  Leaf.store(Leaf.place(-0x28), number(1));
  Leaf.store(Leaf.place(-0x10), number(2));
  Leaf.add(NdOp::LOAD, Leaf.value(), {Leaf.place(-0x28)});
  EXPECT_EQ(regions(Leaf, Unix), "[-40,0)");
  // The arguments its caller passes are one object, as on every system whose
  // callers give the registers no slots.
  Frame Taking;
  Taking.Func.CC = CallingConv::SysV_AMD64;
  Taking.Func.FrameHeadroom = 0x18;
  Taking.moveStack(-0x18);
  Taking.pass({Taking.place(8)});
  Taking.store(Taking.place(0x10), number(1));
  EXPECT_EQ(regions(Taking, Unix), "[8,24)");

  // MIPS o32 leaves its callee four words, which hold a wider value too.
  BinaryImage O32 = image(BinaryFormat::ELF);
  O32.Arch = Arch::MIPS32EL;
  O32.Bits = Bitness::Bits32;
  Frame Words;
  Words.Func.CC = CallingConv::MIPS_O32;
  Words.SP = reg(kSP, getTargetRegInfo(Arch::MIPS32EL).StackPointer, 0);
  Words.SP.TheArch = Arch::MIPS32EL;
  Words.SP.Size = 4;
  Words.Func.FrameHeadroom = 0x10;
  Words.moveStack(-0x30);
  Words.pass({Words.place(-0x18)});
  Words.store(Words.place(0), number(1));
  Words.store(Words.place(8), MedVar::makeConst(1, 4));
  EXPECT_EQ(regions(Words, O32), "[-32,0)[0,16)");
}

TEST(MedFrameRegions, EachHomeSlotIsAnObjectOfItsOwn) {
  enum Kind { Read, Unread, Go, Indexed, Wide, End, Half };
  const auto Regions = [](Kind K) {
    BinaryImage Image = image();
    if (K == Go)
      Image.ExceptionMetadata.GoModule.emplace();
    Frame F;
    F.Func.FrameHeadroom = 0x20;
    F.store(F.place(8), First);
    F.store(F.place(0x10), Second);
    F.moveStack(-0x28);
    F.pass({F.place(8)});
    if (K != Unread)
      F.store(number(Variables), F.load(F.place(0x10)));
    if (K == Indexed)
      F.pass({F.plus(F.place(8), Second)});
    if (K == Wide)
      F.store(number(Variables), F.load(F.place(8), 16));
    if (K == End)
      F.pass({F.place(8), F.place(0x10)});
    if (K == Half)
      F.store(number(Variables), F.load(F.place(0x24), 4));
    return regions(F, Image);
  };
  EXPECT_EQ(Regions(Read), "[8,16)[16,24)");
  EXPECT_EQ(Regions(Half), "[8,16)[16,24)[32,40)");
  // `f(&a, &a + 1)`: the second address is the first slot's end as well.
  EXPECT_EQ(Regions(End), "[8,24)");
  // What the function stores and never reads, its callee does: it walks on
  // from the first.
  EXPECT_EQ(Regions(Unread), "[8,24)");
  // Go's callee lays its arguments out as one record.
  EXPECT_EQ(Regions(Go), "[8,32)");
  EXPECT_EQ(Regions(Indexed), "[8,32)");
  EXPECT_EQ(Regions(Wide), "[8,24)");
}

TEST(MedFrameRegions, AnIndexCanReachEveryObject) {
  // An index may start before its array: `t[i - 1]` names what lies below.
  const auto Build = [](bool Indexed) {
    Frame F;
    F.moveStack(-0x58);
    F.save(x86reg::RSI, -0x20);
    F.pass({F.place(-0x38)});
    F.pass({F.place(-0x10)});
    if (Indexed) {
      // x86 adds the index first and the array's place last.
      const MedVar Sum = F.add(NdOp::INT_ADD, F.value(), {F.SP, Second});
      F.load(F.plus(Sum, number(0x58 - 0x30)), 4);
      F.store(number(Variables), F.load(F.plus(Sum, number(0x58 - 0x30)), 4));
    }
    return F;
  };
  Frame Fixed = Build(false), Moving = Build(true);
  EXPECT_EQ(regions(Fixed), "[-56,-32)[-24,0)");
  const FrameRegions Objects = settled(Moving);
  ASSERT_TRUE(Objects);
  EXPECT_TRUE(Objects->Indexed);
  EXPECT_EQ(text(Objects->Regions), "[-56,0)");
}

TEST(MedFrameRegions, TheLastIndexedAccessHasItsWholeWidth) {
  // The last start is just before the saved word. Only a byte ends there.
  for (const unsigned Bytes : {1u, 2u, 4u, 8u}) {
    SCOPED_TRACE(Bytes);
    Frame F;
    F.moveStack(-72);
    F.save(x86reg::RBX, -8);
    F.pass({First});
    const MedVar Index = F.add(NdOp::INT_AND, F.value(), {Second, number(31)});
    const MedVar Address = F.plus(F.place(-40), Index);
    F.store(number(Variables), F.load(Address, Bytes));
    const auto Objects = settled(F);
    ASSERT_TRUE(Objects);
    ASSERT_EQ(Objects->Regions.size(), 1u);
    const auto &Record = Objects->Regions.front();
    EXPECT_EQ(Record.Begin, -40);
    if (Bytes == 1)
      EXPECT_EQ(Record.End, -8);
    else
      EXPECT_GE(Record.End, -9 + int64_t(Bytes));
  }
}

TEST(MedFrameRegions, AnIndexCanReadBackACountedArgument) {
  // The fifth argument is a real argument in both cases. Only one range
  // also reads the stored bytes through an address above the word.
  for (const unsigned Mask : {15u, 31u}) {
    SCOPED_TRACE(Mask);
    Frame F;
    F.moveStack(-72);
    const MedVar Word = F.place(-40);
    const size_t At = F.Func.Blocks[0].Ops.size();
    F.store(Word, number(5));
    F.pass({First, Second, number(3), number(4), number(5)}, 1);
    const MedVar Index =
        F.add(NdOp::INT_AND, F.value(), {Second, number(Mask)});
    const MedVar Address =
        F.add(NdOp::INT_SUB, F.value(), {F.place(-16), Index});
    F.store(number(Variables), F.load(Address, 1));
    const auto Objects = settled(F);
    ASSERT_TRUE(Objects);
    ASSERT_EQ(Objects->Regions.size(), 1u);
    EXPECT_EQ(F.Func.Blocks[0].Ops[At].PrologueSave, Mask == 15);
    EXPECT_LE(Objects->Regions.front().Begin, -16 - int64_t(Mask));
  }
}

TEST(MedFrameRegions, AnIndexCanSelectAStoredWordBelowItsUpperBound) {
  // The mask extends above the frame but can also select a byte in the
  // saved register. The slot is then not a separator.
  Frame F;
  F.moveStack(-72);
  F.save(x86reg::RBX, -8);
  F.pass({First});
  const auto Masked = F.add(NdOp::INT_AND, F.value(), {Second, number(63)});
  F.store(number(Variables), F.load(F.plus(F.place(-40), Masked), 1));
  EXPECT_EQ(regions(F), "[-40,0)");
}

TEST(MedFrameRegions, SubtractingAnIndexIsNotACountedWalk) {
  // An index subtracted from a fixed address is still an ordinary
  // bounded access, even if its last possible start is the entry SP.
  Frame F;
  F.moveStack(-72);
  F.save(x86reg::RBX, -8);
  F.pass({First});
  const auto Masked = F.add(NdOp::INT_AND, F.value(), {Second, number(31)});
  const auto Below = F.add(NdOp::INT_SUB, F.value(), {F.place(-16), Masked});
  F.store(number(Variables), F.load(F.plus(Below, number(16)), 1));
  EXPECT_EQ(regions(F), "[-40,0)");
}

/// What \p V holds, from the operations that compute it, where the function
/// is entered with the stack pointer 1000h and Second holds \p Index.
uint64_t valueOf(const Frame &F, const MedVar &V, uint64_t Index) {
  if (V.isConst())
    return V.ConstVal;
  if (V == Second)
    return Index;
  for (const MedBlock &Block : F.Func.Blocks)
    for (const MedOp &Op : Block.Ops)
      if (Op.Output == V) {
        const uint64_t Left = valueOf(F, Op.Inputs[0], Index);
        return Op.Opcode == NdOp::INT_ADD
                   ? Left + valueOf(F, Op.Inputs[1], Index)
               : Op.Opcode == NdOp::INT_SUB
                   ? Left - valueOf(F, Op.Inputs[1], Index)
                   : Left;
      }
  EXPECT_EQ(V, StackPointer);
  return 0x1000;
}

TEST(MedFrameRegions, AnIndexedAddressStaysWhatItWas) {
  // The array's place moves to the stack pointer where every address that
  // starts from the sum adds it, and nothing else reads the sum.
  enum Reader { None, OtherPlace, Call, Join };
  for (const Reader Has : {None, OtherPlace, Call, Join}) {
    Frame F;
    F.moveStack(-0x58);
    F.pass({First});
    const MedVar Sum = F.add(NdOp::INT_ADD, F.value(), {F.SP, Second});
    std::vector<MedVar> Values{
        F.plus(Sum, number(0x28)),
        F.plus(Sum, number(Has == OtherPlace ? 0x30 : 0x28))};
    F.store(Values[0], number(1));
    F.store(Values[1], number(2));
    if (Has != None)
      Values.push_back(Sum);
    if (Has == Call)
      F.pass({Sum});
    if (Has == Join) {
      const int From = static_cast<int>(F.At);
      F.block({From});
      F.pass({F.join({{From, Sum}})});
    }
    const auto All = [&] {
      std::vector<uint64_t> Held;
      for (const MedVar &V : Values)
        Held.push_back(valueOf(F, V, 0x40));
      return Held;
    };
    const std::vector<uint64_t> Before = All();
    EXPECT_EQ(regions(F), Has == None ? "[-56,0)" : "[-88,0)") << Has;
    EXPECT_EQ(All(), Before) << Has;
  }
}

/// Hands the function's exception data a filter that reads \p Bytes of its
/// parent's frame, from the frame address the dispatcher passes.
std::map<va_t, FrameByteRuns> addFilter(Frame &F, FrameByteRuns Bytes) {
  constexpr va_t Filter = 0x140001800;
  auto &EH = F.Func.ExceptionMetadata.emplace();
  EH.Personality = ExceptionPersonality::CSpecificHandler;
  SEHScopeRecord Scope;
  Scope.FilterOrFinallyVA = Filter;
  EH.SEH.emplace().Scopes.push_back(Scope);
  F.Func.SEHTerminationFrameBytes[Filter] = static_cast<uint64_t>(-F.Stack);
  return {{Filter, std::move(Bytes)}};
}

TEST(MedFrameRegions, AWordACallPassesIsNoObject) {
  // `[rsp+20h]` holds the fifth argument.
  enum Kind {
    Passes,
    ByPosition,
    Overwritten,
    Reused,
    ReusedByGuess,
    ReusedLater,
    ReusedAsHome,
    Reads,
    Returns,
    ReturnsEither,
    CookieHandler,
    UnknownHandler,
    Filter,
    ReadingFilter
  };
  const auto Built = [](Kind K) {
    Frame F;
    F.moveStack(-0x48);
    std::map<va_t, FrameByteRuns> Callbacks;
    if (K == CookieHandler || K == UnknownHandler)
      F.Func.ExceptionMetadata.emplace().Personality =
          K == CookieHandler ? ExceptionPersonality::GSHandlerCheck
                             : ExceptionPersonality::Unknown;
    if (K == Filter || K == ReadingFilter)
      Callbacks = addFilter(F, K == Filter ? FrameByteRuns{{0x40, 0x48}}
                                           : FrameByteRuns{{0x20, 0x28}});
    const MedVar Word = F.place(-0x28);
    if (K == Overwritten)
      F.store(Word, number(4));
    F.store(Word, number(5));
    // Without places of their own the arguments past the registers have a word
    // each.
    F.pass({First, Second, number(3), number(4), number(5)},
           K == ByPosition ? 0 : 1);
    if (K == Reads)
      F.store(number(Variables), F.load(Word));
    // A floating result leaves in its register, and no operand reads it.
    const MedVar Result = reg(90, getTargetRegInfo(Arch::X64).FPReturnReg, 1);
    F.Func.ReturnsNoValue = K != Returns && K != ReturnsEither;
    if (K == Returns)
      F.add(NdOp::LOAD, Result, {Word});
    if (K >= Reused && K <= ReusedAsHome)
      F.store(Word, number(6));
    if (K == ReusedLater)
      F.block({0});
    if (K == ReusedAsHome) {
      F.moveStack(-0x40);
      F.pass({First});
      F.moveStack(-0x48);
    }
    F.pass({F.place(-0x10)}, 0, "sub_140009000",
           K < ReusedByGuess || K > ReusedAsHome);
    if (K == ReturnsEither) {
      const MedVar Read = F.load(Word);
      const int Then = F.block({0});
      F.block({0, Then});
      F.join({{0, Read}, {Then, number(0)}});
      F.Func.Blocks.back().Phis.back().Output = Result;
    }
    F.add(NdOp::RETURN, none(), {});
    std::string Text =
        text(settleFrameRegions(F.Func, {}, image(), Callbacks)->Regions);
    for (const MedOp &Op : F.Func.Blocks[0].Ops)
      if (Op.Opcode == NdOp::STORE && Op.Inputs[0] == Word)
        Text += Op.PrologueSave ? " hidden" : " kept";
    return Text;
  };
  EXPECT_EQ(Built(Passes), "[-32,0) hidden");
  EXPECT_EQ(Built(ByPosition), "[-32,0) hidden");
  EXPECT_EQ(Built(Overwritten), "[-32,0) hidden hidden");
  // Nor does a store matter there that reaches no call which takes the word,
  // as far as the calls say what they take.
  EXPECT_EQ(Built(Reused), "[-32,0) hidden hidden");
  // Where the function goes on to use the word, it is an object of its own.
  EXPECT_EQ(Built(ReusedByGuess), "[-40,-32)[-32,0) kept kept");
  EXPECT_EQ(Built(ReusedLater), "[-40,-32)[-32,0) kept kept");
  // The home slots of a callee are no words it takes.
  EXPECT_EQ(Built(ReusedAsHome), "[-40,-32)[-32,0) kept kept");
  EXPECT_EQ(Built(Reads), "[-40,-32)[-32,0) kept");
  EXPECT_EQ(Built(Returns), "[-40,-32)[-32,0) kept");
  EXPECT_EQ(Built(ReturnsEither), "[-40,-32)[-32,0) kept");
  // A handler no one knows may read the frame, one that only tests the stack
  // guard does not, and of a filter it is known.
  EXPECT_EQ(Built(CookieHandler), "[-32,0) hidden");
  EXPECT_EQ(Built(UnknownHandler), "[-40,-32)[-32,0) kept");
  EXPECT_EQ(Built(Filter), "[-32,0) hidden");
  EXPECT_EQ(Built(ReadingFilter), "[-40,-32)[-32,0) kept");
}

TEST(MedFrameRegions, WhatStaysWhereACalleeTakesWordsStandsAlone) {
  // The function reads the fifth argument back, or part of it: a word that
  // stays in memory, and that nothing else is part of.
  enum Kind {
    Alone,
    Indexes,
    Part,
    Pair,
    Across,
    HandsIt,
    HandsBelow,
    HandsNext,
    Later,
    LaterHome,
    LaterHands,
    Guessed
  };
  const auto Regions = [](Kind K) {
    Frame F;
    F.moveStack(-0x48);
    const MedVar Word = F.place(-0x28);
    if (K == Part)
      F.store(Word, MedVar::makeConst(5, 1));
    else
      F.store(Word, number(5));
    if (K == Pair)
      F.store(F.place(-0x20), number(6));
    if (K == Across)
      F.store(F.place(-0x24), number(6));
    F.pass({First, Second, number(3), number(4), number(5)},
           K == Pair || K == HandsNext ? 2 : 1, "sub_140009000", K != Guessed);
    F.store(number(Variables), F.load(Word));
    if (K == Pair)
      F.store(number(Variables), F.load(F.place(-0x20)));
    if (K == HandsIt || K == HandsBelow)
      F.pass({F.place(K == HandsIt ? -0x28 : -0x48)});
    if (K == HandsNext)
      F.pass({F.place(-0x20)});
    // More room may be an object's that reaches over the words of before.
    if (K == Later || K == LaterHome || K == LaterHands)
      F.moveStack(-0x68);
    if (K == LaterHome)
      F.store(number(Variables), F.load(F.place(-0x40)));
    if (K == Later || K == LaterHome)
      F.pass({First});
    else
      F.pass({F.place(-0x10)});
    if (K == Indexes)
      F.store(F.plus(F.place(-0x10), Second), number(1));
    return regions(F);
  };
  EXPECT_EQ(Regions(Alone), "[-40,-32)[-32,0)");
  EXPECT_EQ(Regions(Part), "[-40,-32)[-32,0)");
  EXPECT_EQ(Regions(Pair), "[-40,-24)[-24,0)");
  // No index leads there either.
  EXPECT_EQ(Regions(Indexes), "[-40,-32)[-32,0)");
  // Not a word that reaches past what the callee takes, or that an address
  // may lead to.
  EXPECT_EQ(Regions(Across), "[-40,0)");
  EXPECT_EQ(Regions(HandsIt), "[-40,0)");
  EXPECT_EQ(Regions(HandsBelow), "[-72,0)");
  // The address of the next word is no address of this one.
  EXPECT_EQ(Regions(HandsNext), "[-40,-32)[-32,0)");
  EXPECT_EQ(Regions(Later), "[-40,-32)");
  // Nor what the callee may have left below it.
  EXPECT_EQ(Regions(LaterHome), "[-64,-40)[-40,-32)");
  EXPECT_EQ(Regions(LaterHands), "[-40,0)");
  EXPECT_EQ(Regions(Guessed), "[-40,0)");
}

TEST(MedFrameRegions, AWordReachedThroughAnInteriorPointerStaysWithIt) {
  // Keep each word in memory by reading it after the call. An incoming
  // pointer can reach back over the gap to a home or a counted argument.
  for (const bool Home : {true, false}) {
    for (const auto Use :
         {FrameBorrow::Forward, FrameBorrow::Memory, FrameBorrow::Unknown}) {
      SCOPED_TRACE(Home);
      SCOPED_TRACE(int(Use));
      Frame F;
      F.moveStack(-88);
      const auto Word = F.place(Home ? -72 : -56);
      F.store(Word, number(7));
      const auto Pointer = F.place(-40);
      if (Home)
        F.pass({Pointer});
      else
        F.pass({Pointer, Second, number(3), number(4), number(7)}, 1);
      F.store(number(Variables), F.load(Word));
      F.add(NdOp::RETURN, none(), {});
      const auto Objects = settleFrameRegions(F.Func, {}, image(), {}, {Use});
      ASSERT_TRUE(Objects);
      if (Use == FrameBorrow::Forward) {
        ASSERT_EQ(Objects->Regions.size(), 2u);
        EXPECT_EQ(Objects->Regions.front().Begin, Home ? -72 : -56);
        EXPECT_EQ(Objects->Regions.front().End, Home ? -64 : -48);
        EXPECT_LE(Objects->Regions.back().Begin, -40);
      } else {
        EXPECT_EQ(text(Objects->Regions), Home ? "[-72,0)" : "[-56,0)");
      }
    }
  }
}

TEST(MedFrameRegions, WhatAHandlerReadsIsAnObject) {
  Frame F;
  F.moveStack(-0x48);
  F.pass({First});
  const auto Callbacks = addFilter(F, {{0x30, 0x34}});
  F.add(NdOp::RETURN, none(), {});
  EXPECT_EQ(text(settleFrameRegions(F.Func, {}, image(), Callbacks)->Regions),
            "[-40,0)");
}

TEST(MedFrameRegions, AListedVeneerDoesNotChangeTheBorrow) {
  enum Binding { Omitted, Listed, Patched, SlotAsCode };
  for (Binding Which : {Omitted, Listed, Patched, SlotAsCode}) {
    SCOPED_TRACE(Which);
    Frame F;
    F.moveStack(-88);
    const auto Object = F.place(-40);
    F.store(F.place(-56), Object);
    F.pass({number(1), number(2), number(3), number(4), Object}, 1,
           "take_record");
    F.add(NdOp::RETURN, none(), {});
    const va_t Target = F.Func.CallInfos.front().TargetAddr;
    auto Image = importing("take_record");
    Image.Format = BinaryFormat::COFF;
    auto &Import = Image.Imports.front();
    Import.Module = "example.dll";
    Import.IATAddr = Target + 0x1000;
    if (Which == Patched)
      Image.BytePatchRanges.emplace_back(Target, 1);
    if (Which == SlotAsCode) {
      Image.ImportStubIndices.clear();
      Import.IATAddr = Target;
    }
    Frame Stub;
    Stub.Func.Entry = Target;
    Stub.add(NdOp::INDIR_CALL, none(), {number(Import.IATAddr)});
    Stub.Func.Blocks.front().Ops.back().IsTailCall = true;
    std::map<va_t, const MedFunc *> Callees;
    if (Which != Omitted)
      Callees.emplace(Target, &Stub.Func);
    const auto Borrows = collectFrameBorrows(F.Func, Image, Callees);
    const bool Bound = Which == Listed || Which == Omitted;
    ASSERT_EQ(Borrows.size(), 1u);
    EXPECT_EQ(Borrows.front(),
              Bound ? FrameBorrow::Import : FrameBorrow::Unknown);
    const auto Objects = settleFrameRegions(F.Func, {}, Image, {}, Borrows);
    ASSERT_TRUE(Objects);
    EXPECT_EQ(text(Objects->Regions), Bound ? "[-48,0)" : "[-56,0)");
  }
}

TEST(MedFrameRegions, ATransferBoundsBothBuffersButNotAnotherBorrow) {
  enum Use {
    Copy,
    Reversed,
    Dynamic,
    Empty,
    TooLarge,
    OtherModule,
    Result,
    OtherBorrow,
    LaterStore,
    WrongTarget,
    Unbound
  };
  for (Use Which : {Copy, Reversed, Dynamic, Empty, TooLarge, OtherModule,
                    Result, OtherBorrow, LaterStore, WrongTarget, Unbound}) {
    SCOPED_TRACE(Which);
    Frame F;
    F.moveStack(-0x58);
    F.save(x86reg::RBX, -8);
    const MedVar A = F.place(-56), B = F.place(-32);
    const MedVar Size = Which == Dynamic
                            ? First
                            : number(Which == Empty      ? 0
                                     : Which == TooLarge ? UINT64_MAX
                                                         : 11);
    F.pass({Which == Reversed ? B : A, Which == Reversed ? A : B, Size}, 0,
           "RtlMoveMemory");
    auto &Call = F.Func.CallInfos.back();
    Call.ArgumentsFromPrototype = true;
    Call.IsIndirect = true;
    auto &Site = F.Func.Blocks.front().Ops.back();
    Site.Opcode = NdOp::INDIR_CALL;
    if (Which == WrongTarget)
      Site.Inputs[0] = number(Call.TargetAddr + 8);
    if (Which == Unbound)
      Site.addInput(B);
    BinaryImage Image = image();
    Image.Imports.push_back({Which == OtherModule ? "fixture.dll" : "ntdll.dll",
                             Call.TargetName, 0, Call.TargetAddr});
    if (Which == Result) {
      const MedVar Returned = Site.Output;
      F.store(F.place(-48), Returned);
    }
    if (Which == LaterStore)
      F.store(F.place(-12), MedVar::makeConst(1, 2));
    if (Which == OtherBorrow)
      F.pass({B});
    const std::string Expected = Which == Copy || Which == Reversed
                                     ? "[-56,-21)"
                                 : Which == LaterStore ? "[-56,-10)"
                                                       : "[-56,-8)";
    const auto Objects = settled(F, Image);
    ASSERT_TRUE(Objects);
    EXPECT_FALSE(Objects->ByNumber);
    EXPECT_EQ(text(Objects->Regions), Expected);
    ASSERT_EQ(Objects->Regions.size(), 1u);
    const bool MemoryOnly = Which == Copy || Which == Reversed ||
                            Which == Dynamic || Which == LaterStore;
    EXPECT_EQ(Objects->Regions.front().BorrowAlignment, MemoryOnly ? 0u : 16u);
  }
}

TEST(MedFrameRegions, AVariableTransferKeepsSpaceButDoesNotReadPointerBits) {
  // A reloaded count leaves the end open, even after a bounded copy.
  // Only the buffer operands of a verified transfer are memory-only.
  enum Use { Recovered, Physical, NarrowCount, AsCount, AsFill, Result };
  for (Use Which :
       {Recovered, Physical, NarrowCount, AsCount, AsFill, Result}) {
    SCOPED_TRACE(Which);
    Frame F;
    F.Func.CC = CallingConv::SysV_AMD64;
    F.moveStack(-72);
    const auto Buffer = F.place(-64);
    const auto Name = Which == AsFill ? "memset" : "memcpy";
    F.pass({Buffer, Which == AsFill ? number(0) : First, number(8)}, 0, Name);
    F.Func.CallInfos.back().ArgumentsFromPrototype = true;
    const auto Count = F.load(Second, Which == NarrowCount ? 4 : 8);
    F.pass({Buffer, Which == AsFill ? Buffer : First,
            Which == AsCount ? Buffer : Count},
           0, Name);
    auto &Call = F.Func.CallInfos.back();
    Call.ArgumentsFromPrototype = true;
    auto &Site = F.Func.Blocks.front().Ops.back();
    if (Which == Physical) {
      for (const auto &Arg : Call.Args)
        Site.addInput(Arg);
      Site.CalleeRegisterArgs = 3;
      Site.CalleeStackArgs = 0;
      F.Func.CallInfos.pop_back();
    }
    if (Which == Result) {
      const auto Returned = Site.Output;
      F.store(F.place(-48), Returned);
    }
    const auto Objects = settled(F, importing(Name));
    ASSERT_TRUE(Objects);
    ASSERT_EQ(Objects->Regions.size(), 1u);
    EXPECT_EQ(text(Objects->Regions), "[-72,0)");
    EXPECT_EQ(Objects->Regions.front().BorrowAlignment,
              Which == Recovered || Which == Physical ? 0u : 16u);
  }
}

TEST(MedFrameRegions, AnImportedByteCountNeedsAProvedBinding) {
  enum Binding { Stub, Missing, Override, Guessed, WrongCount, Tail };
  for (Binding Which : {Stub, Missing, Override, Guessed, WrongCount, Tail}) {
    SCOPED_TRACE(Which);
    Frame F;
    F.Func.CC = CallingConv::SysV_AMD64;
    F.moveStack(-72);
    const auto Buffer = F.place(-72);
    F.pass({Buffer, number(0), number(23)}, 0, "memset");
    auto &Call = F.Func.CallInfos.back();
    Call.ArgumentsFromPrototype = Which != Guessed;
    auto &Site = F.Func.Blocks.front().Ops.back();
    Site.IsTailCall = Which == Tail;
    if (Which == WrongCount) {
      Site.addInput(Buffer);
      Site.addInput(number(0));
      Site.addInput(number(29));
    }
    BinaryImage Image = importing("memset");
    if (Which == Missing)
      Image.ImportStubIndices.clear();
    std::set<va_t> Overrides;
    if (Which == Override)
      Overrides.insert(Call.TargetAddr);
    F.add(NdOp::RETURN, none(), {});
    const auto Objects =
        settleFrameRegions(F.Func, {}, Image, {}, {}, Overrides);
    ASSERT_TRUE(Objects);
    EXPECT_EQ(text(Objects->Regions), Which == Stub ? "[-72,-49)" : "[-72,0)");
  }
}

TEST(MedFrameRegions, ATransferCanHaveOnlyItsPhysicalOperands) {
  // A complete register summary can be the only argument list the
  // region pass sees. A partial or variadic summary does not bind it.
  enum Binding {
    Full,
    Partial,
    Stack,
    Vector,
    Variadic,
    NoImport,
    Override,
    Result
  };
  for (Binding Which :
       {Full, Partial, Stack, Vector, Variadic, NoImport, Override, Result}) {
    SCOPED_TRACE(Which);
    Frame F;
    F.Func.CC = CallingConv::SysV_AMD64;
    F.moveStack(-72);
    const auto Destination = F.place(-64), Source = F.place(-40);
    constexpr va_t Target = 0x140009000;
    const auto Returned =
        F.add(NdOp::CALL, F.value(),
              {number(Target), Destination, Source, number(9)});
    auto &Site = F.Func.Blocks.front().Ops.back();
    Site.CalleeRegisterArgs = Which == Partial ? 2 : 3;
    Site.CalleeStackArgs = Which == Stack ? 4 : 0;
    Site.CalleeVectorArgs = Which == Vector ? 1 : 0;
    if (Which == Variadic)
      Site.CalleeVariadicFrom = 2;
    if (Which == Result)
      F.store(F.place(-48), Returned);
    BinaryImage Image = importing("memmove");
    if (Which == NoImport)
      Image.ImportStubIndices.clear();
    std::set<va_t> Overrides;
    if (Which == Override)
      Overrides.insert(Target);
    F.add(NdOp::RETURN, none(), {});
    const auto Objects =
        settleFrameRegions(F.Func, {}, Image, {}, {}, Overrides);
    ASSERT_TRUE(Objects);
    EXPECT_EQ(text(Objects->Regions), Which == Full ? "[-72,-31)" : "[-72,0)");
  }
}

TEST(MedFrameRegions, AnIndirectTransferMustLoadTheBoundSlot) {
  enum Binding { Loaded, OtherSlot, Narrow, OtherSpace, Direct };
  for (Binding Which : {Loaded, OtherSlot, Narrow, OtherSpace, Direct}) {
    SCOPED_TRACE(Which);
    Frame F;
    F.moveStack(-0x58);
    const auto A = F.place(-56), B = F.place(-32);
    constexpr va_t Slot = 0x140009000;
    const auto Address = F.add(NdOp::COPY, F.value(),
                               {number(Which == OtherSlot ? Slot + 8 : Slot)});
    const auto LoadedWord = F.load(Address, Which == Narrow ? 4 : 8);
    if (Which == OtherSpace)
      F.Func.Blocks.front().Ops.back().MemoryAddressSpace =
          NdMemoryAddressSpace::X86GS;
    const auto Target = F.add(NdOp::COPY, F.value(), {LoadedWord});
    F.pass({A, B, number(11)}, 0, "memmove");
    auto &Call = F.Func.CallInfos.back();
    Call.ArgumentsFromPrototype = true;
    Call.IsIndirect = Which != Direct;
    auto &Site = F.Func.Blocks.front().Ops.back();
    if (Call.IsIndirect)
      Site.Opcode = NdOp::INDIR_CALL;
    Site.Inputs[0] = Target;
    BinaryImage Image = image();
    Image.Imports.push_back({"msvcrt.dll", "memmove", 0, Slot});
    EXPECT_EQ(regions(F, Image), Which == Loaded ? "[-56,-21)" : "[-56,0)");
  }
}

TEST(MedFrameRegions, CountedTransfersKeepTheirFullReach) {
  // Two transfers may use the same pointer to reach different bytes.
  // The earlier, wider use here also spans a saved word.
  Frame F;
  F.Func.CC = CallingConv::SysV_AMD64;
  F.moveStack(-72);
  F.save(x86reg::RBX, -40);
  const auto Buffer = F.place(-64);
  for (uint64_t Bytes : {39, 7}) {
    F.pass({Buffer, number(0), number(Bytes)}, 0, "memset");
    F.Func.CallInfos.back().ArgumentsFromPrototype = true;
  }
  EXPECT_EQ(regions(F, importing("memset")), "[-72,-25)");
}

TEST(MedFrameRegions, TheSameOperandHasOnlyOneBorrow) {
  // A call can carry a register input both on the operation and in its
  // recovered arguments. A proof for one position does not cover another
  // use of the same value, or a narrower view of its bits.
  enum Kind { List, Both, OtherPosition, Narrow, OnlyOperation };
  for (Kind K : {List, Both, OtherPosition, Narrow, OnlyOperation}) {
    SCOPED_TRACE(K);
    Frame F;
    F.moveStack(-0x68);
    const MedVar Record = F.place(-0x30);
    const MedVar Slot = F.place(-0x48);
    const size_t Store = F.Func.Blocks.front().Ops.size();
    F.store(Slot, number(9));
    F.pass({Record, Second, number(3), number(4), number(9)}, 1,
           "sub_140009000", false);
    auto &Site = F.Func.Blocks.front().Ops.back();
    if (K != List) {
      auto Input = Record;
      if (K == Narrow)
        Input.Size /= 2;
      Site.addInput(Input);
      if (K == OtherPosition)
        Site.addInput(Record);
    }
    if (K == OnlyOperation)
      F.Func.CallInfos.clear();
    F.add(NdOp::RETURN, none(), {});
    const FrameRegions Objects =
        K == OnlyOperation ? settleFrameRegions(F.Func, {}, image(), {})
                           : settleFrameRegions(F.Func, {}, image(), {},
                                                {FrameBorrow::Forward});
    ASSERT_TRUE(Objects);
    ASSERT_EQ(Objects->Regions.size(), 1u);
    const bool OnlyForward = K == List || K == Both;
    EXPECT_EQ(Objects->Regions.front().Begin, OnlyForward ? -0x30 : -0x48);
    EXPECT_EQ(Objects->Regions.front().BorrowAlignment, OnlyForward ? 0u : 16u);
    EXPECT_EQ(F.Func.Blocks.front().Ops[Store].PrologueSave, OnlyForward);
  }
}

TEST(MedFrameRegions, AWordACallMayPassIsTheObjectAnAddressLeadsTo) {
  // `[rsp+20h]` looks like a fifth argument, and no one knows how many the
  // callee takes: the word may be of an object whose address goes on.
  enum Kind {
    Nothing,
    Above,
    Below,
    Apart,
    End,
    Indexes,
    IndexesApart,
    Pushes,
    Stores,
    OtherHomes
  };
  const auto Built = [](Kind K, bool Counted) {
    Frame F;
    const bool Moves = K == Pushes || K == Stores;
    F.moveStack(Moves ? -0x20 : -0x48);
    if (K == Apart || K == End || K == IndexesApart)
      F.save(x86reg::RBX, -0x20);
    MedVar Word = F.place(-0x28);
    if (Moves) {
      F.moveStack(-0x28);
      F.SameInstruction = K == Pushes;
      Word = F.SP;
    }
    const size_t At = F.Func.Blocks[0].Ops.size();
    F.store(Word, number(5));
    F.SameInstruction = false;
    if (Moves)
      F.moveStack(-0x48);
    F.pass({First, Second, number(3), number(4), number(5)}, 1, "sub_140009000",
           Counted);
    if (K == OtherHomes)
      F.moveStack(-0x30);
    if (K == Indexes || K == IndexesApart)
      F.store(F.plus(F.place(-0x10), Second), number(1));
    else if (K != Nothing)
      F.pass({F.place(K == Below ? -0x30 : K == End ? -0x20 : -0x10)});
    const std::string Text = regions(F);
    return Text + (F.Func.Blocks[0].Ops[At].PrologueSave ? " hidden" : " kept");
  };
  // The word above the home slots is the callee's where that is known.
  EXPECT_EQ(Built(Nothing, true), " hidden");
  EXPECT_EQ(Built(Above, true), "[-32,0) hidden");
  EXPECT_EQ(Built(Apart, true), "[-24,0) hidden");
  EXPECT_EQ(Built(Pushes, true), "[-32,0) hidden");
  EXPECT_EQ(Built(Indexes, true), "[-32,0) hidden");
  // An object below goes on into it all the same: calls take turns there.
  EXPECT_EQ(Built(Below, true), "[-48,0) kept");
  // A guess stands where no address leads: a saved register lies between, or
  // the store itself makes the word.
  EXPECT_EQ(Built(Nothing, false), " hidden");
  EXPECT_EQ(Built(Apart, false), "[-24,0) hidden");
  EXPECT_EQ(Built(Pushes, false), "[-32,0) hidden");
  EXPECT_EQ(Built(Above, false), "[-40,0) kept");
  EXPECT_EQ(Built(Stores, false), "[-40,0) kept");
  EXPECT_EQ(Built(Below, false), "[-48,0) kept");
  // The address behind the word ends an object there.
  EXPECT_EQ(Built(End, false), "[-40,-32) kept");
  // An index picks a word wherever it starts.
  EXPECT_EQ(Built(Indexes, false), "[-40,0) kept");
  EXPECT_EQ(Built(IndexesApart, false), "[-40,0) kept");
  // The home slots of another call's callee are no words that callee takes.
  EXPECT_EQ(Built(OtherHomes, false), "[-40,0) kept");

  // What lies below a saved register is no part of an object above it.
  Frame F;
  F.Func.CC = CallingConv::SysV_AMD64;
  F.moveStack(-0x40);
  F.pass({F.place(-0x40)});
  F.save(x86reg::RBX, -0x30);
  F.moveStack(-0x28);
  F.store(F.SP, number(7));
  F.pass({}, 1, "sub_140009000", /*Counted=*/false);
  EXPECT_EQ(regions(F, image(BinaryFormat::ELF)), "[-64,-48)");
}

TEST(MedFrameRegions, ANarrowReadTakesItsPartInTheTargetsByteOrder) {
  // The callee reads four bytes of its ninth argument.
  for (const Arch TheArch : {Arch::MIPS64EL, Arch::MIPS64})
    for (const int64_t At : {0, 4}) {
      Frame F;
      F.SP = stackPointer(TheArch);
      F.Func.CC = CallingConv::Unknown;
      F.moveStack(-0x40);
      F.store(F.SP, First);
      const size_t Read = F.Func.Blocks[0].Ops.size() + 1;
      const MedVar Part = F.load(F.place(-0x40 + At), 4);
      F.SameInstruction = true;
      F.pass({First, First, First, First, First, First, First, First, Part}, 1);
      F.SameInstruction = false;
      EXPECT_EQ(regions(F, importing("free", TheArch)), "");
      const MedOp &Op = F.Func.Blocks[0].Ops[Read];
      ASSERT_EQ(Op.Opcode, NdOp::SUBBYTES);
      EXPECT_EQ(Op.Inputs[0], First);
      // SUBBYTES counts from the least significant byte.
      EXPECT_EQ(Op.Inputs[1].ConstVal,
                uint64_t(TheArch == Arch::MIPS64EL ? At : 4 - At));
    }
}

TEST(MedFrameRegions, ACallsReadOfAWordFindsWhatEveryWayStoredThere) {
  // The callee's own read of its fifth argument, where the call stands.
  enum Kind { Once, Narrow, SameEachWay, OtherEachWay, Part, Called, Pad };
  const auto Built = [](Kind K) {
    Frame F;
    F.moveStack(-0x48);
    const MedVar Word = F.place(-0x28), Half = F.place(-0x24);
    F.store(Word, First);
    if (K == Part)
      F.store(Half, MedVar::makeConst(1, 4));
    if (K == SameEachWay || K == OtherEachWay || K == Pad) {
      const int Then = F.block({0});
      F.store(Word, K == OtherEachWay ? Second : First);
      F.block({0, Then});
      if (K == Pad)
        F.Func.Blocks.back().ExceptionalPreds.resize(1);
    }
    if (K == Called)
      F.pass({First, Second, number(3), number(4), First}, 1);
    const size_t Block = F.At, At = F.Func.Blocks[Block].Ops.size();
    const MedVar Read = F.load(Word, K == Narrow ? 4 : 8);
    F.SameInstruction = true;
    F.pass({First, Second, number(3), number(4), Read}, 1);
    F.SameInstruction = false;
    F.pass({F.place(-0x10)});
    const std::string Text = regions(F);
    const MedOp &Op = F.Func.Blocks[Block].Ops[At];
    return Text +
           (Op.Opcode == NdOp::COPY       ? " copies"
            : Op.Opcode == NdOp::SUBBYTES ? " cuts"
                                          : " loads") +
           (Op.Inputs[0] == First ? " the first" : "");
  };
  EXPECT_EQ(Built(Once), "[-32,0) copies the first");
  EXPECT_EQ(Built(Narrow), "[-32,0) cuts the first");
  EXPECT_EQ(Built(SameEachWay), "[-32,0) copies the first");
  // A word that stays in memory is an object of its own.
  EXPECT_EQ(Built(OtherEachWay), "[-40,-32)[-32,0) loads");
  EXPECT_EQ(Built(Part), "[-40,-32)[-32,0) loads");
  // The callee owns the word it was passed.
  EXPECT_EQ(Built(Called), "[-40,-32)[-32,0) loads");
  // Which stores a throwing call left behind no one says.
  EXPECT_EQ(Built(Pad), "[-40,-32)[-32,0) loads");
}

TEST(MedFrameRegions, TheStackGuardIsNoNeighbourOfTheBufferItGuards) {
  enum Kind { Guard, Copied, Plain, OtherValue, Handed, Hashes };
  const auto Regions = [](Kind K) {
    BinaryImage Image = image();
    Image.Base = Variables - 0x3000;
    Image.DynInfo.SecurityCookieRVA = 0x3008;
    Frame F;
    F.moveStack(-0x58);
    const auto Copy = [&](const MedVar &V) {
      return K == Copied ? F.add(NdOp::COPY, F.value(), {V}) : V;
    };
    const MedVar Cookie =
        Copy(F.load(Copy(number(Variables + (K == OtherValue ? 0x10 : 8)))));
    const MedVar Mixed =
        K == Plain ? Cookie : F.add(NdOp::INT_XOR, F.value(), {Cookie, F.SP});
    F.store(F.place(-0x10), Copy(Mixed));
    F.pass({F.place(-0x38)});
    if (K == Handed)
      F.pass({F.place(-0x10)});
    if (K == Hashes)
      F.store(
          F.plus(F.add(NdOp::INT_RIGHT, F.value(), {F.place(-0x38), number(4)}),
                 number(Variables)),
          number(1));
    const MedVar Read = Copy(F.load(F.place(-0x10)));
    F.pass({K == Plain ? Read : F.add(NdOp::INT_XOR, F.value(), {Read, F.SP})});
    return regions(F, Image);
  };
  EXPECT_EQ(Regions(Guard), "[-56,-16)[-16,-8)");
  EXPECT_EQ(Regions(Copied), "[-56,-16)[-16,-8)");
  // A word that only holds the image's cookie is a variable. So is a mix of
  // another value, which the callee may undo to find the place it was made of.
  EXPECT_EQ(Regions(Plain), "[-56,0)");
  EXPECT_EQ(Regions(OtherValue), "by number [-88,0)");
  // Nor is it the guard's alone where a callee gets its address.
  EXPECT_EQ(Regions(Handed), "[-56,0)");
  // The guard's mix leads to no memory, whatever else does.
  EXPECT_EQ(Regions(Hashes), "by number [-56,-16)[-16,-8)");
}

TEST(MedFrameRegions, WhereTwoRegionsMeetAnAddressMeansEither) {
  // `end == buf + sizeof buf`: the end is the guard's own place, and a callee
  // that got the buffer made the other address.
  enum Kind { Unknown, Constant, Unread, Alone };
  const auto Regions = [](Kind K) {
    BinaryImage Image = image();
    Image.Base = Variables - 0x3000;
    Image.DynInfo.SecurityCookieRVA = 0x3008;
    Frame F;
    F.moveStack(-0x58);
    const MedVar Cookie = F.load(number(Variables + 8));
    F.store(F.place(-0x10), F.add(NdOp::INT_XOR, F.value(), {Cookie, F.SP}));
    if (K == Alone)
      F.store(F.place(-0x38), number(1));
    else
      F.pass({F.place(-0x38)});
    const MedVar Same =
        F.add(NdOp::INT_EQUAL, F.value(1),
              {F.place(-0x10), K == Constant ? number(0) : Second});
    if (K != Unread)
      F.store(number(Variables), Same);
    F.pass({F.add(NdOp::INT_XOR, F.value(), {F.load(F.place(-0x10)), F.SP})});
    return regions(F, Image);
  };
  EXPECT_EQ(Regions(Unknown), "[-56,-8)");
  EXPECT_EQ(Regions(Constant), "[-56,-16)[-16,-8)");
  EXPECT_EQ(Regions(Unread), "[-56,-16)[-16,-8)");
  // No address of the first object went on, which could have come back.
  EXPECT_EQ(Regions(Alone), "[-56,-16)[-16,-8)");
}

TEST(MedFrameRegions, ASystemLibrarysGuardIsNoNeighbourEither) {
  // GCC and Clang copy a word of the library, or of the thread, into the frame
  // and leave for __stack_chk_fail where the two differ.
  enum Kind {
    Library,
    Subtracted,
    Negated,
    Copied,
    LocalReport,
    OtherReport,
    OwnReport,
    PatchedReport,
    Thread,
    OtherThreadWord,
    OtherRoutine,
    OtherBranch,
    TwoWords,
    Handed,
    Overwritten
  };
  const auto Regions = [](Kind K, Arch TheArch) {
    const bool InThread = K == Thread || K == OtherThreadWord;
    const uint64_t Slot =
        (TheArch == Arch::X86 ? 0x14 : 0x28) + (K == OtherThreadWord ? 8 : 0);
    Frame F;
    F.SP = stackPointer(TheArch);
    F.Func.CC = CallingConv::Unknown;
    const uint16_t Word = F.SP.Size;
    const auto Guard = [&] {
      const MedVar Value = F.load(
          InThread ? MedVar::makeConst(Slot, Word) : number(Variables), Word);
      if (InThread)
        F.Func.Blocks[F.At].Ops.back().MemoryAddressSpace =
            TheArch == Arch::X86 ? NdMemoryAddressSpace::X86GS
                                 : NdMemoryAddressSpace::X86FS;
      return Value;
    };
    F.moveStack(-0x48);
    F.store(F.place(-0x10), Guard());
    F.store(F.place(-0x20), MedVar::makeConst(1, Word));
    F.pass({F.place(-0x38)}, 0, "fill");
    // Any other routine than the stub's.
    F.Func.CallInfos.back().TargetAddr = Entry + 0x800;
    if (K == Handed)
      F.pass({F.place(-0x10)}, 0, "fill");
    if (K == Overwritten)
      F.store(F.place(-0x0F), MedVar::makeConst(1, 1));
    MedVar Kept = F.load(F.place(-0x10), Word);
    if (K == Copied)
      Kept = F.add(NdOp::COPY, F.value(Word), {Kept});
    const MedVar Now = K == TwoWords ? F.load(F.place(-0x20), Word) : Guard();
    MedVar Test;
    if (K == Subtracted) {
      const MedVar Zero = MedVar::makeConst(0, Word);
      Test = F.add(NdOp::INT_NOTEQUAL, F.value(1),
                   {F.add(NdOp::INT_SUB, F.value(Word), {Kept, Now}), Zero});
    } else {
      Test = F.add(NdOp::INT_EQUAL, F.value(1), {Now, Kept});
      if (K == Negated)
        Test = F.add(NdOp::BOOL_NOT, F.value(1), {Test});
      if (K == Copied)
        Test = F.add(NdOp::COPY, F.value(1), {Test});
    }
    F.add(NdOp::COND_BR, none(), {number(0), Test});
    // Another branch leaves for the report.
    if (K == OtherBranch)
      F.block({0});
    F.block({static_cast<int>(F.At)});
    F.call("");
    F.block({0});
    BinaryImage Image = importing(InThread || K == OtherRoutine ? "abort"
                                  : K == LocalReport ? "__stack_chk_fail_local"
                                  : K == OtherReport ? "__stack_smash_handler"
                                                     : "__stack_chk_fail",
                                  TheArch);
    if (K == OwnReport || K == PatchedReport) {
      // The image has a C library of its own.
      Symbol &Report = Image.Symbols.emplace_back();
      Report.Name = Image.Imports.front().Name;
      Report.Addr = 0x140009000;
      Report.IsFunc = true;
      Image.Imports.clear();
      Image.ImportStubIndices.clear();
      if (K == PatchedReport)
        Image.BytePatchRanges.emplace_back(Report.Addr, 1);
    }
    return regions(F, Image);
  };
  for (const Arch TheArch : {Arch::X64, Arch::X86, Arch::AArch64, Arch::ARM,
                             Arch::RISCV64, Arch::MIPS32EL}) {
    SCOPED_TRACE(static_cast<int>(TheArch));
    // MIPS leaves its callees the four words the stack pointer leads to.
    const std::string Begin = TheArch == Arch::MIPS32EL ? "[-56," : "[-72,";
    const int Word = getTargetRegInfo(TheArch).PointerSize;
    const std::string Apart =
        Begin + "-16)[-16," + std::to_string(Word - 16) + ")";
    for (const Kind K : {Library, Subtracted, Negated, Copied, LocalReport,
                         OtherReport, OwnReport})
      EXPECT_EQ(Regions(K, TheArch), Apart) << K;
    // What another routine is called for says nothing of the word, nor does
    // a comparison that decides something else, or one of two objects.
    for (const Kind K : {OtherRoutine, PatchedReport, OtherBranch, TwoWords})
      EXPECT_EQ(Regions(K, TheArch), Begin + "0)") << K;
    // The program has the address of this one, or writes into it.
    EXPECT_EQ(Regions(Handed, TheArch), Begin + "0)");
    EXPECT_EQ(Regions(Overwritten, TheArch), Begin + "0)");
  }
  // On x86 the thread's own word tells the guard in an image without names.
  EXPECT_EQ(Regions(Thread, Arch::X64), "[-72,-16)[-16,-8)");
  EXPECT_EQ(Regions(Thread, Arch::X86), "[-72,-16)[-16,-12)");
  for (const Arch TheArch : {Arch::X64, Arch::X86})
    EXPECT_EQ(Regions(OtherThreadWord, TheArch), "[-72,0)");
}

TEST(MedFrameRegions, AGuardReadThroughAJoinedBaseStaysWithItsObject) {
  // Both incoming bases have the same displacement. A C projection can
  // still carry the joined base at run time, e.g. after a loop.
  enum Kind { Direct, Joined, Selected };
  const auto Layout = [](Kind K) {
    Frame F;
    F.Func.CC = CallingConv::SysV_AMD64;
    F.moveStack(-0x48);
    const auto ThreadWord = [&] {
      const MedVar Guard = F.load(number(0x28));
      F.Func.Blocks[F.At].Ops.back().MemoryAddressSpace =
          NdMemoryAddressSpace::X86FS;
      return Guard;
    };
    F.store(F.place(-0x10), ThreadWord());
    const auto First = F.place(-0x38);
    const auto Second = F.place(-0x38);
    MedVar Base;
    if (K == Selected) {
      const auto Test = F.add(NdOp::INT_EQUAL, F.value(1),
                              {F.load(F.place(-0x20)), number(0)});
      Base = F.add(NdOp::SELECT, F.value(), {Test, First, Second});
    } else {
      const auto L = F.block({0});
      const auto R = F.block({0});
      F.block({L, R});
      Base = F.join({{L, First}, {R, Second}});
    }
    F.store(Base, number(1));
    const auto Slot =
        K != Direct ? F.add(NdOp::INT_ADD, F.value(), {Base, number(0x28)})
                    : F.place(-0x10);
    const auto Saved = F.load(Slot);
    const auto Test = F.add(NdOp::INT_EQUAL, F.value(1), {ThreadWord(), Saved});
    F.add(NdOp::COND_BR, none(), {number(0), Test});
    const auto Branch = static_cast<int>(F.At);
    F.block({Branch});
    F.call("");
    F.block({Branch});
    return regions(F, importing("__stack_chk_fail"));
  };
  EXPECT_EQ(Layout(Direct), "[-72,-16)[-16,-8)");
  EXPECT_EQ(Layout(Joined), "[-72,0)");
  EXPECT_EQ(Layout(Selected), "[-72,0)");
}

TEST(MedFrameRegions, EqualBaseJoinsDoNotRepeatedlyWalkTheSuffix) {
  // Each diamond can use the previous address or recompute it. Walking
  // all remaining diamonds at each join would exhaust the frame budget.
  Frame F;
  F.Func.CC = CallingConv::SysV_AMD64;
  F.moveStack(-0x48);
  MedVar Base = F.place(-0x38);
  for (unsigned I = 0; I < 768; ++I) {
    const auto From = static_cast<int>(F.At);
    const auto Left = F.block({From});
    const auto Right = F.block({From});
    const auto Again = F.place(-0x38);
    F.block({Left, Right});
    Base = F.join({{Left, Base}, {Right, Again}});
    F.store(Base, number(I));
  }
  EXPECT_EQ(regions(F), "[-72,0)");
}

TEST(MedFrameRegions, AGuardOnlyStoredIsOneWhereNothingLeaves) {
  // A function that ends in a call that never returns compares no guard, and
  // a program's own copy of the thread's word looks the same where it returns.
  enum Kind { Stays, OtherWord, Returns, Jumps, TailCalls, StoredOver };
  const auto Regions = [](Kind K) {
    Frame F;
    F.Func.CC = CallingConv::SysV_AMD64;
    F.moveStack(-0x48);
    const MedVar Guard = F.load(number(0x28));
    F.Func.Blocks[0].Ops.back().MemoryAddressSpace =
        NdMemoryAddressSpace::X86FS;
    F.store(F.place(-0x10), Guard);
    if (K == StoredOver) {
      F.Func.Blocks[0].Ops.back().Dead = true;
      F.store(F.place(-0x10), number(1));
    }
    if (K == OtherWord)
      F.store(F.place(-0x20), number(1));
    F.pass({F.place(-0x38)}, 0, "fill");
    if (K == Returns)
      F.add(NdOp::RETURN, none(), {});
    if (K == Jumps)
      F.add(NdOp::BRANCH, none(), {number(0x140009000)});
    if (K == TailCalls) {
      F.pass({});
      F.Func.Blocks[0].Ops.back().IsTailCall = true;
    }
    return text(
        settleFrameRegions(F.Func, {}, importing("abort"), {})->Regions);
  };
  // The other words of the frame are objects as before.
  for (const Kind K : {Stays, OtherWord})
    EXPECT_EQ(Regions(K), "[-72,-16)[-16,-8)") << K;
  for (const Kind K : {Returns, Jumps, TailCalls, StoredOver})
    EXPECT_EQ(Regions(K), "[-72,0)") << K;
}

TEST(MedFrameRegions, APredicatedEpilogueLeavesTheFrameItsPlaces) {
  // `cmp r0, #0; addeq sp, sp, #32; popeq {pc}`, and the object is used where
  // the test failed.
  enum Kind { Decided, OtherTest, BeforeTheTest };
  const auto Regions = [](Kind K) {
    const Arch ARM32 = Arch::ARM;
    Frame F;
    F.SP = stackPointer(ARM32);
    F.Func.CC = CallingConv::ARM_AAPCS;
    const auto Argument = [&](int Index) {
      MedVar R = reg(kFirst + Index, 4 * Index, 0);
      R.TheArch = ARM32;
      R.Size = 4;
      return R;
    };
    const MedVar Zero = MedVar::makeConst(0, 4);
    F.moveStack(-0x20);
    const MedVar Same = F.add(NdOp::INT_EQUAL, F.value(1), {Argument(0), Zero});
    const MedVar Up = F.place(0);
    MedVar Chosen = F.SP;
    Chosen.SSAVer = F.Versions++;
    F.add(NdOp::SELECT, Chosen, {Same, Up, F.SP});
    if (K == BeforeTheTest) {
      F.SP = Chosen;
      F.pass({F.place(-0x18)});
    }
    const MedVar Other =
        F.add(NdOp::INT_NOTEQUAL, F.value(1), {Argument(K == OtherTest), Zero});
    F.add(NdOp::COND_BR, none(), {MedVar::makeConst(Entry + 0x400, 4), Other});
    F.block({0});
    F.add(NdOp::RETURN, none(), {});
    F.Address = Entry + 0x400;
    F.block({0});
    F.SP = Chosen;
    F.pass({F.place(-0x18)});
    return regions(F, importing("free", ARM32));
  };
  EXPECT_EQ(Regions(Decided), "[-32,0)");
  EXPECT_EQ(Regions(OtherTest), "whole");
  EXPECT_EQ(Regions(BeforeTheTest), "whole");
}

TEST(MedFrameRegions, AFenceLocksAWordOfItsOwn) {
  // `lock or dword ptr [rsp + 20h], 0` changes nothing there. One whose flags
  // are read is an intrinsic, any other an atomic addition.
  const auto Regions = [](std::optional<Intrinsic> Logic, uint64_t Value,
                          int64_t Disp = -0x28, bool Returning = false) {
    Frame F;
    F.moveStack(-0x48);
    F.save(x86reg::RBX, -0x20);
    F.pass({F.place(-0x10)});
    const MedVar Address = F.place(Disp), By = MedVar::makeConst(Value, 4);
    if (Logic)
      F.add(NdOp::INTRINSIC, F.value(4),
            {MedVar::makeConst(uint64_t(*Logic), 2), Address, By});
    else
      F.add(NdOp::ATOMIC_ADD, F.value(4), {Address, By});
    if (Returning)
      F.Func.Blocks[0].Ops.back().SourceReturnSlotOffset = 0;
    return regions(F);
  };
  const std::string Own = "[-40,-36)[-24,0)", Object = "[-40,-32)[-24,0)";
  EXPECT_EQ(Regions(std::nullopt, 0), Own);
  EXPECT_EQ(Regions(std::nullopt, 1), Object);
  EXPECT_EQ(Regions(Intrinsic::X86LockedOr, 0), Own);
  EXPECT_EQ(Regions(Intrinsic::X86LockedOr, 1), Object);
  EXPECT_EQ(Regions(Intrinsic::X86LockedAnd, 0xFFFFFFFF), Own);
  EXPECT_EQ(Regions(Intrinsic::X86LockedAnd, 0), Object);
  // Where the stack pointer is, a callee keeps what it wants, and no object
  // lies: Microsoft's compiler takes any register that holds zero.
  EXPECT_EQ(Regions(Intrinsic::X86LockedOr, 0, -0x48), "[-72,-68)[-24,0)");
  EXPECT_EQ(Regions(Intrinsic::X86LockedOr, 1, -0x48), "[-72,-68)[-24,0)");
  // An object's bytes serve, and those of the return address are the compiled
  // function's.
  EXPECT_EQ(Regions(std::nullopt, 0, -0x10), "[-24,0)");
  EXPECT_EQ(Regions(std::nullopt, 0, 0, true), "[-24,0)");
}

TEST(MedFrameRegions, OnlyAReadCountsAsOne) {
  const auto Regions = [](bool Reads) {
    Frame F;
    F.moveStack(-0x48);
    const MedVar Loaded = F.load(F.place(-0x10));
    if (Reads)
      F.store(number(Variables), Loaded);
    return regions(F);
  };
  EXPECT_EQ(Regions(false), "");
  EXPECT_EQ(Regions(true), "[-72,0)");

  // Each view of a register numbers its own values: reading the third one of
  // its low half reads nothing of the third one of the whole.
  const auto Restored = [](int ReadId) {
    Frame F;
    F.moveStack(-0x48);
    F.save(reg::RBX, -8);
    F.pass({F.place(-0x10)});
    F.add(NdOp::LOAD, reg(kOther, reg::RBX, 3), {F.place(-8)});
    MedVar Half = reg(kOther + 1, reg::RBX, 3);
    Half.Size = 4;
    F.add(NdOp::COPY, Half, {MedVar::makeConst(1, 4)});
    F.store(number(Variables),
            ReadId == Half.Id ? Half : reg(ReadId, reg::RBX, 3));
    return regions(F);
  };
  EXPECT_EQ(Restored(kOther + 1), "[-40,-8)");
  EXPECT_EQ(Restored(kOther), "[-40,0)");

  // Where a return names the address it goes to, nothing names the result.
  const auto Results = [](bool Returns, uint64_t RegOff) {
    const Arch TheArch = Arch::AArch64;
    const auto Held = [&](int Id, uint64_t Offset, int Version) {
      MedVar V = reg(Id, Offset, Version);
      V.TheArch = TheArch;
      return V;
    };
    Frame F;
    F.SP = stackPointer(TheArch);
    F.Func.ReturnsNoValue = !Returns;
    F.moveStack(-0x48);
    const MedVar Address = F.place(-0x10);
    F.add(NdOp::LOAD, Held(kResult, RegOff, 1), {Address});
    F.add(NdOp::RETURN, none(),
          {Held(kOther, getTargetRegInfo(TheArch).LinkRegister, 0)});
    return text(settleFrameRegions(F.Func, {}, importing("free", TheArch), {})
                    ->Regions);
  };
  const TargetRegInfo &TRI = getTargetRegInfo(Arch::AArch64);
  EXPECT_EQ(Results(true, TRI.IntReturnReg), "[-72,0)");
  EXPECT_EQ(Results(false, TRI.IntReturnReg), "");
  // One that holds no result is free again.
  EXPECT_EQ(Results(true, TRI.IntReturnReg + 9 * 8), "");
}

TEST(MedFrameRegions, WhatNothingReadsHandsNoAddressOn) {
  // Clang computes an address again behind the last call, and GCC selects one.
  enum Kind { Nothing, Selected, Joined, Moved, Raised };
  enum Reader { Nobody, Removed, LeftOut, Program };
  const auto Regions = [](Kind K, Reader By) {
    Frame F;
    F.moveStack(-0x58);
    F.save(x86reg::RSI, -0x20);
    F.pass({F.place(-0x38)});
    const MedVar Place = F.place(-0x10);
    MedVar Made = Place;
    if (K == Selected)
      Made = F.add(NdOp::SELECT, F.value(),
                   {MedVar::makeConst(1, 1), Place, Second});
    if (K == Moved || K == Raised)
      Made = F.add(NdOp::INT_OR, F.value(), {Place, Second});
    if (K == Raised) {
      // The dispatcher enters the next block with the value.
      F.block({0});
      const MedVar Entered = Made;
      Made = F.join({{0, Second}});
      F.Func.Blocks[F.At].Phis.back().ExceptionalEntry = Entered;
    }
    if (K == Joined) {
      const int Then = F.block({0});
      F.block({0, Then});
      Made = F.join({{0, Place}, {Then, Second}});
    }
    if (By != Nobody) {
      F.store(number(Variables), Made);
      F.Func.Blocks[F.At].Ops.back().Dead = By == Removed;
      F.Func.Blocks[F.At].Ops.back().PrologueSave = By == LeftOut;
    }
    return regions(F);
  };
  for (const Kind K : {Nothing, Selected, Joined, Moved, Raised}) {
    for (const Reader By : {Nobody, Removed, LeftOut})
      EXPECT_EQ(Regions(K, By), "[-56,-32)") << K << ' ' << By;
    EXPECT_EQ(Regions(K, Program),
              K == Moved || K == Raised ? "[-56,0)" : "[-56,-32)[-24,0)")
        << K;
  }
}

TEST(MedFrameRegions, AnAddressCanBeNoMoreThanANumber) {
  // Comparing two places of the frame needs them where they lie, comparing one
  // with another value does not.
  const auto Compares = [](bool Both) {
    Frame F;
    F.moveStack(-0x48);
    F.store(number(Variables),
            F.add(NdOp::INT_LESS, F.value(1),
                  {F.place(-0x10), Both ? F.place(-0x20) : Second}));
    return regions(F);
  };
  EXPECT_EQ(Compares(false), "");
  EXPECT_EQ(Compares(true), "[-72,0)");

  // So does its distance from another one, which indexes nothing. Its low
  // bits and what an address tested against itself is are numbers alone, and
  // no object lies where a mask of the high ones leads.
  enum Kind { Distance, LowBits, Itself, HighBits, Stored };
  const auto Uses = [](Kind K) {
    Frame F;
    F.moveStack(-0x58);
    F.save(x86reg::RSI, -0x20);
    F.pass({F.place(-0x38)});
    const MedVar Place = F.place(-0x10);
    const auto Of = [&](NdOp Opcode, const MedVar &Other) {
      return F.add(Opcode, F.value(), {Place, Other});
    };
    const MedVar Zero = number(0);
    F.store(number(Variables),
            K == Distance   ? Of(NdOp::INT_SUB, F.place(-0x38))
            : K == LowBits  ? Of(NdOp::INT_AND, number(0xF))
            : K == Itself   ? F.add(NdOp::INT_NOTEQUAL, F.value(1),
                                    {Of(NdOp::INT_AND, Place), Zero})
            : K == HighBits ? Of(NdOp::INT_AND, number(~uint64_t{0x1F}))
                            : Place);
    return regions(F);
  };
  EXPECT_EQ(Uses(Distance), "[-56,-32)[-24,0)");
  EXPECT_EQ(Uses(LowBits), "[-56,-32)");
  EXPECT_EQ(Uses(Itself), "[-56,-32)");
  EXPECT_EQ(Uses(HighBits), "[-56,0)");
  // One that memory keeps leads back.
  EXPECT_EQ(Uses(Stored), "[-56,-32)[-24,0)");

  // A hash of an address indexes a table, or is the address again: here, or
  // in code that gets the number. Told from a constant it is neither.
  enum Fate {
    Compared,
    Matched,
    Follows,
    Kept,
    Passed,
    PassedEither,
    Returned,
    Called
  };
  const auto Hashes = [](Fate What, NdOp Mix = NdOp::INT_RIGHT, uint64_t By = 4,
                         uint16_t Bytes = 8) {
    Frame F;
    F.Func.ReturnsNoValue = What != Returned;
    F.moveStack(-0x48);
    const MedVar Hash =
        F.add(Mix, F.value(Bytes), {F.place(-0x10), number(By)});
    if (What == PassedEither) {
      const int Then = F.block({0});
      F.block({0, Then});
      F.pass({F.join({{0, Hash}, {Then, number(0)}})});
    } else if (What == Follows)
      F.store(F.plus(Hash, number(Variables)), number(1));
    else if (What == Compared || What == Matched)
      F.store(number(Variables),
              F.add(NdOp::INT_EQUAL, F.value(1),
                    {Hash, What == Matched ? Second : number(1)}));
    else if (What == Passed)
      F.pass({Hash});
    else if (What == Called)
      F.add(NdOp::INDIR_CALL, F.value(), {Hash});
    else if (What == Returned)
      F.add(NdOp::RETURN, none(), {Hash});
    else
      F.store(number(Variables), Hash);
    return regions(F);
  };
  EXPECT_EQ(Hashes(Compared), "");
  for (const Fate What : {Follows, Kept, Returned})
    EXPECT_EQ(Hashes(What), "by number [-72,0)") << What;
  // What it is compared with may be the same of an address that went on.
  EXPECT_EQ(Hashes(Matched), "by number [-72,0)");
  // A call finds the home slots of its callee's below the objects.
  for (const Fate What : {Passed, PassedEither, Called})
    EXPECT_EQ(Hashes(What), "by number [-40,0)") << What;
  // Half an address, which goes on beside the other half.
  EXPECT_EQ(Hashes(Passed, NdOp::SUBBYTES, 0, 4), "by number [-40,0)");
  // The low bits are the same for every place the stack's alignment admits,
  // more of them are a part of the address.
  EXPECT_EQ(Hashes(Passed, NdOp::INT_AND, 0xF), "");
  EXPECT_EQ(Hashes(Passed, NdOp::INT_AND, 0xFFF), "by number [-40,0)");

  // Where a return names only the place it goes to, a value leaves in its
  // register.
  const TargetRegInfo &TRI = getTargetRegInfo(Arch::AArch64);
  const auto Leaves = [&](uint64_t Register) {
    BinaryImage Image = image(BinaryFormat::ELF);
    Image.Arch = Arch::AArch64;
    Frame F;
    F.SP = reg(kSP, TRI.StackPointer, 0);
    F.SP.TheArch = Arch::AArch64;
    F.Func.ReturnsNoValue = false;
    F.moveStack(-0x40);
    MedVar Result = reg(90, Register, 1);
    Result.TheArch = Arch::AArch64;
    F.add(NdOp::INT_RIGHT, Result, {F.place(-0x10), number(4)});
    const FrameRegions Objects = settled(F, Image);
    return Objects && Objects->ByNumber;
  };
  EXPECT_TRUE(Leaves(TRI.IntReturnReg));
  EXPECT_FALSE(Leaves(TRI.IntReturnReg + 2 * TRI.PointerSize));
}

TEST(MedFrameRegions, WhatAJoinLeadsToIsOneObject) {
  // `p = c ? &a : &b; p[1]`: the bytes it goes on to belong to what it chose.
  const auto Regions = [](int64_t Step, bool Selects) {
    Frame F;
    F.moveStack(-0x58);
    F.save(x86reg::RSI, -0x20);
    const MedVar Low = F.place(-0x30), High = F.place(-0x10);
    MedVar Chosen;
    if (Selects) {
      Chosen =
          F.add(NdOp::SELECT, F.value(), {MedVar::makeConst(1, 1), Low, High});
    } else {
      const int Then = F.block({0}), Else = F.block({0});
      F.block({Then, Else});
      Chosen = F.join({{Then, Low}, {Else, High}});
    }
    F.store(F.plus(Chosen, number(uint64_t(Step))), number(1));
    return regions(F);
  };
  for (const bool Selects : {false, true}) {
    EXPECT_EQ(Regions(0, Selects), "[-88,-32)[-24,0)");
    // From one it reaches past a saved register, so that it was no register's.
    EXPECT_EQ(Regions(0x10, Selects), "[-88,8)");
  }
}

TEST(MedFrameRegions, ALoopHasToComeToWhatLiesBehindItsStart) {
  // `do *p++ = c; while (more); p[-1] = 0;` ends its string in the array that
  // begins right above a saved register.
  enum End { Direct, Chosen, ChosenFirst, Joined };
  const auto Regions = [](std::initializer_list<int64_t> Moves, int64_t Last,
                          End How, uint16_t Bytes = 1, bool Fills = true) {
    Frame F;
    F.moveStack(-0x58);
    F.save(x86reg::RSI, -0x20);
    F.store(F.place(-0x30), number(1));
    const MedVar Start = F.place(-0x18);
    const int Loop = F.block({0});
    const MedVar P = F.join({{0, Start}});
    if (Fills)
      F.store(P, MedVar::makeConst(1, 1));
    MedVar Next = P;
    for (const int64_t Move : Moves) {
      Next = F.plus(P, number(uint64_t(Move)));
      F.Func.Blocks[Loop].Phis.back().Args.push_back({Loop, Next});
    }
    F.Func.Blocks[Loop].Succs.push_back(Loop);
    F.Func.Blocks[Loop].Preds.push_back(Loop);
    int Out = F.block({Loop});
    MedVar There = F.plus(P, number(uint64_t(Last)));
    const MedVar Which = MedVar::makeConst(1, 1);
    if (How == Chosen)
      There = F.add(NdOp::SELECT, F.value(), {Which, There, P});
    if (How == ChosenFirst)
      There = F.add(NdOp::SELECT, F.value(), {Which, P, There});
    if (How == Joined) {
      const int Then = F.block({Out});
      F.block({Out, Then});
      There = F.join({{Out, P}, {Then, There}});
    }
    F.store(There, MedVar::makeConst(0, Bytes));
    return regions(F);
  };
  // Of an access that begins before it the object holds the rest.
  EXPECT_EQ(Regions({2}, -2, Direct, 2, false), "[-88,-32)[-24,0)");
  EXPECT_EQ(Regions({2}, -2, Direct, 32, false), "[-88,-32)[-24,6)");
  for (const End How : {Direct, Chosen, ChosenFirst, Joined}) {
    EXPECT_EQ(Regions({2}, -2, How), "[-88,-32)[-24,0)") << How;
    EXPECT_EQ(Regions({2, 4}, -2, How), "[-88,-32)[-24,0)") << How;
    // One that goes the other way was there before.
    EXPECT_EQ(Regions({-2}, -2, How), "[-88,0)") << How;
    EXPECT_EQ(Regions({2, -2}, -2, How), "[-88,0)") << How;
    EXPECT_EQ(Regions({}, -2, How), "[-88,0)") << How;
    // What lies ahead the first turn reaches as well.
    EXPECT_EQ(Regions({2}, 0x18, How), "[-88,-32)[-24,1)") << How;
  }
}

TEST(MedFrameRegions, ACountedCursorCanReachTheNextSavedWord) {
  // The first four reads stop at the save. The last byte of the fourth
  // read can also cross it, without another visit to the loop.
  for (const unsigned Trips : {4u, 5u}) {
    for (const unsigned Width : {1u, 2u}) {
      SCOPED_TRACE(Trips);
      SCOPED_TRACE(Width);
      Frame F;
      F.moveStack(-72);
      F.save(x86reg::RBX, -8);
      F.pass({First});
      const auto Start = F.place(-21);
      const int Loop = F.block({0});
      auto &Header = F.Func.Blocks[Loop];
      Header.Preds.push_back(Loop);
      Header.Succs.push_back(Loop);
      const auto Cursor = F.join({{0, Start}});
      const auto Count = F.join({{0, number(Trips)}});
      F.store(number(Variables), F.load(Cursor, Width));
      const auto Next = F.plus(Cursor, number(4));
      const auto Left = F.add(NdOp::INT_SUB, F.value(), {Count, number(1)});
      Header.Phis[0].Args.push_back({Loop, Next});
      Header.Phis[1].Args.push_back({Loop, Left});
      const auto More =
          F.add(NdOp::INT_NOTEQUAL, F.value(1), {Left, number(0)});
      F.add(NdOp::COND_BR, none(), {number(Header.StartAddr), More});
      F.block({Loop});
      const auto Objects = settled(F);
      ASSERT_TRUE(Objects);
      ASSERT_EQ(Objects->Regions.size(), 1u);
      EXPECT_EQ(Objects->Regions.front().End,
                Trips == 4 && Width == 1 ? -8 : 0);
    }
  }
}

TEST(MedFrameRegions, AnAddressHandedOnMayBeTheEndOfItsObject) {
  // `do take(p); while (next(&p));` keeps p in two registers. What the second
  // turn finds in one of them is the end of an object of a single element,
  // where the saved register lies.
  enum Use { Passes, Stores, Works };
  const auto Regions = [](int64_t Step, bool Writes, Use How = Passes) {
    Frame F;
    F.moveStack(-0x58);
    F.save(x86reg::RSI, -0x20);
    F.store(F.place(-0x10), number(1));
    const MedVar Start = F.place(-0x30);
    const int Loop = F.block({0});
    const MedVar P = F.join({{0, Start}});
    const MedVar There = F.join({{0, Start}});
    const MedVar Next = F.plus(P, number(uint64_t(Step)));
    for (PhiNode &Phi : F.Func.Blocks[Loop].Phis)
      Phi.Args.push_back({Loop, Next});
    F.Func.Blocks[Loop].Succs.push_back(Loop);
    F.Func.Blocks[Loop].Preds.push_back(Loop);
    if (Writes)
      F.store(There, number(1));
    if (How == Passes)
      F.pass({There});
    else if (How == Stores)
      F.store(number(Variables), There);
    else
      F.add(NdOp::INTRINSIC, none(), {There});
    return regions(F);
  };
  EXPECT_EQ(Regions(0x10, false), "[-56,-32)[-24,0)");
  // Without a call there are no words for a callee either.
  for (const Use How : {Stores, Works})
    EXPECT_EQ(Regions(0x10, false, How), "[-88,-32)[-24,0)") << How;
  // One that lies behind the register is no end, nor one it goes through.
  EXPECT_EQ(Regions(0x18, false), "[-56,0)");
  EXPECT_EQ(Regions(0x10, true), "[-56,0)");
}

TEST(MedFrameRegions, AnAddressWithTooManyPlacesMayLeadAnywhere) {
  // Each choice adds to the address or does not.
  const auto Regions = [](std::initializer_list<int64_t> Steps) {
    Frame F;
    F.moveStack(-0x58);
    F.save(x86reg::RSI, -0x20);
    F.store(F.place(-0x30), number(1));
    MedVar P = F.place(-0x18);
    for (const int64_t Step : Steps)
      P = F.add(
          NdOp::SELECT, F.value(),
          {MedVar::makeConst(1, 1), P, F.plus(P, number(uint64_t(Step)))});
    F.store(P, MedVar::makeConst(1, 1));
    return regions(F);
  };
  EXPECT_EQ(Regions({1, 2, 4, 8}), "[-88,-32)[-24,0)");
  EXPECT_EQ(Regions({1, 2, 4, 8, 3}), "[-88,0)");
}

TEST(MedFrameRegions, SetjmpReturnsToWhatMemoryHolds) {
  enum Callee { Other, Named, Imported };
  for (const Callee Calls : {Other, Named, Imported}) {
    BinaryImage Image = image();
    if (Calls == Imported)
      Image.Imports.push_back({"msvcrt.dll", "_setjmp", 0, 0x140009000});
    Frame F;
    F.moveStack(-0x48);
    F.store(F.place(-0x10), number(1));
    F.pass({First}, 0, Calls == Named ? "_setjmp" : "sub_140009000");
    const FrameRegions Objects = settled(F, Image);
    ASSERT_TRUE(Objects);
    EXPECT_EQ(Objects->ReturnsAgain, Calls != Other) << Calls;
  }
}

TEST(MedFrameRegions, AFrameWithoutAFixedLayoutStaysWhole) {
  const auto Regions = [](std::function<void(Frame &)> Change) {
    Frame F;
    F.moveStack(-0x48);
    F.pass({F.place(-0x10)});
    Change(F);
    return regions(F);
  };
  EXPECT_EQ(Regions([](Frame &) {}), "[-40,0)");
  // A run-time amount moves the stack pointer, and a callee gets the room.
  const auto Moves = [&](bool Used) {
    return Regions([&](Frame &F) {
      const MedVar Moved = reg(kSP, reg::RSP, 9);
      F.add(NdOp::INT_SUB, Moved, {F.SP, Second});
      if (Used)
        F.pass({Moved});
    });
  };
  EXPECT_EQ(Moves(true), "whole");
  EXPECT_EQ(Moves(false), "[-40,0)");
  EXPECT_EQ(Regions([](Frame &F) {
              F.Func.EntryKind = StackEntryKind::ProcessEntry;
            }),
            "whole");
  EXPECT_EQ(Regions([](Frame &F) { F.Func.EntryFrameWords = {0}; }), "whole");
  // No displacement leads there: a number that is no address does.
  EXPECT_EQ(
      Regions([](Frame &F) { F.store(F.place(int64_t{1} << 32), number(1)); }),
      "whole");
  // A compiler moves an array's base out of the frame and takes the rest back
  // with the index. The frame's own ends are places in it.
  for (const int64_t Outside : {-0x49, 0x10000, 0x78DDE618})
    EXPECT_EQ(
        Regions([&](Frame &F) { F.store(F.place(-0x20), F.place(Outside)); }),
        "whole")
        << Outside;
  EXPECT_EQ(Regions([](Frame &F) { F.store(F.place(-0x20), F.place(-0x48)); }),
            "[-72,0)");
  EXPECT_EQ(Regions([](Frame &F) { F.store(F.place(-0x20), F.place(0)); }),
            "[-40,0)");
  // So is an argument on the stack that the function writes.
  for (const bool Writes : {true, false})
    EXPECT_EQ(Regions([&](Frame &F) {
                if (Writes)
                  F.store(F.place(0x20), number(1));
                F.store(F.place(-0x20), F.place(0x20));
              }) == "whole",
              !Writes);
  EXPECT_EQ(Regions([](Frame &F) { F.Func.AnalystStackFrame = true; }),
            "whole");
  // The catch handlers of Microsoft C++ run in it.
  EXPECT_EQ(Regions([](Frame &F) {
              F.Func.ExceptionMetadata.emplace().Cxx.emplace();
            }),
            "whole");
}

using Runs = std::vector<FrameRegion>;

TEST(FrameStorage, AnAlignmentMattersWhereAnObjectOfItFits) {
  // The entry stack pointer lies eight bytes past an aligned address.
  EXPECT_EQ(frameRegionAlignment({-0x18, -8}, 0x48, true), 16u);
  EXPECT_EQ(frameRegionAlignment({-0x18, -8}, 0x48, false), 8u);
  EXPECT_EQ(frameRegionAlignment({-0x20, -8}, 0x48, true), 16u);
  EXPECT_EQ(frameRegionAlignment({-0x20, -0x10}, 0x48, true), 8u);
  EXPECT_EQ(frameRegionAlignment({-0x10, -8}, 0x48, true), 8u);
  EXPECT_EQ(frameRegionAlignment({-0xC, -8}, 0x48, true), 4u);
  EXPECT_EQ(frameRegionAlignment({-0xC, -2}, 0x48, true), 4u);
  EXPECT_EQ(frameRegionAlignment({-0xE, -0xB}, 0x48, true), 2u);
  EXPECT_EQ(frameRegionAlignment({-0xD, -0xC}, 0x48, true), 1u);
  EXPECT_EQ(frameRegionAlignment({-0xD, -0xC, 16}, 0x48, false), 16u);
  EXPECT_EQ(frameRegionAlignment({-0xD, -0xC, 8}, 0x48, false), 8u);
  EXPECT_EQ(frameRegionAlignment({-0xD, -0xC, 4}, 0x48, false), 4u);
  // A weaker entry guarantee cannot authorize weakening an aligned access.
  EXPECT_EQ(frameRegionAlignment({-0x18, -8, 8}, 0x48, true), 16u);
}

/// Each region's place in the storage of \p Regions, its size and the entry
/// stack pointer's place.
std::string laidOut(const Runs &Regions, bool NamesEntry = false) {
  std::vector<FramePiece> Pieces;
  for (const FrameRegion &R : Regions)
    Pieces.push_back({R, frameRegionAlignment(R, 0x48, true)});
  const FrameStorage Storage = layOutFrameStorage(Pieces, 0x48, NamesEntry);
  std::string Text;
  for (const FramePiece &Piece : Storage.Pieces) {
    Text += std::to_string(Piece.Region.Begin) + "@" +
            std::to_string(Piece.Offset) + " ";
    EXPECT_EQ((0x48 + uint64_t(Piece.Region.Begin) - Piece.Offset) %
                  Piece.Alignment,
              0u);
    EXPECT_EQ(Storage.offsetOf(Piece.Region.Begin), Piece.Offset);
  }
  return Text + "size " + std::to_string(Storage.Size) + " entry " +
         std::to_string(Storage.EntryPlace);
}

TEST(FrameStorage, AMaskAsksForTheBitsItTakes) {
  EXPECT_EQ(frameBitsAlignment(0), 1u);
  EXPECT_EQ(frameBitsAlignment(1), 2u);
  EXPECT_EQ(frameBitsAlignment(2), 4u);
  EXPECT_EQ(frameBitsAlignment(3), 4u);
  EXPECT_EQ(frameBitsAlignment(7), 8u);
  EXPECT_EQ(frameBitsAlignment(8), 16u);
  EXPECT_EQ(frameBitsAlignment(15), 16u);
  // The stack is no more aligned than that.
  EXPECT_EQ(frameBitsAlignment(16), 16u);
  EXPECT_EQ(frameBitsAlignment(~uint64_t{0}), 16u);
}

TEST(FrameStorage, RegionsLieWithTheFewestBytesBetweenThem) {
  EXPECT_EQ(laidOut({}), "size 0 entry 0");
  EXPECT_EQ(laidOut({{-0x18, -8}}), "-24@0 size 16 entry 24");
  // Eight bytes that begin past an aligned address stand behind those that
  // begin at one.
  EXPECT_EQ(laidOut({{-0x40, -0x20}, {-0x18, -8}}),
            "-24@0 -64@24 size 56 entry 88");
  // A small one that comes first would leave the aligned one behind it eight
  // bytes too early.
  EXPECT_EQ(laidOut({{-0x58, -0x50}, {-0x48, -0x28}}),
            "-72@0 -88@32 size 40 entry 72");
  // The one the entry stack pointer ends tells its place.
  EXPECT_EQ(laidOut({{-0x38, -0x18}, {-8, 0}}), "-56@0 -8@32 size 40 entry 40");
  // A number of the frame differs from every other activation's, even where
  // nothing lives there.
  EXPECT_EQ(laidOut({}, true), "size 16 entry 8");
  // It is as aligned as the stack, however small the region that tells it.
  EXPECT_EQ(laidOut({{-0x10, -8}}, true), "-16@8 size 16 entry 24");
}

TEST(FrameStorage, TheirOrderIsTheFramesUnlessAnotherOneSavesBytes) {
  const auto Order = [](std::vector<FramePiece> Pieces) {
    const FrameStorage Storage =
        layOutFrameStorage(std::move(Pieces), 0x30, /*NamesEntry=*/false);
    std::string Text;
    for (const FramePiece &Piece : Storage.Pieces)
      Text += std::to_string(Piece.Region.Begin) + "@" +
              std::to_string(Piece.Offset) + " ";
    return Text + std::to_string(Storage.Size);
  };
  EXPECT_EQ(Order({{{-0x30, -0x20}, 8}, {{-0x20, -0x10}, 16}}),
            "-48@0 -32@16 32");
  // The aligned one leaves the small one a place, not the other way round.
  EXPECT_EQ(Order({{{-0x30, -0x28}, 8}, {{-0x20, -0x10}, 16}}),
            "-32@0 -48@16 24");
  // Of two as aligned the one with an odd end goes last.
  EXPECT_EQ(Order({{{-0x30, -0x2C}, 8}, {{-0x28, -0x20}, 8}}),
            "-40@0 -48@8 12");
}

TEST(FrameStorage, AnAddressPastARegionIsThatRegions) {
  const FrameStorage Storage = layOutFrameStorage(
      {{{-0x30, -0x20}, 8}, {{-0x10, -8}, 8}, {{-8, 0}, 8}}, 0x48, false);
  EXPECT_EQ(Storage.offsetOf(-0x28), 8u);
  EXPECT_EQ(Storage.offsetOf(-0x20), 16u);
  EXPECT_EQ(Storage.offsetOf(-0x18), std::nullopt);
  // Where another begins it is that one's.
  EXPECT_EQ(Storage.offsetOf(-8), Storage.Pieces[2].Offset);
}

TEST(FrameStorage, SlotsAreNamedByTheirPlace) {
  EXPECT_EQ(frameSlotName(-0x28), "var_m28");
  EXPECT_EQ(frameSlotName(0x28), "var_28");
  EXPECT_EQ(frameSlotName(0), "var_0");
}

/// A scalar, padding and a borrowed array in one settled region. Different
/// widths, displacements and identifiers from either writer's fixtures.
struct BorrowedSuffix {
  Frame Caller;
  Body Callee;
  MedVar Buffer, Parameter;

  explicit BorrowedSuffix(bool StackArgument = false) {
    Caller.moveStack(-160);
    Caller.Func.ObjectRegions = FrameObjects{{{-112, -16}}};
    Caller.store(Caller.place(-112), MedVar::makeConst(9, 4));
    Buffer = Caller.place(-80);
    if (StackArgument) {
      Caller.store(Caller.place(-120), Buffer);
      Caller.Func.Blocks.front().Ops.back().PrologueSave = true;
    }
    std::vector<MedVar> Args(StackArgument ? 5 : 0, number(0));
    Args.push_back(Buffer);
    Caller.pass(Args, 0, "fill");
    auto &Call = Caller.Func.Blocks[0].Ops.back();
    for (size_t I = 0; I < std::min<size_t>(Args.size(), 4); ++I)
      Call.addInput(Args[I]);
    Callee.Func.Entry = Call.Inputs[0].ConstVal;
    Callee.Func.Blocks.front().StartAddr = Callee.Func.Entry;
    Parameter = First;
    Parameter.Kind = MedVar::Param;
    if (StackArgument) {
      Parameter.RegOff = kNoParamReg;
      Parameter.Id = 5;
      Callee.Func.Params.resize(5);
    }
    Callee.Func.Params.push_back(Parameter);
    Caller.load(Caller.place(-80), 4);
    Caller.load(Caller.place(-76), 4);
    Caller.load(Caller.place(-112), 4);
  }

  std::optional<SourceFrameSuffix> proof() const {
    return sourceFrameSuffix(Caller.Func, image(), [&](va_t Target) {
      return Target == Callee.Func.Entry ? &Callee.Func : nullptr;
    });
  }
};

std::optional<SourceFrameAlignment> alignment(const BorrowedSuffix &F,
                                              const BinaryImage &Image) {
  return sourceFrameAlignment(F.Caller.Func, Image, [&](va_t Target) {
    return Target == F.Callee.Func.Entry ? &F.Callee.Func : nullptr;
  });
}

TEST(SourceFrameAlignment, ChecksTheWholeObjectIncludingTheBorrower) {
  for (const bool Stack : {false, true}) {
    BorrowedSuffix F(Stack);
    F.Callee.store(F.Parameter, MedVar::makeConst(1, 4));
    // An access between the two starts prevents splitting, not over-alignment.
    F.Caller.load(F.Caller.place(-96), 4);
    EXPECT_FALSE(F.proof());
    const auto Proof = alignment(F, image());
    ASSERT_TRUE(Proof);
    EXPECT_EQ(Proof->Bytes, 96);
    EXPECT_EQ(Proof->Alignment, 4u);
    EXPECT_EQ(Proof->ElementBytes, 4u);
    F.Callee.load(F.Callee.plus(F.Parameter, number(56)), 8);
    const auto Mixed = alignment(F, image());
    ASSERT_TRUE(Mixed);
    EXPECT_EQ(Mixed->Alignment, 8u);
    EXPECT_EQ(Mixed->ElementBytes, 0u);
    F.Callee.load(F.Callee.plus(F.Parameter, number(60)), 8);
    EXPECT_FALSE(alignment(F, image()));
  }
}

TEST(SourceFrameAlignment, RejectsEscapesUnboundCallsAndMisalignedViews) {
  BorrowedSuffix F;
  F.Callee.store(F.Parameter, number(1));
  ASSERT_TRUE(alignment(F, image()));
  auto Bad = F;
  Bad.Callee.store(number(Variables), Bad.Parameter);
  EXPECT_FALSE(alignment(Bad, image()));
  Bad = F;
  Bad.Callee.add(NdOp::RETURN, none(), {Bad.Parameter});
  EXPECT_FALSE(alignment(Bad, image()));
  Bad = F;
  Bad.Callee.load(Bad.Callee.plus(Bad.Parameter, number(2)), 4);
  EXPECT_FALSE(alignment(Bad, image()));
  Bad = F;
  Bad.Callee.Func.Blocks[0].Ops.back().MemoryOrdering =
      NdMemoryOrdering::Release;
  EXPECT_FALSE(alignment(Bad, image()));
  Bad = F;
  Bad.Caller.Func.ObjectRegions->Indexed = true;
  EXPECT_FALSE(alignment(Bad, image()));
  Bad = F;
  Bad.Caller.Func.ObjectRegions->Regions.front().BorrowAlignment = 16;
  EXPECT_FALSE(alignment(Bad, image()));
  Bad = F;
  Bad.Caller.Func.CallInfos[0].IsIndirect = true;
  EXPECT_FALSE(alignment(Bad, image()));
  Bad = F;
  Bad.Caller.Func.CallInfos[0].Args[0] = number(0);
  EXPECT_FALSE(alignment(Bad, image()));
  Bad = F;
  Bad.Caller.load(Bad.Caller.place(-108), 8);
  EXPECT_FALSE(alignment(Bad, image()));
  Bad = F;
  Bad.Caller.add(NdOp::INT_AND, Bad.Caller.value(), {Bad.Buffer, number(15)});
  EXPECT_FALSE(alignment(Bad, image()));
  BorrowedSuffix ViaStack(true);
  ViaStack.Callee.store(ViaStack.Parameter, number(0));
  ASSERT_TRUE(alignment(ViaStack, image()));
  ViaStack.Callee.load(ViaStack.Callee.plus(StackPointer, number(48)));
  EXPECT_FALSE(alignment(ViaStack, image()));
}

TEST(SourceFrameAlignment, SeparateWordsRequireIndependentFixedBounds) {
  BorrowedSuffix B;
  B.Callee.store(B.Parameter, number(9));
  const auto Add = [&](int64_t At) {
    const auto Arg = B.Caller.place(At);
    B.Caller.pass({Arg});
    B.Caller.Func.Blocks[0].Ops.back().addInput(Arg);
  };
  std::vector<SourceFrameObject> Words;
  const auto Prove = [&] {
    return sourceFrameAlignment(
        B.Caller.Func, image(),
        [&](va_t Target) {
          return Target == B.Callee.Func.Entry ? &B.Callee.Func : nullptr;
        },
        &Words);
  };
  const auto Check = [&](size_t Count) {
    const auto Proof = Prove();
    ASSERT_TRUE(Proof);
    EXPECT_EQ(Proof->Alignment, 8u);
    ASSERT_EQ(Words.size(), Count);
    for (size_t I = 0; I < Words.size(); ++I) {
      EXPECT_EQ(Words[I].Type, SourceFrameObject::Kind::Word);
      EXPECT_EQ(Words[I].Offset, int64_t(8 * I));
    }
  };
  Add(-112);
  Check(0); // Alignment alone, with a gap between starts, proves no split.
  Add(-88);
  Add(-96);
  Add(-104);
  Check(5);
  // Independent accesses do not discharge an observable address residue.
  auto &Region = B.Caller.Func.ObjectRegions->Regions.front();
  Region.BorrowAlignment = 16;
  EXPECT_FALSE(Prove());
  EXPECT_TRUE(Words.empty());
  Region.BorrowAlignment = 0;
  B.Callee.load(B.Callee.plus(B.Parameter, number(4)), 4);
  Check(5);
  B.Callee.load(B.Callee.plus(B.Parameter, number(8)), 8);
  Check(0); // The borrower also uses the next word.
}

TEST(SourceFrameAlignment,
     AByteCopyNeedsKnownIdentityAndExtentNotLengthAlignment) {
  auto Image = image();
  Import Imp;
  Imp.IATAddr = Variables;
  Imp.Name = "RtlCopyMemory";
  Imp.Module = "ntoskrnl.exe";
  Image.Imports.push_back(Imp);
  BorrowedSuffix F;
  F.Callee.store(F.Parameter, MedVar::makeConst(1, 4));
  // Omitted bodies can have only the instruction operands. A call without
  // a verified byte contract must not be inferred from a display name.
  F.Callee.add(NdOp::INDIR_CALL, none(),
               {number(Variables), F.Parameter, number(Constants), number(32)});
  const auto Proof = alignment(F, Image);
  ASSERT_TRUE(Proof);
  EXPECT_EQ(Proof->Alignment, 4u);
  EXPECT_EQ(Proof->ElementBytes, 4u);
  auto &Copy = F.Callee.Func.Blocks.front().Ops.back();
  Copy.Inputs[3] = number(65);
  EXPECT_FALSE(alignment(F, Image));
  Copy.Inputs[3] = F.Callee.value();
  EXPECT_FALSE(alignment(F, Image));
  Copy.Inputs[3] = number(32);
  Image.Imports[0].Module = "other.dll";
  EXPECT_FALSE(alignment(F, Image));
  Image.Imports[0].Module = Imp.Module;
  Copy.Inputs[0] = number(Constants);
  EXPECT_FALSE(alignment(F, Image));
}

TEST(SourceFrameAlignment, AComparisonCanObserveTheAddressWithoutReadingMore) {
  // Both bodies read the same preceding byte. A comparison on the pointer,
  // unlike one on an unrelated argument, also observes its value.
  for (const bool ComparesAddress : {false, true}) {
    SCOPED_TRACE(ComparesAddress);
    BorrowedSuffix F;
    auto &Body = F.Callee;
    const auto Before =
        Body.add(NdOp::INT_SUB, Body.value(), {First, number(1)});
    Body.store(number(Variables), Body.load(Before, 1));
    const auto Test = Body.add(NdOp::INT_EQUAL, Body.value(1),
                               {ComparesAddress ? First : Second, number(1)});
    Body.store(number(Variables + 1), Test);
    Body.add(NdOp::RETURN, none(), {});
    const auto Uses = collectFrameBorrows(F.Caller.Func, image(),
                                          {{Body.Func.Entry, &Body.Func}});
    ASSERT_EQ(Uses.size(), 1u);
    EXPECT_EQ(Uses.front(),
              ComparesAddress ? FrameBorrow::Unknown : FrameBorrow::Memory);
  }
}

TEST(SourceFrameAlignment, ATransferThroughABorrowerCanStillBeMemoryOnly) {
  auto Image = image();
  Image.Imports.push_back({"ntdll.dll", "RtlMoveMemory", 0, Variables});
  for (bool Stack : {false, true}) {
    SCOPED_TRACE(Stack);
    BorrowedSuffix F(Stack);
    auto &Body = F.Callee;
    const auto Pointer =
        Stack ? F.Parameter
              : Body.add(NdOp::COPY, reg(kFirst, First.RegOff, 1), {First});
    const auto Field = Body.plus(Pointer, number(12));
    Body.store(Pointer, MedVar::makeConst(1, 4));
    Body.add(NdOp::INDIR_CALL, none(),
             {number(Variables), Field, number(Constants), number(7)});
    const auto Check = [&](FrameBorrow Expected) {
      const auto Uses = collectFrameBorrows(F.Caller.Func, Image,
                                            {{Body.Func.Entry, &Body.Func}});
      ASSERT_EQ(Uses.size(), 1u);
      EXPECT_EQ(Uses.front(), Expected);
    };
    // The region pass and the whole-object check must agree. This copy
    // does not grant permission to omit a call slot or split a suffix.
    ASSERT_TRUE(alignment(F, Image));
    Check(FrameBorrow::Memory);
    auto &Call = F.Caller.Func.CallInfos.front();
    if (Stack) {
      Call.StackArgumentsCounted = false;
      Check(FrameBorrow::Unknown);
      Call.StackArgumentsCounted = true;
    } else {
      auto &Raw = F.Caller.Func.Blocks.front().Ops[Call.OpIdx].Inputs[1];
      Raw.Size = 4;
      Check(FrameBorrow::Unknown);
      Raw.Size = 8;
    }
    Image.Imports.front().Module = "other.dll";
    Check(FrameBorrow::Unknown);
    Image.Imports.front().Module = "ntdll.dll";
    auto &Size = Body.Func.Blocks.front().Ops.back().Inputs[3];
    Size = number(80);
    Check(FrameBorrow::Unknown);
    Size = number(7);
    Check(FrameBorrow::Memory);
    const auto Bits =
        Body.add(NdOp::INT_AND, Body.value(), {Pointer, number(7)});
    Body.store(number(Constants), Bits);
    Check(FrameBorrow::Unknown);
    EXPECT_FALSE(alignment(F, Image));
  }
}

TEST(SourceFrameAlignment, IgnoreOnlyADeadNarrowRegisterMerge) {
  BorrowedSuffix F;
  F.Callee.store(F.Parameter, MedVar::makeConst(1, 4));
  const auto Then = F.Callee.block({0});
  F.Callee.block({0, Then});
  // The same incoming register is carried through an unused 32-bit PHI.
  auto Low = reg(kOther, First.RegOff, 0);
  Low.Size = 4;
  auto Merged = Low;
  Merged.SSAVer = 1;
  F.Callee.join({{0, Low}, {Then, MedVar::makeConst(0, 4)}});
  F.Callee.Func.Blocks.back().Phis.back().Output = Merged;
  F.Callee.Func.DefinedReturnBytes = 1;
  F.Callee.Func.ReturnType = NdType::makeInt(1);
  auto Observed = F;
  Observed.Callee.store(number(Variables), Merged);
  EXPECT_FALSE(alignment(Observed, image()));
  Observed = F;
  Observed.Callee.add(NdOp::RETURN, none(), {Merged});
  EXPECT_FALSE(alignment(Observed, image()));
  F.Callee.add(NdOp::RETURN, none(), {MedVar::makeConst(1, 1)});
  ASSERT_TRUE(alignment(F, image()));
  EXPECT_FALSE(F.proof());
}

TEST(SourceFrameAlignment, OnlyUnobservedBytesOfANarrowReturnCanBeIgnored) {
  BorrowedSuffix F(true);
  F.Callee.store(F.Parameter, number(42));
  // An 8-bit result is packed into a full register. Its seven high
  // bytes incidentally came from the pointer, not from the result.
  const auto Upper = F.Callee.add(NdOp::SUBBYTES, F.Callee.value(7),
                                  {F.Parameter, MedVar::makeConst(1, 4)});
  const auto Packed = F.Callee.add(NdOp::CONCAT, F.Callee.value(),
                                   {Upper, MedVar::makeConst(1, 1)});
  F.Callee.add(NdOp::RETURN, none(), {Packed});
  EXPECT_FALSE(alignment(F, image()));
  F.Callee.Func.DefinedReturnBytes = 1;
  F.Callee.Func.ReturnType = NdType::makeInt(8);
  EXPECT_FALSE(alignment(F, image()));
  F.Callee.Func.ReturnType = NdType::makeInt(1);
  ASSERT_TRUE(alignment(F, image()));
  EXPECT_FALSE(F.proof()); // No new permission to separate a suffix.
  auto Other = F;
  Other.Callee.store(number(Variables), Packed);
  EXPECT_FALSE(alignment(Other, image()));
  F.Callee.Func.DefinedReturnBytes = 0;
  EXPECT_FALSE(alignment(F, image()));
}

TEST(SourceFrameAlignment, CopyOperandsRemainInsideOneObject) {
  auto Image = image();
  Import Imp;
  Imp.IATAddr = Variables;
  Imp.Name = "RtlCopyMemory";
  Imp.Module = "ntoskrnl.exe";
  Image.Imports.push_back(Imp);
  Frame F;
  F.moveStack(-96);
  F.Func.ObjectRegions = FrameObjects{{{-64, -24}}};
  const auto Buffer = F.place(-64);
  F.store(Buffer, number(1));
  F.pass({F.place(-56), Buffer, number(8)});
  auto &Call = F.Func.CallInfos[0];
  Call.IsIndirect = true;
  Call.ArgumentsFromPrototype = true;
  Call.TargetAddr = Variables;
  auto &Copy = F.Func.Blocks[0].Ops.back();
  Copy.Opcode = NdOp::INDIR_CALL;
  Copy.Inputs[0] = number(Variables);
  for (const auto &Arg : Call.Args)
    Copy.addInput(Arg);
  std::vector<SourceFrameObject> Words;
  const auto Check = [&] {
    return sourceFrameAlignment(
        F.Func, Image, [](va_t) -> const MedFunc * { return nullptr; }, &Words);
  };
  const auto Proof = Check();
  ASSERT_TRUE(Proof);
  EXPECT_EQ(Proof->Alignment, 8u);
  EXPECT_EQ(Proof->Bytes, 40);
  EXPECT_TRUE(
      Words.empty()); // The copy alone gives no type to its destination.
  Call.Args.back() = number(33);
  EXPECT_FALSE(Check()); // The instruction and metadata must agree.
  Copy.Inputs[3] = number(33);
  EXPECT_FALSE(Check()); // The destination has only 32 bytes left.
  Copy.Inputs[3] = Call.Args.back() = number(8);
  ASSERT_TRUE(Check());
  const auto Result = Copy.Output;
  F.add(NdOp::RETURN, none(), {Result});
  EXPECT_FALSE(Check()); // No return alias may be observed.
}

TEST(SourceFrameZeroRuns, OnlyCompleteAdjacentOrdinaryStores) {
  const auto Image = image();
  Frame F;
  F.moveStack(-96);
  F.Func.ObjectRegions = FrameObjects{{{-64, -8}}};
  F.store(F.place(-56), number(0));
  const auto Runs = [&] { return sourceFrameZeroRuns(F.Func, Image, 56); };
  EXPECT_TRUE(Runs().empty()); // A single write is not a coalesced fill.
  F.store(F.place(-48), MedVar::makeConst(0, 4));
  F.store(F.place(-44), MedVar::makeConst(0, 4));
  ASSERT_EQ(Runs().size(), 1u);
  EXPECT_EQ(Runs().at(8), 16u);
  EXPECT_TRUE(sourceFrameZeroRuns(F.Func, Image, 48).empty());

  F.store(F.place(-32), number(0));
  F.store(F.place(-24), number(0));
  ASSERT_EQ(Runs().size(), 2u);
  EXPECT_EQ(Runs().at(32), 16u);
  auto &Last = F.Func.Blocks.front().Ops.back();
  Last.SourceObserved = true;
  EXPECT_FALSE(Runs().contains(32));
  Last.SourceObserved = false;
  Last.Inputs[1] = number(1);
  EXPECT_FALSE(Runs().contains(32));
  Last.Inputs[1] = number(0);
  F.Func.AnalystStackFrame = true;
  EXPECT_TRUE(Runs().empty());
}

TEST(SourceFrameZeroRuns, NeverJoinAcrossAnAccessOrBlock) {
  Frame F;
  F.moveStack(-96);
  F.Func.ObjectRegions = FrameObjects{{{-64, -8}}};
  F.store(F.place(-64), number(0));
  F.load(F.place(-64), 4);
  F.store(F.place(-56), number(0));
  F.block({0});
  F.store(F.place(-48), number(0));
  EXPECT_TRUE(sourceFrameZeroRuns(F.Func, image(), 56).empty());
}

TEST(SourceFrameObjects, FileStatusNeedsTheCompleteBoundOutput) {
  enum Change {
    None,
    Descriptor,
    Link,
    ChangedTarget,
    NoInterpreter,
    Unrelated,
    Prototype,
    WrongSlot,
    Short,
    Before,
    Store,
    Ordered,
    Overrun,
    ObservedAddress,
    AddressBits,
    AnotherRecord,
    Partial
  };
  for (auto Edit :
       {None, Descriptor, Link, ChangedTarget, NoInterpreter, Unrelated,
        Prototype, WrongSlot, Short, Before, Store, Ordered, Overrun,
        ObservedAddress, AddressBits, AnotherRecord, Partial}) {
    SCOPED_TRACE(Edit);
    auto Image = importing(Edit == Descriptor  ? "fstat"
                           : Edit == Link      ? "lstat"
                           : Edit == Unrelated ? "get_data"
                                               : "stat");
    Image.ELFMetadata.emplace();
    if (Edit != NoInterpreter)
      Image.ELFMetadata->Interpreter = "/lib64/ld-linux-x86-64.so.2";
    if (Edit == ChangedTarget)
      Image.ImportStubIndices.clear();
    Frame F;
    F.Func.CC = CallingConv::SysV_AMD64;
    F.moveStack(-168);
    F.Func.ObjectRegions = FrameObjects{{{-168, Edit == Short ? -32 : -16}}};
    if (Edit == AnotherRecord)
      F.Func.ObjectRegions->Regions.push_back({-16, -8});
    const auto Address = F.place(Edit == WrongSlot ? -160 : -168);
    const auto Member = F.place(Edit == Overrun ? -24 : -136);
    if (Edit == Before)
      F.load(Member, 4);
    const auto Layout =
        getTargetRegInfo(Image.Arch).integerArgumentLayout(Image.abiFormat());
    const uint16_t Size = Edit == Descriptor ? 4 : 8;
    auto Sig = std::make_shared<FixedIntegerCallArguments>();
    Sig->Parameters = {
        {SourceABICarrierKind::IntegerRegister, Layout.Registers[0], 0, Size},
        {SourceABICarrierKind::IntegerRegister, Layout.Registers[1], 0, 8}};
    const va_t Stub = 0x140009000;
    F.add(NdOp::CALL, F.value(4),
          {number(Stub), MedVar::makeConst(8, Size), Address});
    auto &Ops = F.Func.Blocks.front().Ops;
    Ops.back().IntegerCallSignature = Sig;
    F.load(Member, Edit == Partial ? 2 : 4);
    if (Edit == Ordered)
      Ops.back().MemoryOrdering = NdMemoryOrdering::Acquire;
    if (Edit == Store)
      F.store(Member, MedVar::makeConst(0, 4));
    if (Edit == ObservedAddress)
      F.add(NdOp::INT_EQUAL, F.value(1), {Address, number(0)});
    if (Edit == AddressBits)
      F.add(NdOp::INT_AND, F.value(), {Address, number(15)});
    F.add(NdOp::RETURN, none(), {});
    auto &Region = F.Func.ObjectRegions->Regions.front();
    for (auto Alignment : {0u, 16u}) {
      SCOPED_TRACE(Alignment);
      Region.BorrowAlignment = Alignment;
      auto Parts = sourceFrameObjects(F.Func, Image,
                                      Edit == Prototype ? std::set<va_t>{Stub}
                                                        : std::set<va_t>{});
      EXPECT_EQ(Region.BorrowAlignment, Alignment);
      if (Edit != None && Edit != Descriptor && Edit != Link) {
        EXPECT_TRUE(Parts.empty());
        continue;
      }
      ASSERT_EQ(Parts.size(), 1u);
      EXPECT_EQ(Parts.front().Type, SourceFrameObject::Kind::LinuxX64Stat);
      EXPECT_EQ(Parts.front().Offset, 0);
      EXPECT_FALSE(Parts.front().FollowingGuard);
    }
  }
}

struct KernelBorrows {
  Frame F;
  BinaryImage Image = image();

  KernelBorrows() {
    auto &Section = Image.Sections.emplace_back();
    Section.VA = Constants;
    Section.Size = Section.FileSz = 0x1000;
    Section.Flags = SegmentFlags::Readable;
    auto &Literal = Image.Segments[1].Data;
    Literal[0] = '%';
    Literal[2] = 'd';
  }

  void pass(const std::string &Name, std::vector<MedVar> Args,
            bool RegistersOnly = false) {
    const auto Slot = Variables + 8 * Image.Imports.size();
    Image.Imports.push_back({"ntoskrnl.exe", Name, 0, Slot});
    if (RegistersOnly) {
      const auto &Regs = getTargetRegInfo(Arch::X64).Win64ParamRegs;
      for (unsigned I = 0; I < Args.size() && I < 4; ++I)
        F.add(NdOp::COPY, reg(F.Values++, Regs[I], 1), {Args[I]});
    }
    F.pass(Args, Args.size() > 4 ? unsigned(Args.size()) - 4 : 0, Name);
    auto &Call = F.Func.CallInfos.back();
    Call.IsIndirect = true;
    Call.ArgumentsFromPrototype = Name != "_snwprintf";
    Call.VarArgFixedCount = Call.ArgumentsFromPrototype ? -1 : 3;
    Call.TargetAddr = Slot;
    auto &Op = F.Func.Blocks[F.At].Ops.back();
    Op.Opcode = NdOp::INDIR_CALL;
    Op.Inputs[0] = number(Slot);
    if (!RegistersOnly)
      for (const auto &Arg : Args)
        Op.addInput(Arg);
  }

  void outgoing(unsigned Index, MedVar Value) {
    F.store(F.place(F.Stack + 32 + 8 * (Index - 4)), Value);
    F.Func.Blocks[F.At].Ops.back().PrologueSave = true;
  }

  std::vector<SourceFrameObject> objects() const {
    return sourceFrameObjects(F.Func, Image);
  }
};

// Only four slots, in a different order from either C writer's choice.
// A borrowed ULONG is live at +4 until its reloaded zero edge. The in/out
// size then owns the entire word. Neither a name nor a call count proves it.
struct LifetimeBorrows : KernelBorrows {
  MedVar Low, High, Translated, Initial;
  size_t Carrier, Write, Reload, Link = 0;
  static MedVar u32(unsigned V) { return MedVar::makeConst(V, 4); }

  explicit LifetimeBorrows(bool Invert = false, int64_t Shift = 0,
                           bool Attributes = false) {
    const auto Begin = (Attributes ? -144 : -72) - Shift;
    F.moveStack((Attributes ? -248 : -168) - Shift);
    F.Func.ObjectRegions = FrameObjects{{{Begin, -40 - Shift}}};
    Translated = F.place(-72 - Shift);
    const auto Base = F.place(-64 - Shift);
    Low = F.place(-56 - Shift);
    High = F.place(-52 - Shift);
    const auto Section = F.place(-48 - Shift);

    if (Attributes) {
      const auto Name = F.place(Begin + 56);
      const auto Literal = MedVar::makeConst(
          Constants, 8, ConstantAddressProvenance::DataAddress);
      pass("RtlInitUnicodeString", {Name, Literal});
      F.store(F.place(Begin + 8), u32(48));
      F.store(F.place(Begin + 16), number(0));
      F.store(F.place(Begin + 24), Name);
      Link = F.Func.Blocks[0].Ops.size() - 1;
      F.store(F.place(Begin + 32), u32(0));
      F.store(F.place(Begin + 40), number(0));
      F.store(F.place(Begin + 48), number(0));
      const auto Handle = F.place(Begin);
      const auto Object = F.place(Begin + 8);
      pass("ZwOpenSection", {Handle, u32(0), Object});
    }

    Initial = F.load(First, 4);
    F.store(High, Initial);
    F.store(Low, u32(19));
    F.load(Low, 4);
    outgoing(4, Translated);
    Carrier = F.Func.Blocks[0].Ops.size() - 1;
    pass("HalTranslateBusAddress",
         {number(1), number(2), number(3), High, Translated});
    Image.Imports.back().Module = "HAL.dll";
    // Like an actual prototype-bound call with only four register operands.
    F.Func.Blocks[0].Ops.back().NumInputs = 5;
    F.block({0});
    F.store(Low, F.load(Second, 4));
    Write = F.Func.Blocks[1].Ops.size() - 1;
    const auto Observed = F.load(High, 4);
    Reload = F.Func.Blocks[1].Ops.size() - 1;
    const auto Test = F.add(Invert ? NdOp::INT_NOTEQUAL : NdOp::INT_EQUAL,
                            F.value(1), {Observed, u32(0)});
    F.add(NdOp::COND_BR, none(), {number(0), Test});
    F.block({1});
    F.load(Translated, 4);
    F.block({1});
    F.Func.Blocks[1].Ops.back().Inputs[0] =
        number(F.Func.Blocks[Invert ? 2 : 3].StartAddr);

    F.store(Base, number(0));
    F.store(Section, F.load(Translated));
    outgoing(9, u32(4));
    outgoing(8, u32(0));
    outgoing(7, u32(1));
    outgoing(6, Low);
    outgoing(5, Section);
    outgoing(4, number(0));
    pass("ZwMapViewOfSection", {First, Second, Base, number(0), number(0),
                                Section, Low, u32(1), u32(0), u32(4)});
  }
};

TEST(SourceFrameObjects, AReloadedZeroGuardSeparatesTwoLifetimes) {
  using K = SourceFrameObject::Kind;
  for (const bool Invert : {true, false}) {
    LifetimeBorrows B(Invert, Invert ? 64 : 0);
    const auto Parts = B.objects();
    ASSERT_EQ(Parts.size(), 4u);
    EXPECT_EQ(Parts[0].Type, K::LargeInteger);
    EXPECT_EQ(Parts[1].Type, K::Pointer);
    EXPECT_EQ(Parts[2].Type, K::GuardedSize);
    EXPECT_EQ(Parts[2].Offset, 16);
    EXPECT_EQ(Parts[3].Type, K::LargeInteger);
    EXPECT_EQ(Parts[3].Offset, 24);
  }
}

TEST(SourceFrameObjects, LifetimeBorrowsRespectExplicitPrototypes) {
  LifetimeBorrows B;
  const auto &Func = B.F.Func;
  const auto WithOverride = [&](va_t Address) {
    return sourceFrameObjects(Func, B.Image, {Address});
  };
  EXPECT_EQ(WithOverride(Entry + 0x100).size(), 4u);
  EXPECT_TRUE(WithOverride(Func.Entry).empty());
  for (const auto &C : Func.CallInfos)
    EXPECT_TRUE(WithOverride(C.TargetAddr).empty());

  // An override can be attached to the import slot or the bound veneer.
  auto &Call = B.F.Func.CallInfos.front();
  const va_t Slot = Call.TargetAddr;
  const va_t Stub = Entry + 0x80;
  ASSERT_TRUE(B.Image.recordImportStub(Stub, 0));
  Call.IsIndirect = false;
  Call.TargetAddr = Stub;
  auto &Op = B.F.Func.Blocks[Call.BlockId].Ops[Call.OpIdx];
  Op.Opcode = NdOp::CALL;
  Op.Inputs[0] = number(Stub);
  ASSERT_EQ(B.objects().size(), 4u);
  EXPECT_TRUE(WithOverride(Stub).empty());
  EXPECT_TRUE(WithOverride(Slot).empty());
}

TEST(SourceFrameObjects, AStaleHighHalfOrUnprovedPathRetainsStorage) {
  EXPECT_TRUE(LifetimeBorrows(false, 1).objects().empty());
  const auto Reject = [](auto Change) {
    LifetimeBorrows B;
    Change(B, B.F.Func.Blocks[1].Ops);
    EXPECT_TRUE(B.objects().empty());
  };
  Reject([](auto &B, auto &Ops) { Ops[B.Reload + 1].Inputs[0] = B.Initial; });
  Reject([](auto &B, auto &Ops) {
    Ops[B.Reload + 1].Inputs[1] = LifetimeBorrows::u32(1);
  });
  Reject([](auto &B, auto &Ops) {
    Ops.back().Inputs[0] = number(B.F.Func.Blocks[2].StartAddr);
  });
  Reject([](auto &B, auto &Ops) { Ops[B.Reload].SourceObserved = true; });
  Reject([](auto &B, auto &Ops) { Ops[B.Write].Inputs[1].Size = 8; });
  Reject([](auto &B, auto &) {
    B.F.Func.Blocks[3].Preds.push_back(2);
    B.F.Func.Blocks[2].Succs.push_back(3);
  });
  Reject([](auto &B, auto &) { B.F.load(B.High, 4); });
  Reject([](auto &B, auto &) { B.F.store(B.High, LifetimeBorrows::u32(0)); });
  Reject([](auto &B, auto &) { B.F.load(B.Low); });
  Reject([](auto &B, auto &) { B.F.store(First, B.High); });
  Reject([](auto &B, auto &) { B.F.load(B.F.plus(B.Low, First), 4); });
  Reject([](auto &B, auto &) { B.Image.Imports.front().Module = "other.dll"; });
  Reject([](auto &B, auto &) {
    B.F.Func.Blocks[0].Ops[B.Carrier].Inputs[1] = B.High;
  });
  Reject([](auto &B, auto &) {
    B.F.Func.CallInfos.front().StackArgumentOffsets[0] = 8;
  });
  Reject([](auto &B, auto &) { B.F.Func.CallInfos.back().Args[6] = B.High; });
}

TEST(SourceFrameObjects, EmbeddedDescriptorLinksStayWithinTheVerifiedRecord) {
  using K = SourceFrameObject::Kind;
  LifetimeBorrows B(false, 16, true);
  const auto Parts = B.objects();
  ASSERT_EQ(Parts.size(), 7u);
  EXPECT_EQ(Parts[0].Type, K::Pointer);
  EXPECT_EQ(Parts[1].Type, K::ObjectAttributes);
  EXPECT_EQ(Parts[1].Offset, 8);
  EXPECT_EQ(Parts[2].Type, K::UnicodeString);
  EXPECT_EQ(Parts[2].Offset, 56);
  EXPECT_EQ(Parts[5].Type, K::GuardedSize);
  EXPECT_EQ(Parts[5].Offset, 88);
  auto &Link = B.F.Func.Blocks[0].Ops[B.Link];
  const auto Original = Link.Inputs[1];
  Link.Inputs[1] = B.Translated;
  EXPECT_TRUE(B.objects().empty());
  Link.Inputs[1] = Original;
  Link.Inputs[1].Size = 4;
  EXPECT_TRUE(B.objects().empty());
  Link.Inputs[1] = Original;
  B.F.load(Link.Inputs[0]); // An independent observer of the retained link.
  EXPECT_TRUE(B.objects().empty());
}

TEST(SourceFrameObjects, OnlyADeadLowRegisterMirrorMayBeIgnored) {
  LifetimeBorrows B;
  auto LowView = reg(B.F.Values++, x86reg::RCX, 1);
  LowView.Size = 4;
  B.F.add(NdOp::SUBBYTES, LowView, {B.High, LifetimeBorrows::u32(0)});
  ASSERT_EQ(B.objects().size(), 4u);
  auto &Mirror = B.F.Func.Blocks.back().Ops.back();
  Mirror.SourceObserved = true;
  EXPECT_TRUE(B.objects().empty());
  Mirror.SourceObserved = false;
  B.F.store(First, LowView);
  EXPECT_TRUE(B.objects().empty());
}

struct NameBorrows : KernelBorrows {
  MedVar Handle, Buffer;

  explicit NameBorrows(uint64_t Count = 12, bool RegistersOnly = true,
                       int64_t Padding = 0) {
    F.moveStack(-136 - Padding);
    F.Func.ObjectRegions = FrameObjects{{{-104 - Padding, -8}}};
    Handle = F.place(-104);
    auto Name = F.place(-96);
    Buffer = F.place(-80);
    F.store(Handle, number(0));
    const auto Format =
        MedVar::makeConst(Constants, 8, ConstantAddressProvenance::DataAddress);
    const auto Value = F.add(NdOp::INT_ZEXT, F.value(), {F.load(First, 4)});
    pass("_snwprintf", {Buffer, number(Count), Format, Value}, RegistersOnly);
    pass("RtlInitUnicodeString", {Name, Buffer});
    pass("IoCreateSynchronizationEvent", {Name, Handle});
    pass("_snwprintf", {F.place(-48), number(13), Format, Value},
         RegistersOnly);
  }
};

struct DeviceBorrows : KernelBorrows {
  MedVar Output, Link;
  size_t Transport;

  DeviceBorrows() {
    F.moveStack(-168);
    F.Func.ObjectRegions = FrameObjects{{{-104, -8}}};
    F.save(x86reg::RBX, -8);
    Output = F.place(-104);
    const auto Name = F.place(-96);
    Link = F.place(-80);
    const auto Buffer = F.place(-64);
    const auto Format =
        MedVar::makeConst(Constants, 8, ConstantAddressProvenance::DataAddress);
    pass("_snwprintf", {Buffer, number(13), Format, number(7)}, true);
    pass("RtlInitUnicodeString", {Name, Buffer});
    outgoing(6, Output);
    Transport = F.Func.Blocks[0].Ops.size() - 1;
    outgoing(5, number(0));
    outgoing(4, number(0));
    pass("IoCreateDevice",
         {First, number(8), Name, number(1), number(0), number(0), Output});
    F.block({0});
    pass("RtlInitUnicodeString", {Link, Buffer});
    pass("IoCreateSymbolicLink", {Link, Name});
    pass("IoDeleteSymbolicLink", {Link});
    pass("IoDeleteDevice", {F.load(Output)});
    F.load(F.place(-8)); // Restore the saved register, outside the record.
  }
};

TEST(SourceFrameObjects, LinkAndDeviceUseOnlyTheirProvedArguments) {
  DeviceBorrows B;
  const auto Parts = B.objects();
  ASSERT_EQ(Parts.size(), 4u);
  EXPECT_EQ(Parts[0].Offset, 0);
  EXPECT_EQ(Parts[1].Type, SourceFrameObject::Kind::UnicodeString);
  EXPECT_EQ(Parts[2].Offset, 24);
  EXPECT_EQ(Parts.back().Type, SourceFrameObject::Kind::WideBuffer);
  const auto Reject = [](auto Change) {
    DeviceBorrows Bad;
    Change(Bad);
    EXPECT_TRUE(Bad.objects().empty());
  };
  Reject([](auto &D) { D.F.load(D.Output, 4); });
  Reject([](auto &D) { D.F.load(D.F.place(-8), 4); });
  Reject([](auto &D) { D.pass("IoDeleteDevice", {D.Output}); });
  Reject([](auto &D) { D.pass("IoDeleteSymbolicLink", {D.Output}); });
  Reject([](auto &D) { D.outgoing(4, D.Link); });
  Reject([](auto &D) { D.F.Func.CallInfos[2].IntegerRegisterArgCount = 2; });
  Reject([](auto &D) { D.F.Func.CallInfos[2].StackArgumentOffsets[2] = 8; });
  Reject(
      [](auto &D) { D.F.Func.Blocks[0].Ops[D.Transport].Inputs[1] = D.Link; });
  Reject([](auto &D) {
    D.F.Func.Blocks[0].Ops[D.Transport].PrologueSave = false;
  });
  Reject([](auto &D) {
    auto &Ops = D.F.Func.Blocks[0].Ops;
    Ops[D.Transport + 2].Inputs[0] = Ops[D.Transport].Inputs[0];
  });
  Reject([](auto &D) {
    D.F.block({0});
    D.pass("IoDeleteSymbolicLink", {D.Link}); // Initialized only in a sibling.
  });
  Reject([](auto &D) { D.F.Func.Blocks[1].Succs.push_back(0); });
}

struct OutputBorrows : KernelBorrows {
  MedVar Byte, Word;

  OutputBorrows() {
    F.moveStack(-96);
    F.Func.ObjectRegions = FrameObjects{{{-32, -16}}};
    Byte = F.place(-32);
    Word = F.place(-24);
    outgoing(5, Word);
    outgoing(4, Byte);
    pass("HalGetInterruptVector",
         {number(1), number(0), First, Second, Byte, Word}, true);
    auto &Call = F.Func.CallInfos.back();
    Image.Imports.back().Module = "HAL.dll";
    EXPECT_TRUE(Image.recordImportStub(Entry + 0x80, 0));
    Call.IsIndirect = Call.ArgumentsFromPrototype = Call.StackArgumentsCounted =
        false;
    Call.StackArgumentOffsets.clear();
    Call.TargetAddr = Entry + 0x80;
    auto &Op = F.Func.Blocks[0].Ops.back();
    Op.Opcode = NdOp::CALL;
    Op.Inputs[0] = number(Call.TargetAddr);
    F.load(Byte, 1);
    F.load(Word, 8);
  }
};

TEST(SourceFrameObjects, ThunkOutputsRequireExactSlotsAndLoadWidths) {
  OutputBorrows B;
  const auto Parts = B.objects();
  ASSERT_EQ(Parts.size(), 2u);
  EXPECT_EQ(Parts[1].Offset, 8);
  const auto Reject = [](auto Change) {
    OutputBorrows Bad;
    Change(Bad);
    EXPECT_TRUE(Bad.objects().empty());
  };
  Reject([](auto &D) { D.Image.ImportStubIndices.clear(); });
  Reject([](auto &D) { D.Image.Imports[0].Module = "unknown.dll"; });
  Reject([](auto &D) { D.F.Func.CallInfos[0].Args[5] = D.Byte; });
  Reject([](auto &D) { D.F.Func.CallInfos[0].Args[0] = D.Word; });
  Reject([](auto &D) { D.F.load(D.Byte, 8); });
  Reject([](auto &D) { D.F.load(D.F.place(-31), 1); });
  Reject([](auto &D) { D.F.store(D.Word, number(0)); });
}

TEST(SourceFrameObjects, TerminationSeparatesStorageNotTheWriteCount) {
  using Kind = SourceFrameObject::Kind;
  for (bool Registers : {false, true}) {
    for (unsigned Count : {11, 12}) {
      NameBorrows B(Count, Registers);
      const auto Parts = B.objects();
      ASSERT_EQ(Parts.size(), 4u);
      EXPECT_EQ(Parts[0].Type, Kind::Handle);
      EXPECT_EQ(Parts[1].Type, Kind::UnicodeString);
      EXPECT_EQ(Parts[2].Type, Kind::WideBuffer);
      EXPECT_EQ(Parts[2].Offset, 24);
      EXPECT_EQ(Parts[3].Offset, 56);
      EXPECT_EQ(Parts[3].Type, Count == 11 ? Kind::WideView : Kind::WideBuffer);
    }
  }
  // A fixed decimal value can fit where an arbitrary signed int would not.
  NameBorrows Fixed(3, false);
  auto &Call = Fixed.F.Func.CallInfos.front();
  Fixed.F.Func.Blocks[0].Ops[Call.OpIdx].Inputs[4] = Call.Args[3] = number(12);
  const auto Parts = Fixed.objects();
  ASSERT_EQ(Parts.size(), 4u);
  EXPECT_EQ(Parts.back().Type, Kind::WideBuffer);
}

TEST(SourceFrameObjects, UnusedPrefixDoesNotRebaseBorrowedObjects) {
  NameBorrows B(12, true, 16);
  const auto Parts = B.objects();
  ASSERT_EQ(Parts.size(), 4u);
  EXPECT_EQ(Parts.front().Offset, 16);
  EXPECT_EQ(Parts.back().Offset, 72);
  B.F.load(B.F.place(-112), 8);
  EXPECT_TRUE(B.objects().empty());
}

TEST(SourceFrameObjects, RecheckEveryUseOfAnImportedBorrow) {
  for (bool Registers : {false, true}) {
    NameBorrows B(12, Registers);
    // A generic import may observe an address. These complete bindings
    // establish a more specific contract for this reading view only.
    auto &Region = B.F.Func.ObjectRegions->Regions.front();
    Region.BorrowAlignment = 16;
    EXPECT_EQ(B.objects().size(), 4u);
    EXPECT_EQ(Region.BorrowAlignment, 16u);
    B.F.add(NdOp::INT_AND, B.F.value(), {B.Buffer, number(15)});
    EXPECT_TRUE(B.objects().empty());
    EXPECT_EQ(Region.BorrowAlignment, 16u);
  }
}

TEST(SourceFrameObjects, EveryAliasAndImportMustMatchItsContract) {
  const auto Reject = [](auto Change) {
    NameBorrows B;
    Change(B);
    EXPECT_TRUE(B.objects().empty());
  };
  Reject([](auto &B) { B.Image.Imports[1].Module = "other.dll"; });
  Reject([](auto &B) { B.Image.Imports[0].IsDelayImport = true; });
  Reject([](auto &B) { B.Image.Segments[1].Data[2] = 'n'; });
  Reject([](auto &B) { B.Image.Segments[1].Flags = SegmentFlags::Writable; });
  Reject([](auto &B) { B.F.Func.CallInfos[0].Args[1] = number(2); });
  Reject([](auto &B) {
    // A late partial register write invalidates an otherwise sound binding.
    const auto &Call = B.F.Func.CallInfos[0];
    B.F.Func.Blocks[0].Ops[Call.OpIdx - 1].Output.Size = 4;
  });
  Reject([](auto &B) { B.F.Func.CallInfos[0].Args[3] = B.Handle; });
  Reject([](auto &B) { B.F.Func.CallInfos[1].Args[1] = B.Handle; });
  Reject([](auto &B) { B.F.Func.CallInfos[1].TargetAddr += 8; });
  Reject([](auto &B) { B.F.Func.AnalystStackFrame = true; });
  Reject([](auto &B) { B.F.store(B.Handle, MedVar::makeConst(0, 4)); });
  Reject([](auto &B) { B.F.store(B.Handle, number(1)); });
  Reject([](auto &B) { B.F.store(First, B.Buffer); });
  Reject([](auto &B) { B.F.load(B.Buffer, 2); });
  Reject([](auto &B) { B.F.call("unresolved"); });
  Reject([](auto &B) { B.F.add(NdOp::INTRINSIC, none(), {}); });
  Reject([](auto &B) { B.F.block({0}); });
  Reject([](auto &B) {
    B.F.add(NdOp::INT_EQUAL, B.F.value(1), {B.Buffer, B.Handle});
  });
  NameBorrows Crossing(17);
  EXPECT_TRUE(Crossing.objects().empty());
}

TEST(SourceFrameSuffix, OnlyCompleteDirectBorrowsLetTheObjectMove) {
  BorrowedSuffix F;
  F.Callee.store(F.Parameter, number(0));
  F.Callee.store(F.Callee.plus(F.Parameter, number(56)), number(1));
  const auto Proof = F.proof();
  ASSERT_TRUE(Proof);
  EXPECT_EQ(Proof->Bytes, 96);
  EXPECT_EQ(Proof->ScalarBytes, 4);
  EXPECT_EQ(Proof->Offset, 32);
  EXPECT_EQ(Proof->Alignment, 8u);
  EXPECT_FALSE(sourceBufferByteCopies(F.Callee.Func, image()));

  auto &Call = F.Caller.Func.CallInfos.front();
  Call.IsIndirect = true;
  EXPECT_FALSE(F.proof());
  Call.IsIndirect = false;
  ++F.Callee.Func.Entry;
  EXPECT_FALSE(F.proof());
  --F.Callee.Func.Entry;
  F.Caller.Func.ObjectRegions->ReturnsAgain = true;
  EXPECT_FALSE(F.proof());
  F.Caller.Func.ObjectRegions->ReturnsAgain = false;
  F.Caller.Func.ObjectRegions->ByNumber = true;
  EXPECT_FALSE(F.proof());
  F.Caller.Func.ObjectRegions->ByNumber = false;
  F.Caller.Func.ObjectRegions->Regions.front().BorrowAlignment = 16;
  EXPECT_FALSE(F.proof());
  F.Caller.Func.ObjectRegions->Regions.front().BorrowAlignment = 0;
  ASSERT_TRUE(F.proof());
  F.Caller.load(F.Caller.place(-92), 4);
  EXPECT_FALSE(F.proof());
}

TEST(SourceFrameSuffix, RejectsBackwardOverrunOrObservableAddresses) {
  for (const auto Displacement : {-32, -1, 57, 64}) {
    BorrowedSuffix F;
    F.Callee.store(F.Parameter, number(0));
    F.Callee.store(F.Callee.plus(F.Parameter, number(Displacement)), number(1));
    EXPECT_FALSE(F.proof());
  }
  BorrowedSuffix F;
  F.Callee.store(F.Parameter, number(0));
  auto Bad = F;
  Bad.Callee.store(number(Variables), Bad.Parameter);
  EXPECT_FALSE(Bad.proof());
  Bad = F;
  Bad.Callee.add(NdOp::RETURN, none(), {Bad.Parameter});
  EXPECT_FALSE(Bad.proof());
  Bad = F;
  Bad.Callee.add(NdOp::INT_EQUAL, Bad.Callee.value(1),
                 {Bad.Parameter, number(Variables)});
  EXPECT_FALSE(Bad.proof());
  Bad = F;
  Bad.Caller.store(number(Variables), Bad.Buffer);
  EXPECT_FALSE(Bad.proof());
  Bad = F;
  Bad.Caller.load(Bad.Caller.plus(Bad.Buffer, First), 1);
  EXPECT_FALSE(Bad.proof());
  Bad = F;
  Bad.Caller.load(Bad.Caller.place(-112), 8);
  EXPECT_FALSE(Bad.proof());
}

TEST(SourceFrameSuffix, OrderedMemoryIsNotAnOrdinaryBuffer) {
  BorrowedSuffix F;
  F.Callee.store(F.Parameter, number(0));
  ASSERT_TRUE(F.proof());
  auto &Store = F.Callee.Func.Blocks.front().Ops.back();
  Store.MemoryOrdering = NdMemoryOrdering::Release;
  EXPECT_FALSE(F.proof());
  Store.MemoryOrdering = NdMemoryOrdering::None;
  Store.SourceObserved = true;
  EXPECT_FALSE(F.proof());
  Store.SourceObserved = false;
  F.Caller.load(F.Buffer, 4);
  F.Caller.Func.Blocks.front().Ops.back().MemoryOrdering =
      NdMemoryOrdering::Acquire;
  EXPECT_FALSE(F.proof());
}

TEST(SourceFrameSuffix, MinimumAlsoAccountsForTheCallerAndDisplacements) {
  BorrowedSuffix F;
  F.Callee.store(F.Parameter, MedVar::makeConst(1, 2));
  ASSERT_TRUE(F.proof());
  EXPECT_EQ(F.proof()->Alignment, 4u);
  F.Caller.load(F.Caller.place(-48), 8);
  ASSERT_TRUE(F.proof());
  EXPECT_EQ(F.proof()->Alignment, 8u);
  // Moving the suffix can still be safe without proving a new alignment.
  auto Other = F;
  Other.Caller.load(Other.Caller.place(-78), 4);
  ASSERT_TRUE(Other.proof());
  EXPECT_EQ(Other.proof()->Alignment, 0u);
  F.Callee.store(F.Callee.plus(F.Parameter, number(4)), number(1));
  ASSERT_TRUE(F.proof());
  EXPECT_EQ(F.proof()->Alignment, 0u);
}

TEST(SourceFrameSuffix, RequiresTheBoundSlotAndNoReload) {
  BorrowedSuffix F(true);
  F.Callee.store(F.Parameter, number(0));
  ASSERT_TRUE(F.proof());
  // The same outgoing word is at -120 in the caller and +48 in the
  // callee. A direct stack operand can read it without a LOAD from SP.
  auto Other = F;
  auto Word = Other.Caller.value();
  Word.Kind = MedVar::Stack;
  Word.StackOff = -120;
  Other.Caller.store(number(Variables), Word);
  EXPECT_FALSE(Other.proof());
  Other = F;
  Word.StackOff = 48;
  Other.Callee.store(number(Variables), Word);
  EXPECT_FALSE(Other.proof());

  auto &Caller = F.Caller.Func;
  auto &Call = Caller.CallInfos.front();
  auto &Store = Caller.Blocks.front().Ops[Call.OpIdx - 1];
  Store.PrologueSave = false;
  EXPECT_FALSE(F.proof());
  Store.PrologueSave = true;
  Store.Inputs[1].Size = 4;
  EXPECT_FALSE(F.proof());
  Store.Inputs[1] = F.Buffer;
  ASSERT_TRUE(F.proof());
  const auto Site = Call.OpIdx;
  --Call.OpIdx;
  EXPECT_FALSE(F.proof());
  Call.OpIdx = Site;
  F.Caller.Func.CallInfos.front().StackArgumentsCounted = false;
  EXPECT_FALSE(F.proof());
  F.Caller.Func.CallInfos.front().StackArgumentsCounted = true;
  F.Callee.load(F.Callee.plus(StackPointer, number(48)));
  EXPECT_FALSE(F.proof());
}

TEST(SourceFrameSuffix, FollowsTheActualIncomingRegister) {
  BorrowedSuffix F;
  F.Callee.add(NdOp::COPY, First, {First});
  F.Callee.store(F.Callee.plus(First, number(8)), number(7));
  ASSERT_TRUE(F.proof());
  F.Callee.store(number(Variables), First);
  EXPECT_FALSE(F.proof());
}

TEST(SourceFrameSuffix, EveryIncomingIndexMustFitIncludingTheStoreWidth) {
  BorrowedSuffix F;
  auto &B = F.Callee;
  const int Loop = B.block({0});
  auto &Header = B.Func.Blocks[Loop];
  Header.Preds.push_back(Loop);
  Header.Succs.push_back(Loop);
  const auto Next = B.value(4);
  B.join({{0, MedVar::makeConst(0, 4)}, {Loop, Next}});
  auto &I = Header.Phis.back().Output;
  I.Size = 4;
  const auto Wide = B.add(NdOp::INT_ZEXT, B.value(), {I});
  const auto Offset = B.add(NdOp::INT_MULT, B.value(), {Wide, number(8)});
  B.store(B.plus(F.Parameter, Offset), number(1));
  B.add(NdOp::INT_ADD, Next, {I, MedVar::makeConst(1, 4)});
  const auto Copy = B.add(NdOp::INT_ZEXT, B.value(), {Next});
  const auto Low = B.add(NdOp::SUBBYTES, B.value(4), {Copy, number(0)});
  const auto Compare =
      B.add(NdOp::INT_LESS, B.value(1), {Low, MedVar::makeConst(8, 4)});
  B.add(NdOp::COND_BR, none(), {number(Header.StartAddr), Compare});
  const int Exit = B.block({Loop});
  B.add(NdOp::RETURN, none(), {});
  ASSERT_TRUE(F.proof());
  // The borrower alone must select the very same memory spelling, even
  // before any caller has been rendered. Its writes stay eight bytes wide.
  EXPECT_TRUE(sourceBufferByteCopies(B.Func, image()));
  EXPECT_FALSE(sourceBufferByteCopies(B.Func, image(BinaryFormat::ELF)));
  EXPECT_EQ(F.proof()->Alignment, 4u);
  auto Ordered = F;
  auto &Write = Ordered.Callee.Func.Blocks[Loop].Ops[3];
  ASSERT_EQ(Write.Opcode, NdOp::STORE);
  Write.MemoryOrdering = NdMemoryOrdering::Release;
  EXPECT_FALSE(sourceBufferByteCopies(Ordered.Callee.Func, image()));
  EXPECT_FALSE(Ordered.proof());
  auto Ambiguous = F;
  auto Other = Second;
  Other.Kind = MedVar::Param;
  Ambiguous.Callee.Func.Params.push_back(Other);
  auto &Caller = Ambiguous.Caller.Func;
  auto &Call = Caller.CallInfos.front();
  Call.Args.push_back(number(0));
  Caller.Blocks.front().Ops[Call.OpIdx].addInput(number(0));
  EXPECT_FALSE(sourceBufferByteCopies(Ambiguous.Callee.Func, image()));
  ASSERT_TRUE(Ambiguous.proof());
  EXPECT_EQ(Ambiguous.proof()->Alignment, 8u);
  auto Straddles = F;
  auto &Scale = Straddles.Callee.Func.Blocks[Loop].Ops[1];
  ASSERT_EQ(Scale.Opcode, NdOp::INT_MULT);
  Scale.Inputs[1] = number(6);
  EXPECT_FALSE(sourceBufferByteCopies(Straddles.Callee.Func, image()));
  ASSERT_TRUE(Straddles.proof());
  EXPECT_EQ(Straddles.proof()->Alignment, 0u);
  auto Captures = F;
  Captures.Callee.store(number(Variables), Captures.Parameter);
  EXPECT_FALSE(sourceBufferByteCopies(Captures.Callee.Func, image()));
  EXPECT_FALSE(Captures.proof());
  auto &Ops = B.Func.Blocks[Loop].Ops;
  auto &Guard = Ops[Ops.size() - 2];
  Guard.Inputs[1].ConstVal = 9;
  EXPECT_FALSE(F.proof());
  Guard.Inputs[1].ConstVal = 8;
  Guard.Inputs[0] = B.Func.Blocks[Loop].Phis.front().Output;
  EXPECT_FALSE(F.proof());
  EXPECT_FALSE(sourceBufferByteCopies(B.Func, image()));
  Guard.Inputs[0] = Low;
  Ops.back().Inputs[0] = number(B.Func.Blocks[Exit].StartAddr);
  EXPECT_FALSE(F.proof());
}

TEST(SourceFrameSuffix, AForwardScanMustCancelTheSameBaseOnEachAccess) {
  BorrowedSuffix F;
  F.Callee.store(F.Parameter, number(1));
  auto &B = F.Caller;
  B.Func.ObjectRegions->Indexed = true;
  const auto I = B.load(B.place(-112), 4);
  const auto Offset = B.add(NdOp::INT_ZEXT, B.value(), {I});
  const auto Start = B.plus(Offset, First);
  const auto Difference = B.add(NdOp::INT_SUB, B.value(), {F.Buffer, First});
  const auto Next = B.value();
  const int Loop = B.block({0});
  auto &Header = B.Func.Blocks[Loop];
  Header.Preds.push_back(Loop);
  Header.Succs.push_back(Loop);
  const auto Cursor = B.join({{0, Start}, {Loop, Next}});
  B.load(B.plus(Difference, Cursor), 1);
  B.add(NdOp::INT_ADD, Next, {Cursor, number(2)});
  B.add(NdOp::COND_BR, none(), {number(Header.StartAddr), B.value(1)});
  B.block({Loop});
  B.add(NdOp::RETURN, none(), {});
  ASSERT_TRUE(F.proof());
  EXPECT_EQ(F.proof()->Alignment, 8u);
  // Direction alone does not prove that the initial offset is even.
  auto Wider = F;
  auto &Read = Wider.Caller.Func.Blocks[Loop].Ops[1];
  ASSERT_EQ(Read.Opcode, NdOp::LOAD);
  Read.Output.Size = 2;
  ASSERT_TRUE(Wider.proof());
  EXPECT_EQ(Wider.proof()->Alignment, 0u);
  auto &Step = B.Func.Blocks[Loop].Ops[2];
  Step.Inputs[1] = number(-2);
  EXPECT_FALSE(F.proof());
  Step.Inputs[1] = number(2);
  auto &Setup = B.Func.Blocks.front().Ops;
  Setup.back().Inputs[1] = Second;
  EXPECT_FALSE(F.proof());
  Setup.back().Inputs[1] = First;
  // MedVar identity alone ignores the width of this use.
  Setup.back().Inputs[1].Size = 4;
  EXPECT_FALSE(F.proof());
  Setup.back().Inputs[1] = First;
  Setup[Setup.size() - 3].Opcode = NdOp::INT_SEXT;
  EXPECT_FALSE(F.proof());
}

} // namespace
