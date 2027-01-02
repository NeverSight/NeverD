//===- FrameVariableTests.cpp - Where debug information puts locals ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Every variable of a frame is known by the distance of its first byte from
/// the stack pointer the function is entered with, whatever its records count
/// from, and none is named at a place they do not tell.
///
//===----------------------------------------------------------------------===//

#include "../../lib/debug/DWARFFrames.h"
#include "../../lib/debug/FrameVariables.h"
#include "../../lib/debug/PDBProcedureFrame.h"
#include "gtest/gtest.h"

#include "neverd/ir/DeclaredType.h"
#include "neverd/ir/NdTypes.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/FrameRegisters.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/BinaryFormat/Dwarf.h"
#include "llvm/DebugInfo/CodeView/SymbolRecord.h"
#include "llvm/DebugInfo/CodeView/SymbolSerializer.h"
#include "llvm/Support/Allocator.h"
#include "llvm/Support/DataExtractor.h"

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <vector>

using namespace neverd;

namespace {

//===----------------------------------------------------------------------===//
// Variables that share a frame
//===----------------------------------------------------------------------===//

VariableSym variable(const char *Name, TypeRef Type, bool IsParam = false) {
  VariableSym Result;
  Result.Name = Name;
  Result.Type = std::move(Type);
  Result.IsParam = IsParam;
  return Result;
}

TypeRef word() { return NdType::makeInt(4, false); }
TypeRef wide() { return NdType::makeInt(8, false); }
TypeRef bytes(uint32_t Count) {
  return NdType::makeArray(NdType::makeInt(1, false), Count, Count);
}

/// The answer at \p Place as "name:bytes", with nothing for what it leaves
/// open, or "-".
std::string at(const FrameVariables &Frame, int64_t Place) {
  const auto Found = Frame.at(Place);
  if (!Found)
    return "-";
  EXPECT_EQ(Found->StackOffset, Place);
  const auto Size = declaredTypeSize(Found->Type);
  return Found->Name + ":" + (Size ? std::to_string(*Size) : "");
}

TEST(FrameVariables, APlaceHasOneVariable) {
  FrameVariables Frame;
  Frame.add(-24, variable("text", bytes(10)));
  Frame.add(-40, variable("first", wide()));
  Frame.add(-32, variable("second", wide()));
  Frame.settle();
  EXPECT_EQ(at(Frame, -40), "first:8");
  EXPECT_EQ(at(Frame, -32), "second:8");
  EXPECT_EQ(at(Frame, -24), "text:10");
  // Within one, between two and outside all of them begins none.
  for (int64_t Place : {-48, -39, -36, -31, -20, -14, 0})
    EXPECT_EQ(at(Frame, Place), "-") << Place;
}

TEST(FrameVariables, SharedStorageHasTheNameAllItsVariablesHave) {
  FrameVariables Frame;
  Frame.add(-8, variable("i", word()));
  Frame.add(-8, variable("i", word()));
  Frame.add(-16, variable("i", word()));
  Frame.add(-16, variable("j", word()));
  Frame.add(-24, variable("whole", wide()));
  Frame.add(-24, variable("half", word()));
  Frame.add(-32, variable("number", wide()));
  Frame.add(-32, variable("real", NdType::makeFloat(8)));
  Frame.settle();
  EXPECT_EQ(at(Frame, -8), "i:4");
  EXPECT_EQ(at(Frame, -16), ":4");
  EXPECT_EQ(at(Frame, -24), "-");
  EXPECT_EQ(at(Frame, -32), "-");
}

TEST(FrameVariables, OnesThatOverlapAreNotTold) {
  FrameVariables Frame;
  Frame.add(-64, variable("early", bytes(40)));
  Frame.add(-60, variable("inside", word()));
  Frame.add(-32, variable("across", wide()));
  Frame.add(-20, variable("free", word()));
  Frame.settle();
  EXPECT_EQ(at(Frame, -64), "-");
  EXPECT_EQ(at(Frame, -60), "-");
  // The longest reaches past the one between.
  EXPECT_EQ(at(Frame, -32), "-");
  EXPECT_EQ(at(Frame, -20), "free:4");
}

TEST(FrameVariables, AParametersHomeCanHoldALocal) {
  FrameVariables Frame;
  Frame.add(8, variable("count", word(), /*IsParam=*/true));
  Frame.add(8, variable("total", wide()));
  Frame.add(16, variable("kept", wide(), /*IsParam=*/true));
  Frame.settle();
  EXPECT_EQ(at(Frame, 8), "total:8");
  EXPECT_EQ(at(Frame, 16), "kept:8");
}

TEST(FrameVariables, ATypeIsTheLargestThatMayBeginThere) {
  {
    FrameVariables Frame;
    Frame.add(-8, variable("small", word()));
    Frame.add(-32, variable("large", bytes(16)));
    Frame.addElsewhere(variable("moved", wide()));
    Frame.settle();
    EXPECT_EQ(at(Frame, -8), "small:");
    EXPECT_EQ(at(Frame, -32), "large:16");
  }
  {
    FrameVariables Frame;
    Frame.add(-8, variable("small", word()));
    Frame.add(-32, variable("open", nullptr));
    Frame.settle();
    EXPECT_EQ(at(Frame, -8), "small:");
    EXPECT_EQ(at(Frame, -32), "open:");
  }
  for (const bool Unread : {false, true}) {
    FrameVariables Frame;
    Frame.add(-8, variable("small", word()));
    if (Unread)
      Frame.addUnread();
    else
      Frame.addElsewhere(variable("open", nullptr));
    Frame.settle();
    EXPECT_EQ(at(Frame, -8), "small:") << Unread;
  }
}

//===----------------------------------------------------------------------===//
// CodeView
//===----------------------------------------------------------------------===//

using llvm::codeview::CPUType;
using llvm::codeview::EncodedFramePtrReg;
using llvm::codeview::RegisterId;
using pdb_loader_detail::FrameRegister;
using pdb_loader_detail::ProcedureFrame;

/// The records of one procedure in the order they are read.
class Procedure {
public:
  explicit Procedure(CPUType CPU,
                     std::optional<FrameRegister> Register = std::nullopt)
      : Frame(CPU, Register ? &*Register : nullptr) {}

  Procedure &frame(uint32_t Bytes, uint32_t Saved, EncodedFramePtrReg Locals,
                   EncodedFramePtrReg Params, bool Alloca = false) {
    llvm::codeview::FrameProcSym Symbol(
        llvm::codeview::SymbolRecordKind::FrameProcSym);
    Symbol.TotalFrameBytes = Bytes;
    Symbol.BytesOfCalleeSavedRegisters = Saved;
    Symbol.Flags = llvm::codeview::FrameProcedureOptions(
        uint32_t(Locals) << 14 | uint32_t(Params) << 16 | uint32_t(Alloca));
    return add(Symbol);
  }
  Procedure &local(const char *Name, bool IsParam = false) {
    llvm::codeview::LocalSym Symbol(llvm::codeview::SymbolRecordKind::LocalSym);
    Symbol.Name = Name;
    Symbol.Flags = IsParam ? llvm::codeview::LocalSymFlags::IsParameter
                           : llvm::codeview::LocalSymFlags::None;
    return add(Symbol);
  }
  /// In a range, counted from what the frame record names.
  Procedure &inFrame(int32_t Offset) {
    llvm::codeview::DefRangeFramePointerRelSym Symbol(
        llvm::codeview::SymbolRecordKind::DefRangeFramePointerRelSym);
    Symbol.Hdr.Offset = Offset;
    return add(Symbol);
  }
  /// The same everywhere in the procedure.
  Procedure &everywhere(int32_t Offset) {
    llvm::codeview::DefRangeFramePointerRelFullScopeSym Symbol(
        llvm::codeview::SymbolRecordKind::DefRangeFramePointerRelFullScopeSym);
    Symbol.Offset = Offset;
    return add(Symbol);
  }
  Procedure &from(RegisterId Register, int32_t Offset, bool Member = false) {
    llvm::codeview::DefRangeRegisterRelSym Symbol(
        llvm::codeview::SymbolRecordKind::DefRangeRegisterRelSym);
    Symbol.Hdr.Register = uint16_t(Register);
    Symbol.Hdr.Flags =
        Member ? llvm::codeview::DefRangeRegisterRelSym::IsSubfieldFlag : 0;
    Symbol.Hdr.BasePointerOffset = Offset;
    return add(Symbol);
  }
  /// The record of a debugger that reads no ranges.
  Procedure &plain(const char *Name, RegisterId Register, int32_t Offset) {
    llvm::codeview::RegRelativeSym Symbol(
        llvm::codeview::SymbolRecordKind::RegRelativeSym);
    Symbol.Name = Name;
    Symbol.Register = Register;
    Symbol.Offset = uint32_t(Offset);
    return add(Symbol);
  }
  Procedure &fromEBP(const char *Name, int32_t Offset) {
    llvm::codeview::BPRelativeSym Symbol(
        llvm::codeview::SymbolRecordKind::BPRelativeSym);
    Symbol.Name = Name;
    Symbol.Offset = Offset;
    return add(Symbol);
  }
  Procedure &inlined() {
    llvm::codeview::InlineSiteSym Symbol(
        llvm::codeview::SymbolRecordKind::InlineSiteSym);
    return add(Symbol);
  }
  Procedure &endInlined() {
    llvm::codeview::ScopeEndSym Symbol(
        llvm::codeview::SymbolRecordKind::InlineSiteEnd);
    return add(Symbol);
  }

  /// "name@place" for each variable, "name@?" for one of unknown place, with
  /// a star for the procedure's parameters.
  std::string places() const {
    std::string Text;
    for (const auto &Local : Frame.locals())
      Text += (Text.empty() ? "" : " ") + Local.Variable.Name +
              (Local.Variable.IsParam ? "*@" : "@") +
              (Local.Place ? std::to_string(*Local.Place) : "?");
    return Text;
  }

private:
  template <typename Symbol> Procedure &add(Symbol &Record) {
    llvm::BumpPtrAllocator Storage;
    Frame.read(llvm::codeview::SymbolSerializer::writeOneSymbol(
        Record, Storage, llvm::codeview::CodeViewContainer::Pdb));
    return *this;
  }

  ProcedureFrame Frame;
};

constexpr auto kNone = EncodedFramePtrReg::None;
constexpr auto kStack = EncodedFramePtrReg::StackPtr;
constexpr auto kFrame = EncodedFramePtrReg::FramePtr;
constexpr auto kBase = EncodedFramePtrReg::BasePtr;

TEST(PDBProcedureFrame, X64CountsFromTheStackPointerOfTheBody) {
  // push rdi; push rbx; sub rsp, 72: 88 bytes below the entry.
  EXPECT_EQ(Procedure(CPUType::X64)
                .frame(72, 16, kStack, kStack)
                .local("count", /*IsParam=*/true)
                .inFrame(96)
                .local("text")
                .inFrame(32)
                .places(),
            "count*@8 text@-56");
  // MSVC states the frame behind the variables of what it optimizes.
  EXPECT_EQ(Procedure(CPUType::X64)
                .local("text")
                .everywhere(32)
                .from(RegisterId::RSP, 40)
                .frame(72, 16, kStack, kStack)
                .places(),
            "text@-56 text@-48");
  // No record states the frame.
  EXPECT_EQ(Procedure(CPUType::X64).local("text").inFrame(32).places(),
            "text@?");
}

TEST(PDBProcedureFrame, X64FrameRegistersStandWhereTheUnwindDataPutThem) {
  const FrameRegister RBP{0x1000, RegisterId::RBP, -48};
  const auto Taken = [](std::optional<FrameRegister> Register, bool Alloca) {
    return Procedure(CPUType::X64, Register)
        .frame(72, 16, kFrame, kFrame, Alloca)
        .local("text")
        .inFrame(16)
        .local("low")
        .from(RegisterId::RSP, 32)
        .places();
  };
  EXPECT_EQ(Taken(RBP, /*Alloca=*/true), "text@-32 low@?");
  EXPECT_EQ(Taken(RBP, /*Alloca=*/false), "text@-32 low@?");
  EXPECT_EQ(Taken(std::nullopt, /*Alloca=*/true), "text@? low@?");
  const FrameRegister R13{0x1000, RegisterId::R13, -96};
  EXPECT_EQ(Taken(R13, /*Alloca=*/true), "text@? low@?");
  EXPECT_EQ(Procedure(CPUType::X64, R13)
                .frame(72, 16, kBase, kFrame)
                .local("text")
                .inFrame(16)
                .places(),
            "text@-80");
}

TEST(PDBProcedureFrame, Arm64NamesTheRegisterInEachRecord) {
  const FrameRegister FP{0x1000, RegisterId::ARM64_FP, -32};
  const auto Records = [&](bool Alloca) {
    return Procedure(CPUType::ARM64, FP)
        .frame(80, 0, kNone, kNone, Alloca)
        .local("low")
        .from(RegisterId::ARM64_SP, 16)
        .local("high")
        .from(RegisterId::ARM64_FP, 24)
        .places();
  };
  EXPECT_EQ(Records(/*Alloca=*/false), "low@-64 high@-8");
  EXPECT_EQ(Records(/*Alloca=*/true), "low@? high@-8");
}

TEST(PDBProcedureFrame, X86CountsFromTheEntryOrFromEBP) {
  // VFRAME is the stack pointer at the entry, whatever the frame takes, and
  // the plain records name it ESP.
  EXPECT_EQ(Procedure(CPUType::Pentium3)
                .frame(20, 8, kStack, kStack)
                .local("count", /*IsParam=*/true)
                .inFrame(4)
                .local("text")
                .inFrame(-12)
                .local("moved")
                .from(RegisterId::ESP, 16)
                .places(),
            "count*@4 text@-12 moved@?");
  EXPECT_EQ(Procedure(CPUType::Pentium3)
                .frame(20, 8, kStack, kStack)
                .plain("count", RegisterId::ESP, 4)
                .plain("text", RegisterId::ESP, -12)
                .places(),
            "count*@4 text@-12");
  EXPECT_EQ(Procedure(CPUType::Pentium3)
                .frame(20, 0, kFrame, kFrame)
                .fromEBP("count", 8)
                .fromEBP("nowhere", 0)
                .fromEBP("text", -8)
                .places(),
            "count*@4 text@-12");
  EXPECT_EQ(Procedure(CPUType::Pentium3)
                .frame(20, 0, kFrame, kFrame)
                .local("text")
                .inFrame(-8)
                .places(),
            "text@-12");
}

TEST(PDBProcedureFrame, X86FramesThatAlignThemselvesKeepTheirParameters) {
  EXPECT_EQ(Procedure(CPUType::Pentium3)
                .frame(64, 4, kStack, kFrame)
                .local("count", /*IsParam=*/true)
                .inFrame(8)
                .local("text")
                .inFrame(-32)
                .plain("other", RegisterId::ESP, 8)
                .places(),
            "count*@4 text@?");
  EXPECT_EQ(Procedure(CPUType::Pentium3)
                .frame(64, 4, kFrame, kBase)
                .local("count", /*IsParam=*/true)
                .inFrame(8)
                .local("text")
                .inFrame(-32)
                .places(),
            "count*@? text@?");
}

TEST(PDBProcedureFrame, WhatNoRuleCoversIsUnknown) {
  // ARM32 leaves the registers it pushes out of its frame.
  EXPECT_EQ(Procedure(CPUType::ARMNT)
                .frame(40, 0, kNone, kNone)
                .local("text")
                .from(RegisterId::ARM_SP, 8)
                .places(),
            "text@?");
  EXPECT_EQ(Procedure(CPUType::Unknown)
                .frame(40, 0, kStack, kStack)
                .local("text")
                .inFrame(8)
                .places(),
            "text@?");
}

TEST(PDBProcedureFrame, RangesOutweighThePlainRecords) {
  // They give a place to variables that live in registers, too.
  EXPECT_EQ(Procedure(CPUType::X64)
                .frame(40, 0, kStack, kStack)
                .plain("held", RegisterId::RSP, 48)
                .local("text")
                .from(RegisterId::RSP, 32)
                .plain("text", RegisterId::RSP, 32)
                .places(),
            "text@-8");
  EXPECT_EQ(Procedure(CPUType::X64)
                .frame(40, 0, kStack, kStack)
                .plain("count", RegisterId::RSP, 48)
                .plain("text", RegisterId::RSP, 32)
                .places(),
            "count*@8 text@-8");
}

TEST(PDBProcedureFrame, PartsAndRepetitionsAreNoVariablesOfTheirOwn) {
  EXPECT_EQ(Procedure(CPUType::X64)
                .frame(40, 0, kStack, kStack)
                .local("pair")
                .from(RegisterId::RSP, 24, /*Member=*/true)
                .local("text")
                .from(RegisterId::RSP, 32)
                .from(RegisterId::RSP, 32)
                .places(),
            "text@-8");
  // A callee's parameter takes room in the frame it is inlined into, and a
  // range that follows the end of its scope is no longer its own.
  EXPECT_EQ(Procedure(CPUType::X64)
                .frame(40, 0, kStack, kStack)
                .inlined()
                .local("from", /*IsParam=*/true)
                .inFrame(32)
                .endInlined()
                .inFrame(24)
                .local("count", /*IsParam=*/true)
                .inFrame(48)
                .places(),
            "from@-8 count*@8");
}

//===----------------------------------------------------------------------===//
// DWARF locations
//===----------------------------------------------------------------------===//

using dwarf_loader_detail::FrameLocation;
using namespace llvm::dwarf;

std::string location(std::initializer_list<uint8_t> Code,
                     bool IsFrameBase = false) {
  const std::vector<uint8_t> Bytes(Code);
  const llvm::DataExtractor Data(llvm::ArrayRef<uint8_t>(Bytes),
                                 /*IsLittleEndian=*/true, /*AddressSize=*/8);
  const FrameLocation Found = dwarf_loader_detail::readFrameLocation(
      llvm::DWARFExpression(Data, /*AddressSize=*/8), IsFrameBase);
  if (Found.Where == FrameLocation::Kind::Unknown)
    return "?";
  if (Found.Where == FrameLocation::Kind::Outside)
    return "outside";
  std::string Base = "base";
  if (Found.From == FrameLocation::Base::FrameAddress)
    Base = "cfa";
  else if (Found.From == FrameLocation::Base::Register)
    Base = "r" + std::to_string(Found.Register);
  return Base + (Found.Offset < 0 ? "" : "+") + std::to_string(Found.Offset);
}

TEST(DWARFFrameLocation, AnAddressCountsFromWhatTheFrameKnows) {
  EXPECT_EQ(location({DW_OP_fbreg, 0x6c}), "base-20");
  EXPECT_EQ(location({DW_OP_breg7, 0x10}), "r7+16");
  EXPECT_EQ(location({DW_OP_bregx, 0x28, 0x70}), "r40-16");
  EXPECT_EQ(location({DW_OP_call_frame_cfa}), "cfa+0");
  EXPECT_EQ(location({DW_OP_call_frame_cfa, DW_OP_consts, 0x58, DW_OP_plus}),
            "cfa-40");
  EXPECT_EQ(location({DW_OP_lit4, DW_OP_fbreg, 0x6c, DW_OP_plus}), "base-16");
  EXPECT_EQ(location({DW_OP_fbreg, 0x6c, DW_OP_plus_uconst, 0x06}), "base-14");
  EXPECT_EQ(location({DW_OP_fbreg, 0x6c, DW_OP_lit4, DW_OP_minus}), "base-24");
  EXPECT_EQ(
      location({DW_OP_nop, DW_OP_const1s, 0xfe, DW_OP_breg6, 0x00, DW_OP_plus}),
      "r6-2");
}

TEST(DWARFFrameLocation, WhatIsNoAddressInTheFrameIsOutside) {
  EXPECT_EQ(location({}), "outside");
  EXPECT_EQ(location({DW_OP_reg5}), "outside");
  EXPECT_EQ(location({DW_OP_regx, 0x28}), "outside");
  EXPECT_EQ(location({DW_OP_breg7, 0x10, DW_OP_stack_value}), "outside");
  EXPECT_EQ(location({DW_OP_fbreg, 0x6c, DW_OP_piece, 0x04, DW_OP_fbreg, 0x70,
                      DW_OP_piece, 0x04}),
            "outside");
  EXPECT_EQ(location({DW_OP_addr, 1, 2, 3, 4, 5, 6, 7, 8}), "outside");
  // A pointer the frame holds leads out of it.
  EXPECT_EQ(location({DW_OP_fbreg, 0x6c, DW_OP_deref}), "outside");
  EXPECT_EQ(location({DW_OP_fbreg, 0x6c, DW_OP_deref, DW_OP_plus_uconst, 0x08}),
            "outside");
  EXPECT_EQ(location({DW_OP_entry_value, 0x01, DW_OP_reg5}), "outside");
}

TEST(DWARFFrameLocation, WhatCannotBeFollowedIsUnknown) {
  // An index of the frame, two addresses added, a sum of too few, a step no
  // one takes here, and one that is cut off.
  EXPECT_EQ(
      location({DW_OP_fbreg, 0x6c, DW_OP_fbreg, 0x70, DW_OP_deref, DW_OP_plus}),
      "?");
  EXPECT_EQ(location({DW_OP_breg7, 0x10, DW_OP_breg6, 0x10, DW_OP_plus}), "?");
  EXPECT_EQ(location({DW_OP_fbreg, 0x6c, DW_OP_plus}), "?");
  EXPECT_EQ(location({DW_OP_fbreg, 0x6c, DW_OP_lit4, DW_OP_and}), "?");
  EXPECT_EQ(location({DW_OP_fbreg}), "?");
}

TEST(DWARFFrameLocation, AFrameBaseNamesARegisterForWhatItHolds) {
  EXPECT_EQ(location({DW_OP_reg6}, /*IsFrameBase=*/true), "r6+0");
  EXPECT_EQ(location({DW_OP_regx, 0x28}, /*IsFrameBase=*/true), "r40+0");
  EXPECT_EQ(location({DW_OP_call_frame_cfa}, /*IsFrameBase=*/true), "cfa+0");
  EXPECT_EQ(location({DW_OP_breg4, 0x10}, /*IsFrameBase=*/true), "r4+16");
}

//===----------------------------------------------------------------------===//
// Registers by call frame descriptions
//===----------------------------------------------------------------------===//

constexpr va_t kEntry = 0x1000;

std::string shown(const FrameRegisters &Registers) {
  const auto Number = [](std::optional<int64_t> Value) {
    return Value ? std::to_string(*Value) : std::string("?");
  };
  std::string Text = "cfa " + Number(Registers.FrameAddress);
  for (const auto &Held : {Registers.StackPointer, Registers.FramePointer})
    if (Held)
      Text += " r" + std::to_string(Held->Register) + " " +
              Number(Held->Displacement);
  return Text;
}

BinaryImage image(Arch TheArch, llvm::ArrayRef<uint32_t> Code = {}) {
  BinaryImage Image;
  Image.Arch = TheArch;
  Image.Format = BinaryFormat::ELF;
  if (Code.empty())
    return Image;
  Segment Text;
  Text.Name = ".text";
  Text.VA = kEntry;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  for (uint32_t Word : Code)
    for (unsigned Shift : {0, 8, 16, 24})
      Text.Data.push_back(uint8_t(Word >> Shift));
  Text.Size = Text.FileSz = Text.Data.size();
  Image.Segments.push_back(std::move(Text));
  return Image;
}

std::string registers(Arch TheArch, uint64_t CodeBytes,
                      std::vector<FrameAddressRule> Rules,
                      llvm::ArrayRef<uint32_t> Code = {}) {
  return shown(frameRegisters(image(TheArch, Code), kEntry, CodeBytes, Rules));
}

TEST(FrameRegisters, TheStackPointerStandsWhereTheBodyRuns) {
  // push rbp; push rbx; sub rsp, 40, and back at two ends.
  const std::vector<FrameAddressRule> Rules = {
      {7, 8, 0},   {7, 16, 1}, {7, 24, 2},  {7, 64, 6},  {7, 24, 40},
      {7, 16, 41}, {7, 8, 42}, {7, 64, 43}, {7, 24, 80}, {7, 8, 82}};
  EXPECT_EQ(registers(Arch::X64, 83, Rules), "cfa 8 r7 -56");
  // A leaf that takes no frame.
  EXPECT_EQ(registers(Arch::X64, 83, {{7, 8, 0}}), "cfa 8 r7 0");
  EXPECT_EQ(registers(Arch::AArch64, 83, {{31, 0, 0}}), "cfa 0 r31 0");
}

TEST(FrameRegisters, PushedArgumentsAreNoFrame) {
  // sub esp, 28, and 16 more while a call's arguments are pushed.
  const std::vector<FrameAddressRule> Rules = {
      {4, 4, 0}, {4, 32, 3}, {4, 36, 20}, {4, 48, 26}, {4, 32, 34}, {4, 4, 70}};
  EXPECT_EQ(registers(Arch::X86, 71, Rules), "cfa 4 r4 ?");
}

TEST(FrameRegisters, AnotherRegisterTheRulesCountFromIsTheFramePointer) {
  EXPECT_EQ(
      registers(Arch::X64, 60, {{7, 8, 0}, {7, 16, 1}, {6, 16, 4}, {7, 8, 59}}),
      "cfa 8 r7 ? r6 -8");
  EXPECT_EQ(registers(Arch::ARM, 60, {{13, 0, 0}, {13, 8, 4}, {11, 8, 8}}),
            "cfa 0 r13 ? r11 -8");
  // It holds one place only, and an expression holds none.
  EXPECT_EQ(registers(Arch::X64, 60, {{7, 8, 0}, {6, 16, 4}, {6, 24, 9}}),
            "cfa 8 r7 ?");
  EXPECT_EQ(registers(Arch::X64, 60, {{7, 8, 0}, {6, 16, 4}, {10, 0, 9}}),
            "cfa 8 r7 ?");
  EXPECT_EQ(registers(Arch::X64, 60, {{7, 8, 0}, {std::nullopt, 0, 4}}),
            "cfa 8 r7 ?");
  EXPECT_EQ(registers(Arch::X64, 60, {{std::nullopt, 0, 0}}), "cfa ?");
  EXPECT_EQ(registers(Arch::X64, 60, {}), "cfa ?");
}

TEST(FrameRegisters, AArch64InstructionsTellTheStackPointerBelowIt) {
  const std::vector<FrameAddressRule> Rules = {
      {31, 0, 0}, {31, 48, 4}, {29, 48, 8}};
  static constexpr uint32_t Return = 0xd65f03c0;
  const auto Behind = [&](uint32_t Word, uint32_t Next = Return,
                          uint32_t Second = 0x910003fd) {
    // stp x29, x30, [sp, #-48]!; mov x29, sp
    return registers(Arch::AArch64, 64, Rules,
                     {0xa9bd7bfd, Second, Word, Next});
  };
  const auto Below = [](int64_t Bytes) {
    return "cfa 0 r31 " + std::to_string(-48 - Bytes) + " r29 -48";
  };
  EXPECT_EQ(Behind(0xd10083ff), Below(32));   // sub sp, sp, #32
  EXPECT_EQ(Behind(0xd14007ff), Below(4096)); // sub sp, sp, #1, lsl #12
  EXPECT_EQ(Behind(0x6dbe27e8), Below(32));   // stp d8, d9, [sp, #-32]!
  EXPECT_EQ(Behind(0xadbe27e8), Below(64));   // stp q8, q9, [sp, #-64]!
  EXPECT_EQ(Behind(0x29be53f3), Below(16));   // stp w19, w20, [sp, #-16]!
  EXPECT_EQ(Behind(0xf81f0ff3), Below(16));   // str x19, [sp, #-16]!
  EXPECT_EQ(Behind(0x3c9e0fe8), Below(32));   // str q8, [sp, #-32]!
  // They leave it alone.
  for (uint32_t Word : {0xf90007f3u,  // str x19, [sp, #8]
                        0xa90153f3u,  // stp x19, x20, [sp, #16]
                        0xf10043ffu,  // cmp sp, #16
                        0x910043fdu,  // add x29, sp, #16
                        0xf8410c20u,  // ldr x0, [x1, #16]!
                        0xf27c0d3fu}) // tst x9, #0xf0
    EXPECT_EQ(Behind(Word), Below(0)) << std::hex << Word;
  // They set it to what they do not state.
  for (uint32_t Word : {0xcb2963ffu,  // sub sp, sp, x9
                        0x9100013fu,  // mov sp, x9
                        0x927ced3fu,  // and sp, x9, #-16
                        0xd18103ffu,  // subg sp, sp, #16, #0
                        0xd93fffffu,  // stg sp, [sp, #-16]!
                        0x043f57ffu,  // addvl sp, sp, #-1
                        0x047f57ffu,  // addpl sp, sp, #-1
                        0x4c9f73e8u}) // st1 { v8.16b }, [sp], #16
    EXPECT_EQ(Behind(Word), "cfa 0 r31 ? r29 -48") << std::hex << Word;
  // The prologue goes on until something branches or gives room back.
  constexpr uint32_t Takes = 0xd10083ff; // sub sp, sp, #32
  EXPECT_EQ(Behind(0xd503201f, Takes), "cfa 0 r31 ? r29 -48")
      << "and none of what the image does not hold";
  EXPECT_EQ(Behind(Takes, 0xf84107f3), Below(32)); // ldr x19, [sp], #16
  for (uint32_t Word : {0x14000004u,               // b
                        0x94000004u,               // bl
                        0x54000080u,               // b.eq
                        0xb4000080u,               // cbz x0
                        0x35000080u,               // cbnz w0
                        0x36000080u,               // tbz w0, #0
                        0xb7000080u,               // tbnz x0, #32
                        0xd63f0100u,               // blr x8
                        0xd61f0100u,               // br x8
                        0xd4200020u})              // brk #1
    EXPECT_EQ(Behind(Word, Takes), Below(0)) << std::hex << Word;
  // Until the frame pointer is set all of it counts, and a stack pointer
  // above the frame pointer was read wrong.
  EXPECT_EQ(Behind(Return, Return, Takes), Below(32));
  EXPECT_EQ(Behind(Return, Return, 0xf84107f3), "cfa 0 r31 ? r29 -48");
}

/// An image whose only function has \p Entry's and \p Function's rules.
BinaryImage described(Arch TheArch, BinaryFormat Format,
                      std::vector<CFIInstruction> Entry,
                      std::vector<CFIInstruction> Function) {
  BinaryImage Image = image(TheArch);
  Image.Format = Format;
  DwarfCIE Other;
  Other.SectionOffset = 0;
  DwarfCIE CIE;
  CIE.SectionOffset = 24;
  CIE.InitialInstructions = std::move(Entry);
  Image.ExceptionMetadata.CIEs = {Other, CIE};
  ExceptionFunction Described;
  Described.CodeRange = {kEntry, kEntry + 64};
  Described.Kind = RuntimeFunctionKind::Primary;
  DwarfFDE FDE;
  FDE.CIESectionOffset = 24;
  FDE.InitialLocation = kEntry;
  FDE.AddressRange = 64;
  FDE.Instructions = std::move(Function);
  Described.Dwarf = FDE;
  Image.ExceptionMetadata.Functions = {Described};
  return Image;
}

CFIInstruction rule(CFIOpKind Kind, uint64_t Offset = 0, uint64_t Register = 0,
                    int64_t Bytes = 0) {
  CFIInstruction Step;
  Step.Kind = Kind;
  Step.CodeOffset = Offset;
  Step.Register = Register;
  Step.Offset = Bytes;
  return Step;
}

std::string described(BinaryImage Image) {
  Image.ExceptionMetadata.rebuildIndex();
  return shown(FrameRegisterReader(Image).at(kEntry));
}

TEST(FrameRegisterReader, FollowsTheCallFrameInstructions) {
  using enum CFIOpKind;
  const std::vector<CFIInstruction> Entry = {rule(DefCFA, 0, 7, 8),
                                             rule(Offset, 0, 16, -8)};
  EXPECT_EQ(described(described(
                Arch::X64, BinaryFormat::ELF, Entry,
                {rule(DefCFAOffset, 1, 0, 16), rule(Offset, 1, 6, -16),
                 rule(DefCFARegister, 4, 6), rule(RememberState, 20),
                 rule(DefCFA, 21, 7, 8), rule(RestoreState, 22)})),
            "cfa 8 r7 ? r6 -8");
  EXPECT_EQ(described(described(
                Arch::X64, BinaryFormat::ELF, Entry,
                {rule(DefCFAOffset, 4, 0, 64), rule(RememberState, 20),
                 rule(DefCFAOffset, 20, 0, 8), rule(RestoreState, 21)})),
            "cfa 8 r7 -56");
  EXPECT_EQ(described(described(Arch::X64, BinaryFormat::ELF, Entry,
                                {rule(DefCFAExpression, 4)})),
            "cfa 8 r7 ?");
  // One step that is not understood leaves none of it.
  for (const auto &Step : {rule(Opaque, 4), rule(RestoreState, 4)})
    EXPECT_EQ(described(described(Arch::X64, BinaryFormat::ELF, Entry, {Step})),
              "cfa ?");
}

TEST(FrameRegisterReader, AppleSwapsTwoRegistersOf32BitX86InItsUnwindTables) {
  using enum CFIOpKind;
  const std::vector<CFIInstruction> Pushed = {rule(DefCFAOffset, 1, 0, 8)};
  auto Steps = Pushed;
  Steps.push_back(rule(DefCFARegister, 3, 4));
  EXPECT_EQ(described(described(Arch::X86, BinaryFormat::MachO,
                                {rule(DefCFA, 0, 5, 4)}, Steps)),
            "cfa 4 r4 ? r5 -4");
  Steps.back() = rule(DefCFARegister, 3, 5);
  EXPECT_EQ(described(described(Arch::X86, BinaryFormat::ELF,
                                {rule(DefCFA, 0, 4, 4)}, Steps)),
            "cfa 4 r4 ? r5 -4");
}

TEST(FrameRegisterReader, AnswersForFunctionsTheImageDescribes) {
  using enum CFIOpKind;
  BinaryImage Image =
      described(Arch::X64, BinaryFormat::ELF, {rule(DefCFA, 0, 7, 8)}, {});
  EXPECT_EQ(described(Image), "cfa 8 r7 0");
  Image.ExceptionMetadata.rebuildIndex();
  EXPECT_EQ(shown(FrameRegisterReader(Image).at(kEntry + 16)), "cfa ?");
  auto &Function = Image.ExceptionMetadata.Functions.front();
  Function.Kind = RuntimeFunctionKind::Chained;
  EXPECT_EQ(described(Image), "cfa ?");
  Function.Kind = RuntimeFunctionKind::Primary;
  Function.Dwarf->ParseStatus = ExceptionParseStatus::Malformed;
  EXPECT_EQ(described(Image), "cfa ?");
  Function.Dwarf->ParseStatus = ExceptionParseStatus::Complete;
  Function.Dwarf->CIESectionOffset = 8;
  EXPECT_EQ(described(Image), "cfa ?");
}

TEST(FrameRegisterReader, CompactEntriesTellOneOfTheTwo) {
  const auto Compact = [](Arch TheArch, CompactUnwindKind Kind,
                          uint32_t StackSize, uint32_t Adjustment = 0) {
    BinaryImage Image = described(TheArch, BinaryFormat::MachO, {}, {});
    auto &Function = Image.ExceptionMetadata.Functions.front();
    Function.Dwarf.reset();
    CompactUnwindEntry Entry;
    Entry.Kind = Kind;
    Entry.StackSize = StackSize;
    Entry.HasStackSize = StackSize != 0;
    Entry.StackAdjustment = Adjustment;
    Entry.HasStackAdjustment = TheArch == Arch::ARM;
    Function.Compact = Entry;
    return described(Image);
  };
  using enum CompactUnwindKind;
  EXPECT_EQ(Compact(Arch::X64, FramePointer, 0), "cfa 8 r7 ? r6 -8");
  EXPECT_EQ(Compact(Arch::X86, FramePointer, 0), "cfa 4 r4 ? r5 -4");
  EXPECT_EQ(Compact(Arch::AArch64, FramePointer, 0), "cfa 0 r31 ? r29 -16");
  EXPECT_EQ(Compact(Arch::ARM, FramePointer, 0, 8), "cfa 0 r13 ? r7 -16");
  // The size of an x86 frame counts the return address.
  EXPECT_EQ(Compact(Arch::X64, FramelessImmediate, 40), "cfa 8 r7 -32");
  EXPECT_EQ(Compact(Arch::X86, FramelessIndirect, 2052), "cfa 4 r4 -2048");
  EXPECT_EQ(Compact(Arch::AArch64, FramelessImmediate, 48), "cfa 0 r31 -48");
  EXPECT_EQ(Compact(Arch::X64, FramelessIndirect, 0), "cfa 8 r7 ?");
}

} // namespace
