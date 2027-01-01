//===- NECodeTests.cpp - Listing the code of NE modules -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The 16-bit listing of an NE module's code segments: the roots it decodes
/// from and their tiers, the transfers it follows, where it stops, how it
/// lists code that enters an instruction past its first byte, and the
/// relocation rule it checks the listing with.
//===----------------------------------------------------------------------===//

#include "NECodeFixture.h"
#include "gtest/gtest.h"

#include "neverd/loader/NE/NECode.h"
#include "neverd/loader/NE/NEModule.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <vector>

using namespace neverd;
using namespace neverd::ne;
using namespace neverd::ne::fixture;

namespace {

struct Listed {
  Module M;
  CodeListing Code;
};

/// The listing of \p P, which must read and list.
Listed
listing(const Program &P, Bytes &File,
        uint32_t MaxInstructions = limits::loader::kMaxNECodeInstructions) {
  File = build(P);
  auto M = parseModule(File);
  EXPECT_TRUE(static_cast<bool>(M)) << llvm::toString(M.takeError());
  auto Code = listCode(*M, File, MaxInstructions);
  EXPECT_TRUE(static_cast<bool>(Code)) << llvm::toString(Code.takeError());
  return {std::move(*M), std::move(*Code)};
}

/// The listed instructions of segment 1, as "offset:mnemonic".
std::vector<std::string> starts(const CodeListing &Code) {
  std::vector<std::string> Out;
  for (const CodeInstruction &I : Code.Segments[0].Instructions)
    Out.push_back(llvm::utohexstr(I.Offset) + ":" + I.Mnemonic);
  return Out;
}

const CodeInstruction *at(const CodeListing &Code, uint16_t Offset) {
  for (const CodeInstruction &I : Code.Segments[0].Instructions)
    if (I.Offset == Offset)
      return &I;
  return nullptr;
}

std::vector<std::string> failures(const CodeListing &Code) {
  std::vector<std::string> Out;
  for (const DecodeFailure &F : Code.Segments[0].DecodeFailures)
    Out.push_back(llvm::utohexstr(F.Offset) + ": " + F.Why +
                  (F.Candidate ? " (candidate)" : ""));
  return Out;
}

TEST(NECode, FollowsTransfersAndNamesWhatFarCallsGoTo) {
  Program P;
  P.Code = {
      0x55,                         // 0: push bp
      0x89, 0xE5,                   // 1: mov bp, sp
      0xE8, 0x0A, 0x00,             // 3: call 0x10
      0x9A, 0xFF, 0xFF, 0x00, 0x00, // 6: call far KERNEL.@91
      0x74, 0x03,                   // B: je 0x10
      0x5D,                         // D: pop bp
      0xCB,                         // E: retf
      0xCC,                         // F: never reached
      0xB8, 0x01, 0x00,             // 10: mov ax, 1
      0xC3,                         // 13: ret
  };
  P.Relocations = {importCall(0x0007, 91)};
  Bytes File;
  const Listed L = listing(P, File);
  EXPECT_EQ(starts(L.Code), (std::vector<std::string>{
                                "0:push", "1:mov", "3:call", "6:lcall", "B:je",
                                "D:pop", "E:retf", "10:mov", "13:ret"}));
  const CodeInstruction *Far = at(L.Code, 6);
  ASSERT_TRUE(Far);
  EXPECT_EQ(Far->Length, 5);
  ASSERT_EQ(Far->Fixups.size(), 1u);
  EXPECT_EQ(L.M.Segments[0].Relocations[Far->Fixups[0]].Ordinal, 91);
  EXPECT_TRUE(failures(L.Code).empty());
  EXPECT_TRUE(L.Code.Segments[0].Problems.empty());
  EXPECT_EQ(L.Code.Segments[0].LocationsListed, 1u);
  EXPECT_EQ(L.Code.Segments[0].LocationsUnreached, 0u);
  // The data segment is not listed.
  EXPECT_EQ(L.Code.Segments[1].Skipped, "a data segment");
  ASSERT_FALSE(L.Code.Roots.empty());
  EXPECT_EQ(L.Code.Roots[0].Kind, RootKind::EntryPoint);
}

TEST(NECode, OnlyExportedEntriesAreProvenRoots) {
  // A linker makes an entry for every far reference into a movable
  // segment, to data as well: an entry the module does not export is a
  // candidate, and the text it names is listed only as such.
  Program P;
  P.Code = {0xCB, 0xCC, 0xCC, 0xCC}; // 0: retf
  for (const char C : llvm::StringRef("Jan\0Feb\0", 8))
    P.Code.push_back(static_cast<uint8_t>(C));           // 4: text
  P.Code.insert(P.Code.end(), {0xB8, 0x02, 0x00, 0xCB}); // C: exported
  P.Entries = {{/*Offset=*/4, /*Exported=*/false}, {0x0C, true}};
  Bytes File;
  const Listed L = listing(P, File);
  const CodeInstruction *Text = at(L.Code, 4);
  ASSERT_TRUE(Text);
  EXPECT_TRUE(Text->Candidate);
  const CodeInstruction *Exported = at(L.Code, 0x0C);
  ASSERT_TRUE(Exported);
  EXPECT_FALSE(Exported->Candidate);
  bool SawCandidate = false;
  for (const CodeRoot &R : L.Code.Roots)
    SawCandidate |= R.Offset == 4 && R.Kind == RootKind::Candidate;
  EXPECT_TRUE(SawCandidate);
}

TEST(NECode, CodeMayEnterAnInstructionThatEndsWithIt) {
  // A jump into the immediate of `test ax, imm16` runs `mov di, cx`, in
  // step with the test, which falls through to the same byte.
  Program P;
  P.Code = {
      0x85, 0xC0,       // 0: test ax, ax
      0x74, 0x03,       // 2: je 0x7
      0xB0, 0x01,       // 4: mov al, 1
      0xA9, 0x8B, 0xF9, // 6: test ax, 0xf98b; 7: mov di, cx
      0xCB,             // 9: retf
  };
  Bytes File;
  const Listed L = listing(P, File);
  EXPECT_EQ(starts(L.Code),
            (std::vector<std::string>{"0:test", "2:je", "4:mov", "6:test",
                                      "7:mov", "9:retf"}));
  const CodeInstruction *Inner = at(L.Code, 7);
  ASSERT_TRUE(Inner);
  EXPECT_EQ(Inner->Inside, std::optional<uint16_t>(6));
  EXPECT_FALSE(at(L.Code, 6)->Inside);
  EXPECT_TRUE(failures(L.Code).empty());
}

TEST(NECode, CodeOutOfStepWithAListedInstructionIsAConflict) {
  // A jump into the middle of `mov ax, imm16`, to bytes that run past it.
  Program P;
  P.Code = {
      0x74, 0x01,       // 0: je 0x3
      0xB8, 0x05, 0xCB, // 2: mov ax, 0xcb05; 3: add ax, 0xcbcb
      0xCB,             // 5: retf
  };
  Bytes File;
  const Listed L = listing(P, File);
  EXPECT_EQ(starts(L.Code),
            (std::vector<std::string>{"0:je", "2:mov", "5:retf"}));
  EXPECT_EQ(failures(L.Code),
            (std::vector<std::string>{
                "3: falls inside the instruction at 0x2, and does not end "
                "with it"}));
}

TEST(NECode, WhereACallReturnsIsDecodedLastAndMayConflict) {
  // The import never returns; the byte after it is padding, which decodes
  // across the function a jump names.  That jump is found only after the
  // return point is queued, yet decoding every return point last lists the
  // function whole, and states the conflict at the padding.
  Program P;
  P.Code = {
      0x9A, 0xFF, 0xFF, 0x00, 0x00, // 0: call far KERNEL.@5
      0x00,                         // 5: padding: add [bx+di+0x56], dl
      0x51,                         // 6: push cx
      0x56,                         // 7: push si
      0x5E,                         // 8: pop si
      0x59,                         // 9: pop cx
      0xC3,                         // A: ret
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xE8, 0x03, 0x00, // 10: call 0x16
      0xC3,                                           // 13: ret
      0xCC, 0xCC, 0xEB, 0xEE,                         // 16: jmp 0x6
  };
  P.Relocations = {importCall(0x0001, 5)};
  P.Entries = {{0x10, true}};
  Bytes File;
  const Listed L = listing(P, File);
  EXPECT_EQ(starts(L.Code), (std::vector<std::string>{
                                "0:lcall", "6:push", "7:push", "8:pop", "9:pop",
                                "A:ret", "10:call", "13:ret", "16:jmp"}));
  EXPECT_EQ(failures(L.Code),
            (std::vector<std::string>{
                "5: where the call at 0x0 returns: overlaps the instruction "
                "listed at 0x6"}));
}

TEST(NECode, AReturnPointHoldsOtherCodeOnlyBehindPrefixes) {
  // In step is not enough where a call returns: `00 cb` there is padding
  // before the retf a jump names, while `36 0e` is a prefix on the push a
  // jump names.
  Program Padding;
  Padding.Code = {
      0x74, 0x06,                   // 0: je 0x8
      0x9A, 0xFF, 0xFF, 0x00, 0x00, // 2: call far KERNEL.@5
      0x00,                         // 7: padding: add bl, cl
      0xCB,                         // 8: retf
  };
  Padding.Relocations = {importCall(0x0003, 5)};
  Bytes File;
  const Listed L = listing(Padding, File);
  EXPECT_EQ(starts(L.Code),
            (std::vector<std::string>{"0:je", "2:lcall", "8:retf"}));
  EXPECT_EQ(failures(L.Code),
            (std::vector<std::string>{
                "7: where the call at 0x2 returns: overlaps the instruction "
                "listed at 0x8"}));

  Program Prefix = Padding;
  Prefix.Code = {
      0x74, 0x06,                   // 0: je 0x8
      0x9A, 0xFF, 0xFF, 0x00, 0x00, // 2: call far KERNEL.@91
      0x36, 0x0E,                   // 7: ss: push cs; 8: push cs
      0xCB,                         // 9: retf
  };
  Prefix.Relocations = {importCall(0x0003, 91)};
  const Listed K = listing(Prefix, File);
  EXPECT_EQ(starts(K.Code),
            (std::vector<std::string>{"0:je", "2:lcall", "7:push", "8:push",
                                      "9:retf"}));
  EXPECT_EQ(at(K.Code, 8)->Inside, std::optional<uint16_t>(7));
  EXPECT_TRUE(failures(K.Code).empty());
}

TEST(NECode, AReturnPointListedFirstIsDroppedForCodeInsideIt) {
  // Where the first call returns is decoded before the jump into it is
  // found; the listing comes out as if the jump had come first, and lists
  // nothing only that return point reached, such as the ret after it.
  Program P;
  P.Code = {
      0x9A, 0xFF, 0xFF, 0x00, 0x00, // 0: call far KERNEL.@5
      0x00,                         // 5: padding: add bl, cl
      0xCB,                         // 6: retf
      0xC3,                         // 7: ret, reached only from 5
      0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
      0xCC, 0xCC, 0xE8, 0x03, 0x00, // 10: call 0x16
      0xEB, 0xF1,                   // 13: jmp 0x6
      0xCC,                         // 15
      0xC3,                         // 16: ret
  };
  P.Relocations = {importCall(0x0001, 5)};
  P.Entries = {{0x10, true}};
  Bytes File;
  const Listed L = listing(P, File);
  EXPECT_EQ(starts(L.Code),
            (std::vector<std::string>{"0:lcall", "6:retf", "10:call", "13:jmp",
                                      "16:ret"}));
  EXPECT_FALSE(at(L.Code, 6)->Inside);
  EXPECT_EQ(failures(L.Code),
            (std::vector<std::string>{
                "5: where the call at 0x0 returns: overlaps an instruction "
                "listed inside it"}));
}

TEST(NECode, ACandidateNeverHoldsNorRefutesProvenCode) {
  // The unexported entry names the padding before a proven retf; `00 cb`
  // would hold it.
  Program P;
  P.Code = {
      0x74, 0x02, // 0: je 0x4
      0xCB,       // 2: retf
      0x00,       // 3: what the entry names
      0xCB,       // 4: retf
  };
  P.Entries = {{3, false}};
  Bytes File;
  const Listed L = listing(P, File);
  EXPECT_EQ(starts(L.Code),
            (std::vector<std::string>{"0:je", "2:retf", "4:retf"}));
  EXPECT_FALSE(at(L.Code, 4)->Inside);
  EXPECT_EQ(failures(L.Code),
            (std::vector<std::string>{
                "3: overlaps the instruction listed at 0x4 (candidate)"}));

  // Nor does a candidate inside a proven return point refute it.
  Program Inside;
  Inside.Code = {
      0x9A, 0xFF, 0xFF, 0x00, 0x00, // 0: call far KERNEL.@91
      0x05, 0xB0, 0x01,             // 5: add ax, 0x1b0; 6: mov al, 1
      0xCB,                         // 8: retf
  };
  Inside.Relocations = {importCall(0x0001, 91)};
  Inside.Entries = {{6, false}};
  const Listed K = listing(Inside, File);
  EXPECT_EQ(starts(K.Code),
            (std::vector<std::string>{"0:lcall", "5:add", "6:mov", "8:retf"}));
  EXPECT_FALSE(at(K.Code, 5)->Candidate);
  EXPECT_TRUE(at(K.Code, 6)->Candidate);
  EXPECT_EQ(at(K.Code, 6)->Inside, std::optional<uint16_t>(5));
  EXPECT_TRUE(failures(K.Code).empty());
}

TEST(NECode, TrapsEndAFlowAndNearTargetsFollowTheOperandSize) {
  Program Trap;
  Trap.Code = {0x0F, 0x0B, 0xFF, 0xFF}; // ud2, then bytes that do not decode
  Bytes File;
  const Listed T = listing(Trap, File);
  EXPECT_EQ(starts(T.Code), (std::vector<std::string>{"0:ud2"}));
  EXPECT_TRUE(failures(T.Code).empty());

  // A 16-bit jump wraps within the segment's 64 KiB; a 32-bit one does not.
  Program Jumps;
  Jumps.Code = {
      0x74, 0x03,                         // 0: je 0x5
      0xE9, 0xFA, 0xFF,                   // 2: jmp 0xffff (wraps)
      0x66, 0xE9, 0x00, 0x00, 0x01, 0x00, // 5: jmp 0x1000b
  };
  const Listed J = listing(Jumps, File);
  EXPECT_EQ(starts(J.Code),
            (std::vector<std::string>{"0:je", "2:jmp", "5:jmp"}));
  // The operand names the wrapped target the listing follows.
  EXPECT_EQ(at(J.Code, 2)->Operands, "0xffff");
  EXPECT_EQ(at(J.Code, 0)->NearTarget, 5);
  EXPECT_EQ(at(J.Code, 2)->NearTarget, 0xFFFF);
  EXPECT_FALSE(at(J.Code, 5)->NearTarget);
  EXPECT_EQ(failures(J.Code),
            (std::vector<std::string>{
                "5: goes to 0x1000B, past the segment's 64 KiB",
                "FFFF: runs past the segment's 11 bytes in the file"}));
}

TEST(NECode, AccumulatorExtensionsFollowTheOperandSize) {
  Program P;
  P.Code = {0x98, 0x99, 0x66, 0x98, 0x66, 0x99, 0x67, 0x98, 0xC3};
  Bytes File;
  const Listed L = listing(P, File);
  EXPECT_EQ(starts(L.Code),
            (std::vector<std::string>{"0:cbw", "1:cwd", "2:cwde", "4:cdq",
                                      "6:cbw", "8:ret"}));
}

TEST(NECode, CountedBranchesFollowBothSuccessors) {
  for (uint8_t Op : {0xE0, 0xE1, 0xE2, 0xE3}) {
    SCOPED_TRACE(Op);
    Program P;
    P.Code = {Op, 0x02, 0xC3, 0x90, 0xC3};
    Bytes File;
    const Listed L = listing(P, File);
    ASSERT_NE(at(L.Code, 0), nullptr);
    EXPECT_EQ(at(L.Code, 0)->NearTarget, 4);
    EXPECT_NE(at(L.Code, 2), nullptr);
    EXPECT_EQ(at(L.Code, 3), nullptr);
    EXPECT_NE(at(L.Code, 4), nullptr);
  }
}

TEST(NECode, RelocationsCheckTheListing) {
  // An operand's relocation lies inside its instruction after the first
  // byte; a system fixup marks an x87 instruction's WAIT.  Here a
  // relocation lands on an opcode, and a system fixup on a mov.
  Program P;
  P.Code = {
      0xB8, 0x00, 0x00,             // 0: mov ax, 0 (offset of 1:0 at 1)
      0x9B, 0xD9, 0x06, 0x00, 0x00, // 3: wait; 4: fld dword ptr [0]
      0xB8, 0x00, 0x00,             // 8: mov ax, 0
      0xCB,                         // B: retf
  };
  P.Relocations = {
      {/*Source=*/5, /*Flags=*/0x04, 0x0001, 1, 0}, // holds
      {5, 0x07, 0x0003, 5, 0},                      // system fixup at WAIT
      {5, 0x04, 0x0008, 1, 0},                      // on the mov's opcode
      {5, 0x07, 0x0009, 5, 0},                      // system fixup inside
  };
  Bytes File;
  const Listed L = listing(P, File);
  EXPECT_EQ(L.Code.Segments[0].LocationsListed, 4u);
  EXPECT_EQ(L.Code.Segments[0].Problems,
            (std::vector<std::string>{
                "the relocation at 0x8 lies across the 3-byte instruction "
                "at 0x8",
                "the system fixup at 0x9 lies across the 3-byte instruction "
                "at 0x8"}));
  EXPECT_EQ(at(L.Code, 3)->Fixups.size(), 1u);
  EXPECT_EQ(at(L.Code, 0)->Fixups.size(), 1u);
}

TEST(NECode, ARelocationStartingOutsideCodeCanStillOverwriteIt) {
  for (bool Candidate : {false, true}) {
    Program P;
    // The first two bytes decode as a one-byte instruction and a return
    // only when a private entry points at them. A four-byte relocation
    // from byte zero writes the opcode and part of the immediate at two.
    P.Code = {0x40, 0xC3, 0xB8, 0x12, 0x34, 0xC3};
    P.Start = 2;
    if (Candidate)
      P.Entries.push_back({0, false});
    P.Relocations = {{3, 4, 0, 1, 0}};
    Bytes File;
    const auto Overlap = listing(P, File);
    const auto &Code = Overlap.Code.Segments.front();
    EXPECT_EQ(Code.LocationsListed, 1u);
    EXPECT_EQ(Code.LocationsUnreached, 0u);
    EXPECT_EQ(Code.LocationsCandidate, 0u);
    ASSERT_EQ(Code.Problems.size(), 1u);
    EXPECT_NE(Code.Problems.front().find("at 0x2"), std::string::npos);

    // The same write ending immediately before code leaves it intact.
    P.Relocations.front().Source = 5;
    const auto Adjacent = listing(P, File);
    EXPECT_TRUE(Adjacent.Code.Segments.front().Problems.empty());
    EXPECT_EQ(Adjacent.Code.Segments.front().LocationsListed, 0u);
  }
}

TEST(NECode, IteratedSegmentsAreNotListed) {
  Program P;
  P.Code = {0xCB};
  P.CodeFlags = segment_flags::Iterated;
  Bytes File;
  const Listed L = listing(P, File);
  EXPECT_EQ(L.Code.Segments[0].Skipped,
            "iterated bytes, which are not the segment's own");
  EXPECT_TRUE(L.Code.Segments[0].Instructions.empty());
}

TEST(NECode, TheLimitBoundsTheInstructionsAModuleTakes) {
  Program P;
  P.Code = {0x90, 0x90, 0x90, 0xCB};
  Bytes File = build(P);
  auto M = parseModule(File);
  ASSERT_TRUE(static_cast<bool>(M)) << llvm::toString(M.takeError());
  auto Within = listCode(*M, File, /*MaxInstructions=*/4);
  ASSERT_TRUE(static_cast<bool>(Within)) << llvm::toString(Within.takeError());
  auto Past = listCode(*M, File, /*MaxInstructions=*/3);
  ASSERT_FALSE(static_cast<bool>(Past));
  EXPECT_EQ(llvm::toString(Past.takeError()),
            "NE code: the module's code takes more than 3 instructions");
}

} // namespace
