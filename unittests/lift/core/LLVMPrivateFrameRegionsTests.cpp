//===- LLVMPrivateFrameRegionsTests.cpp - Frame storage by object --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Which allocations take the place of a lifted function's whole frame, and
/// that the C they print does what the frame's code did.
///
//===----------------------------------------------------------------------===//

#include "SourceCallExecution.h"
#include "gtest/gtest.h"

#include "neverd/analysis/LLVMPrivateFrameRegions.h"
#include "neverd/backend/LLVMValueProvenance.h"
#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/PassManager.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <initializer_list>
#include <map>
#include <memory>
#include <string>
#include <utility>

namespace {

using namespace neverd;

/// The address of the byte \p Disp from the entry stack pointer, as \p Name.
std::string at(const std::string &Name, int64_t Disp) {
  return "  %" + Name + ".n = add i64 %rsp_init, " + std::to_string(Disp) +
         "\n  %" + Name + " = inttoptr i64 %" + Name + ".n to ptr\n";
}

/// One function, f, whose frame begins 56 bytes below the entry stack pointer
/// and goes on 16 above it.
struct Lifted {
  llvm::LLVMContext Context;
  std::unique_ptr<llvm::Module> Module;
  llvm::Function *F = nullptr;
  DebugContext *Debug = nullptr;
  /// The C of the records the debug information names, by name.
  std::map<std::string, std::string> Records;
  /// Those that are enumerations, with their enumerators.
  std::map<std::string, std::string> Enumerations;
  /// Whether the unit defines them at all.
  bool DefinesRecords = true;
  /// What an analyst calls the objects of the frame.
  std::map<int64_t, CEmitterOptions::FrameVariable> Edits;
  const BinaryImage *Image = nullptr;
  Arch TheArch = Arch::X64;

  Lifted(const std::string &Signature, const std::string &Body,
         const std::string &Declarations = "") {
    llvm::SMDiagnostic Error;
    Module = llvm::parseAssemblyString(
        "target datalayout = \"e-m:e-p:64:64-i64:64-i128:128-n8:16:32:64-S128\""
        "\n" +
            Declarations + "\ndefine " + Signature + R"( {
frame_setup:
  %frame = alloca [72 x i8], align 16
  %frame_end = getelementptr inbounds i8, ptr %frame, i64 56
  %rsp_init = ptrtoint ptr %frame_end to i64
)" + Body + "}\n",
        Error, Context);
    EXPECT_TRUE(Module) << Error.getLineNo() << ": " << Error.getMessage().str()
                        << '\n'
                        << Body;
    if (Module)
      F = Module->getFunction("f");
  }

  std::string text() const {
    std::string Text;
    llvm::raw_string_ostream(Text) << *F;
    return Text;
  }

  /// Splits the frame by \p Objects and says whether it did.
  bool split(const FrameObjects &Objects) {
    for (llvm::Instruction &I : F->getEntryBlock())
      if (auto *Frame = llvm::dyn_cast<llvm::AllocaInst>(&I)) {
        setFrameRegions(*Frame, Objects);
        break;
      }
    const std::string Before = text();
    llvm::FunctionAnalysisManager Analyses;
    SplitPrivateFramePass().run(*F, Analyses);
    EXPECT_FALSE(llvm::verifyModule(*Module, &llvm::errs())) << text();
    return text() != Before;
  }

  /// Each allocation, with the place of what it holds.
  std::string allocations() const {
    std::string Text;
    for (const llvm::Instruction &I : llvm::instructions(*F)) {
      const auto *Local = llvm::dyn_cast<llvm::AllocaInst>(&I);
      if (!Local)
        continue;
      llvm::raw_string_ostream OS(Text);
      OS << (Text.empty() ? "" : " ") << Local->getName() << ":"
         << *Local->getAllocatedType() << "/" << Local->getAlign().value();
      if (const auto Slot = getFrameAllocationSlot(*Local))
        OS << "@" << *Slot;
      if (const auto Pieces = getFrameAllocationPieces(*Local))
        for (const FramePiece &Piece : Pieces->Pieces)
          OS << "{" << Piece.Region.Begin << "," << Piece.Region.End << "@"
             << Piece.Offset << "}";
    }
    return Text;
  }

  std::string source() {
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    CEmitterOptions Options;
    Options.TheArch = TheArch;
    if (Debug) {
      rewrite_source::setOriginalVA(*F, 0x1000);
      if (llvm::Function *Use = Module->getFunction("use"))
        rewrite_source::setOriginalVA(*Use, 0x2000);
    }
    if (DefinesRecords)
      Options.RecordDefinitions = [&](const std::vector<TypeRef> &) {
        CRecordDefinitions Definitions;
        for (const auto &[Name, Fields] : Records) {
          Definitions.Text += "struct " + Name + " { " + Fields + " };\n";
          Definitions.Records[Name] = false;
          Definitions.Tags[Name] = false;
        }
        for (const auto &[Name, Enumerators] : Enumerations) {
          Definitions.Text += "enum " + Name + " { " + Enumerators + " };\n";
          Definitions.Enumerations.push_back(Name);
        }
        return Definitions;
      };
    if (!Edits.empty())
      Options.FrameVariables = &Edits;
    if (Image)
      Options.Format = Image->Format;
    EXPECT_TRUE(LLVMCEmitter().emit(*Module, OS, Options, Debug, Image));
    return Source;
  }

  /// The members of the record f's C declares, one behind the other, or the
  /// bytes of a frame without any.
  std::string members() {
    const std::string Source = source();
    llvm::StringRef Text = Source;
    if (const size_t At = Text.find("uint8_t frame0["); At != Text.npos)
      return Text.substr(At).split('\n').first.str();
    Text = Text.split("struct {\n").second.split("} frame0;").first;
    llvm::SmallVector<llvm::StringRef> Lines;
    Text.split(Lines, '\n', -1, /*KeepEmpty=*/false);
    std::string Members;
    for (const llvm::StringRef Line : Lines)
      if (!Line.trim().empty())
        Members += (Members.empty() ? "" : " ") + Line.trim().str();
    EXPECT_FALSE(Members.empty()) << Source;
    return Members;
  }

  /// f's C is that of a unit with each of \p Texts.
  void prints(std::initializer_list<const char *> Texts) {
    const std::string Source = source();
    for (const char *Text : Texts)
      EXPECT_NE(Source.find(Text), std::string::npos) << Text << '\n' << Source;
  }

  /// Compiles f's C with \p After and runs it.
  void runs(const std::string &After) {
    const std::string Source = source();
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(Source + After, {Level});
  }
};

/// The objects a debugger knows, by their place, and the parameters it gives
/// `use`.
struct Locals : NullDebugContext {
  std::map<int64_t, VariableSym> Known;
  std::vector<std::pair<std::string, TypeRef>> Parameters;
  TypeRef Later;

  Locals &has(const std::string &Name, int64_t Disp, TypeRef Type) {
    Known[Disp] = {Name, std::move(Type), Disp};
    return *this;
  }
  Locals &takes(const std::string &Name, TypeRef Type) {
    Parameters.emplace_back(Name, std::move(Type));
    return *this;
  }
  std::optional<FunctionSym> resolveFunction(va_t Address) const override {
    if (Address != 0x2000 || Parameters.empty())
      return std::nullopt;
    FunctionSym Function;
    Function.Addr = Address;
    Function.Name = "use";
    Function.ReturnType = NdType::makeVoid();
    Function.Params = Parameters;
    return Function;
  }
  std::optional<VariableSym> resolveVariable(va_t,
                                             int64_t Offset) const override {
    const auto It = Known.find(Offset);
    return It == Known.end() ? std::nullopt : std::optional(It->second);
  }
  /// Fills in a record nobody has read yet.
  void completeType(const TypeRef &Type) const override {
    if (Later && Type->SourceName == Later->SourceName)
      *Type = *Later;
  }
  bool hasInfo() const override { return true; }
};

FrameObjects objects(std::vector<FrameRegion> Regions) {
  return {std::move(Regions)};
}

TEST(LLVMFrameRegions, OnlyWhatACalleeGetsTheAddressOfStaysTogether) {
  // change(&s.second) goes back to s.first.
  Lifted L("i64 @f(i64 %a, i64 %b)",
           at("p", -8) + at("q", -16) + at("r", -12) + at("s", -40) +
               at("t", -32) + R"(
  store i64 %a, ptr %p
  store i32 7, ptr %q
  store i32 9, ptr %r
  store i64 %b, ptr %s
  store i64 1, ptr %t
  call void @change(ptr %t)
  %first = load i64, ptr %s
  %second = load i64, ptr %t
  %low = load i32, ptr %q
  %high = load i32, ptr %r
  %own = load i64, ptr %p
  %sum = add i64 %first, %second
  %pair = mul i32 %low, %high
  %wide = zext i32 %pair to i64
  %more = add i64 %sum, %wide
  %all = add i64 %more, %own
  ret i64 %all
)",
           "declare void @change(ptr)");
  EXPECT_TRUE(L.split(objects({{-40, -24}, {-16, 0}})));
  EXPECT_EQ(L.allocations(), "frame:[16 x i8]/8{-40,-24@0} var_m10:i32/4@-16 "
                             "var_mC:i32/4@-12 var_m8:i64/8@-8");
  L.runs(R"(
    void change(void *second) {
      uint64_t *object = (uint64_t *)second - 1;
      object[0] *= 3;
      object[1] += 5;
    }
    int main(void) { return f(1000, 20) != 1000 + 60 + 6 + 63; }
  )");
}

TEST(LLVMFrameRegions, AccessesThatShareBytesShareTheirAllocation) {
  Lifted L("i64 @f(i64 %a, i32 %b)", at("p", -16) + at("q", -12) + R"(
  store i64 %a, ptr %p
  store i32 %b, ptr %q
  %all = load i64, ptr %p
  ret i64 %all
)");
  EXPECT_TRUE(L.split(objects({{-24, 0}})));
  EXPECT_EQ(L.allocations(), "var_m10:[8 x i8]/8@-16");
  L.runs("\nint main(void) { return f(0x1122334455667788, 0x99) != "
         "0x9955667788; }\n");

  // Its size is the largest access's, whichever comes first.
  Lifted Low("i64 @f(i64 %a, i32 %b)", at("p", -16) + R"(
  store i32 %b, ptr %p
  %low = load i32, ptr %p
  store i64 %a, ptr %p
  %all = load i64, ptr %p
  %wide = zext i32 %low to i64
  %sum = add i64 %all, %wide
  ret i64 %sum
)");
  EXPECT_TRUE(Low.split(objects({{-24, 0}})));
  EXPECT_EQ(Low.allocations(), "var_m10:[8 x i8]/8@-16");
  Low.runs("\nint main(void) { return f(0x1100000000, 5) != 0x1100000005; "
           "}\n");

  // One that begins inside another ends behind it.
  Lifted Past("i64 @f(i64 %a, i64 %b)", at("p", -16) + at("q", -12) + R"(
  store i64 %a, ptr %p
  store i64 %b, ptr %q, align 4
  %first = load i64, ptr %p
  %second = load i64, ptr %q, align 4
  %sum = sub i64 %first, %second
  ret i64 %sum
)");
  EXPECT_TRUE(Past.split(objects({{-24, 0}})));
  EXPECT_EQ(Past.allocations(), "var_m10:[12 x i8]/8@-16");
  Past.runs("\nint main(void) { return f(0x1100000005, 0x200000003) != "
            "0x100000002; }\n");
}

TEST(LLVMFrameRegions, AnAllocationIsAsAlignedAsTheObjectWas) {
  // The stack pointer of the entry lies eight bytes past an aligned address.
  const auto Holds = [](int64_t Disp, const std::string &Type,
                        unsigned Alignment, const std::string &More = "") {
    const std::string Aligned = ", align " + std::to_string(Alignment);
    Lifted L("void @f(ptr %from, ptr %to)",
             at("p", Disp) + "  %a = load " + Type + ", ptr %from\n  store " +
                 Type + " %a, ptr %p" + Aligned + "\n  %b = load " + Type +
                 ", ptr %p" + Aligned + "\n  store " + Type + " %b, ptr %to\n" +
                 More + "  ret void\n");
    EXPECT_TRUE(L.split(objects({{-56, 0}})));
    return L.allocations();
  };
  EXPECT_EQ(Holds(-24, "i64", 8), "var_m18:i64/8@-24");
  EXPECT_EQ(Holds(-24, "i64", 16), "var_m18:i64/8@-24");
  EXPECT_EQ(Holds(-24, "<2 x i64>", 16), "var_m18:<2 x i64>/16@-24");
  EXPECT_EQ(Holds(-32, "<2 x i64>", 8), "var_m20:<2 x i64>/8@-32");
  // Its first byte is not aligned, but part of it can be.
  EXPECT_EQ(Holds(-48, "<4 x i64>", 8), "var_m30:<4 x i64>/8@-48");
  EXPECT_EQ(Holds(-48, "<4 x i64>", 8,
                  at("q", -40) + "  store <2 x i64> zeroinitializer, ptr %q\n"),
            "var_m30:[40 x i8]/16@-48");
}

TEST(LLVMFrameRegions, ANumberTellsOneActivationFromAnother) {
  // The guard is mixed with the stack pointer and comes back the same.
  const auto Mixes = [](std::vector<FrameRegion> Regions) {
    Lifted L("i64 @f(i64 %a)", at("g", -16) + R"(
  %mixed = xor i64 %a, %rsp_init
  store i64 %mixed, ptr %g
  call void @other()
  %kept = load i64, ptr %g
  %back = xor i64 %kept, %rsp_init
  ret i64 %back
)",
             "declare void @other()");
    EXPECT_TRUE(L.split(objects(std::move(Regions))));
    L.runs(R"(
      void other(void) {}
      int main(void) { return f(0x1234567890abcdef) != 0x1234567890abcdef; }
    )");
    return L.allocations();
  };
  EXPECT_EQ(Mixes({{-16, -8}}), "frame:[16 x i8]/16 var_m10:i64/8@-16");

  // Whatever leaves no way back to the bytes is a number too, unless the
  // function goes on from one to memory.
  const auto Uses = [](const std::string &Makes, bool ByNumber = false) {
    Lifted L("i64 @f(i64 %a)", at("p", -16) + at("q", -32) + R"(
  store i64 %a, ptr %p
  store i64 %a, ptr %q
)" + Makes + R"(
  %held = load i64, ptr %p
  %more = load i64, ptr %q
  %sum = add i64 %held, %more
  %all = xor i64 %sum, %x
  ret i64 %all
)");
    FrameObjects Objects = objects({{-32, -24}, {-16, -8}});
    Objects.ByNumber = ByNumber;
    return L.split(Objects) ? L.allocations() : "whole";
  };
  const std::string Own = "frame:[16 x i8]/16 var_m20:i64/8@-32 "
                          "var_m10:i64/8@-16";
  const std::string Kept = "frame:[8 x i8]/8{-16,-8@0} var_m20:i64/8@-32";
  const std::string Low = "  %l = trunc i64 %p.n to i32\n"
                          "  %x = zext i32 %l to i64\n";
  EXPECT_EQ(Uses(Low), Own);
  EXPECT_EQ(Uses(Low, true), Kept);
  EXPECT_EQ(Uses("  %x = and i64 %p.n, 15\n"), Own);
  // Its lowest bits are those the original's had.
  EXPECT_EQ(Uses("  %x = and i64 %p.n, 15\n", true),
            "frame:[16 x i8]/16{-16,-8@8} var_m20:i64/8@-32");
  // Of several masks the widest one tells.
  for (const char *Masks :
       {"  %l = and i64 %p.n, 15\n  %o = and i64 %p.n, 1\n",
        "  %l = and i64 %p.n, 1\n  %o = and i64 %p.n, 15\n"})
    EXPECT_EQ(Uses(std::string(Masks) + "  %x = add i64 %l, %o\n", true),
              "frame:[16 x i8]/16{-16,-8@8} var_m20:i64/8@-32");
  EXPECT_EQ(Uses("  %x = lshr i64 %p.n, 4\n"), Own);
  EXPECT_EQ(Uses("  %x = lshr i64 %p.n, 4\n", true), Kept);
  // How far two objects lie apart is one, and needs both.
  EXPECT_EQ(Uses("  %x = sub i64 %p.n, %q.n\n"),
            "frame:[16 x i8]/8{-32,-24@0}{-16,-8@8}");
  EXPECT_EQ(Uses("  %x = sub i64 %p.n, %a\n"), "whole");
  EXPECT_EQ(Uses("  %x = and i64 %p.n, -32\n"), "whole");
  // The entry stack pointer leads to no object, whatever it is mixed with.
  EXPECT_EQ(Uses("  %x = ptrtoint ptr %frame_end to i64\n", true), Own);
  EXPECT_EQ(Uses("  %x = xor i64 %rsp_init, %p.n\n", true),
            "frame:[16 x i8]/16{-16,-8@8} var_m20:i64/8@-32");

  // What a mask leaves of an address lies in the one object there is, and
  // has the bits of the original's.
  const auto Masks = [](const std::string &Mask) {
    Lifted L("i64 @f(i64 %a)", at("p", -16) + R"(
  store i64 %a, ptr %p
  %x = and i64 %p.n, )" + Mask + R"(
  %held = load i64, ptr %p
  %all = xor i64 %held, %x
  ret i64 %all
)");
    return L.split(objects({{-16, -8}})) ? L.allocations() : "whole";
  };
  EXPECT_EQ(Masks("%a"), "frame:[16 x i8]/16{-16,-8@8}");
  // Where it clears a bit, that one counts, and not the others.
  EXPECT_EQ(Masks("-5"), "frame:[8 x i8]/8{-16,-8@0}");
}

TEST(LLVMFrameRegions, APartOfAnAddressIsNone) {
  Lifted Half("i64 @f(i64 %a)", at("p", -16) + R"(
  store i64 %a, ptr %p
  %cut = trunc i64 %p.n to i32
  %low = zext i32 %cut to i64
  %same = and i64 %p.n, 4294967295
  %none = xor i64 %low, %same
  ret i64 %none
)");
  EXPECT_TRUE(Half.split(objects({{-16, -8}})));
  Half.runs("\nint main(void) { return f(1) != 0; }\n");

  // Nor is its negation.
  Lifted L("i64 @f(i64 %a)", at("p", -16) + at("q", -12) + R"(
  store i64 %a, ptr %p
  %less = sub i64 0, %p.n
  %distance = add i64 %less, %q.n
  ret i64 %distance
)");
  FrameObjects Objects = objects({{-16, -8}});
  Objects.Indexed = true;
  EXPECT_TRUE(L.split(Objects));
  L.runs("\nint main(void) { return f(1) != 4; }\n");
}

TEST(LLVMFrameRegions, ABlockThatEntersAJoinTwiceBringsOneAddress) {
  Lifted L("i64 @f(i32 %c, i64 %a, i64 %b)", at("p", -40) + at("q", -16) + R"(
  store i64 %a, ptr %p
  store i64 %b, ptr %q
  switch i32 %c, label %other [
    i32 1, label %both
    i32 2, label %both
  ]
other:
  br label %both
both:
  %chosen = phi ptr [ %p, %frame_setup ], [ %p, %frame_setup ], [ %q, %other ]
  %r = load i64, ptr %chosen
  ret i64 %r
)");
  // The object begins before the address: each way to it takes a step.
  EXPECT_TRUE(L.split(objects({{-48, -24}, {-16, 0}})));
  L.runs("\nint main(void) { return f(1, 3, 4) != 3 || f(2, 3, 4) != 3 || "
         "f(3, 3, 4) != 4; }\n");
}

TEST(LLVMFrameRegions, ABlockCopyAccessesItsBytes) {
  const auto Clears = [](unsigned Bytes) {
    Lifted L("void @f()",
             at("p", -40) +
                 "  call void @llvm.memset.p0.i64(ptr %p, i8 0, i64 " +
                 std::to_string(Bytes) + ", i1 false)\n  ret void\n",
             "declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)");
    return L.split(objects({{-40, -24}, {-16, 0}})) ? L.allocations() : "whole";
  };
  EXPECT_EQ(Clears(16), "var_m28:[16 x i8]/16@-40");
  EXPECT_EQ(Clears(17), "whole");
}

TEST(LLVMFrameRegions, AChosenAddressStaysInItsObject) {
  const auto Chooses = [](int64_t Step, bool Hands = false) {
    const std::string Then = Hands ? "  call void @use(ptr %there)\n"
                                   : "  store i64 5, ptr %there\n";
    Lifted L("i64 @f(i1 %c, i64 %a, i64 %b)",
             at("p", -40) + at("q", -16) + R"(
  store i64 %a, ptr %p
  store i64 %b, ptr %q
  br i1 %c, label %one, label %two
one:
  br label %both
two:
  br label %both
both:
  %chosen = phi ptr [ %p, %one ], [ %q, %two ]
  %there = getelementptr i8, ptr %chosen, i64 )" +
                 std::to_string(Step) + "\n" + Then + R"(
  %x = load i64, ptr %p
  %y = load i64, ptr %q
  %ten = mul i64 %x, 10
  %sum = add i64 %ten, %y
  ret i64 %sum
)",
             "declare void @use(ptr)");
    const bool Split = L.split(objects({{-40, -24}, {-16, 0}}));
    if (Split && !Step && !Hands)
      L.runs("\nint main(void) { return f(1, 3, 4) != 54 || f(0, 3, 4) != 35; "
             "}\n");
    return Split ? L.allocations() : "whole";
  };
  EXPECT_EQ(Chooses(0), "frame:[32 x i8]/16{-40,-24@0}{-16,0@16}");
  EXPECT_EQ(Chooses(8), "frame:[32 x i8]/16{-40,-24@0}{-16,0@16}");
  // From one it leaves the object, so that the two were no objects.
  EXPECT_EQ(Chooses(16), "whole");
  // The address past an object is still its own.
  EXPECT_EQ(Chooses(16, true), "frame:[32 x i8]/16{-40,-24@0}{-16,0@16}");
  EXPECT_EQ(Chooses(17, true), "whole");
}

TEST(LLVMFrameRegions, ALoopWalksItsArray) {
  Lifted L("i32 @f(i32 %a)",
           at("start", -40) + at("end", -24) + at("q", -16) +
               R"(
  call void @use(ptr %q)
  br label %loop
loop:
  %p = phi ptr [ %start, %frame_setup ], [ %next, %loop ]
  %v = phi i32 [ %a, %frame_setup ], [ %more, %loop ]
  store i32 %v, ptr %p
  %more = mul i32 %v, 3
  %next = getelementptr i8, ptr %p, i64 4
  %done = icmp eq ptr %next, %end
  br i1 %done, label %out, label %loop
out:
)" + at("last", -28) +
               R"(
  %r = load i32, ptr %last
  ret i32 %r
)",
           "declare void @use(ptr)");
  // It ends where it ends, wherever the next object lies now.
  EXPECT_TRUE(L.split(objects({{-40, -24}, {-16, 0}})));
  EXPECT_EQ(L.allocations(), "frame:[32 x i8]/16{-40,-24@0}{-16,0@16}");
  L.runs("\nvoid use(void *p) {}\nint main(void) { return f(2) != 54; }\n");
}

TEST(LLVMFrameRegions, ALoopComesBackToWhatItPassed) {
  // `while (left--) *p++ = 'A'; if (full) p--; *p = 0;`
  const auto Walks = [](int64_t Move, const std::string &Last) {
    Lifted L("i32 @f(i32 %n)",
             at("start", -40) + at("q", -16) + R"(
  store i32 7, ptr %q
  call void @use(ptr %start)
  br label %loop
loop:
  %p = phi ptr [ %start, %frame_setup ], [ %next, %body ]
  %left = phi i32 [ %n, %frame_setup ], [ %less, %body ]
  %done = icmp eq i32 %left, 0
  br i1 %done, label %out, label %body
body:
  store i8 65, ptr %p
  %next = getelementptr i8, ptr %p, i64 )" +
                 std::to_string(Move) + R"(
  %less = add i32 %left, -1
  br label %loop
out:
  %back = getelementptr i8, ptr %p, i64 -1
  %full = icmp ugt i32 %n, 3
  %last = )" + Last +
                 R"(
  store i8 0, ptr %last
  call void @use(ptr %start)
  %r = load i32, ptr %q
  ret i32 %r
)",
             "declare void @use(ptr)");
    const bool Split = L.split(objects({{-40, -24}, {-16, 0}}));
    if (Split && llvm::StringRef(Last).starts_with("select i1 %full"))
      L.runs(R"(
static int calls;
static char seen[5];
void use(void *p) {
  if (calls++ % 2 == 0)
    __builtin_memcpy(p, "xxxxx", 5);
  else
    __builtin_memcpy(seen, p, 5);
}
int main(void) {
  return f(4) != 7 || __builtin_memcmp(seen, "AAA\0x", 5) || f(2) != 7 ||
         __builtin_memcmp(seen, "AA\0xx", 5);
}
)");
    return Split ? L.allocations() : "whole";
  };
  const std::string Lasts[] = {"select i1 %full, ptr %back, ptr %p",
                               "select i1 %done, ptr %p, ptr %back",
                               "getelementptr i8, ptr %back, i64 0"};
  for (const std::string &Last : Lasts) {
    EXPECT_EQ(Walks(1, Last), "frame:[16 x i8]/16{-40,-24@0} var_m10:i32/4@-16")
        << Last;
    // One that goes the other way was there before.
    EXPECT_EQ(Walks(-1, Last), "whole") << Last;
  }
}

TEST(LLVMFrameRegions, AnAddressWithTooManyPlacesMayLeadAnywhere) {
  // Each bit of the number moves the address or does not.
  const auto Steps = [](unsigned Bits) {
    std::string Body = at("p0", -56) + at("q", -16) + R"(
  call void @use(ptr %p0)
  call void @use(ptr %q)
)";
    for (unsigned I = 0; I < Bits; ++I) {
      const std::string N = std::to_string(I), Next = std::to_string(I + 1);
      Body += "  %b" + N + " = lshr i32 %n, " + N + "\n  %c" + N +
              " = trunc i32 %b" + N + " to i1\n  %m" + N +
              " = getelementptr i8, ptr %p" + N + ", i64 " +
              std::to_string(1u << I) + "\n  %p" + Next + " = select i1 %c" +
              N + ", ptr %m" + N + ", ptr %p" + N + "\n";
    }
    Lifted L("void @f(i32 %n)",
             Body + "  store i8 1, ptr %p" + std::to_string(Bits) +
                 "\n  ret void\n",
             "declare void @use(ptr)");
    return L.split(objects({{-56, -24}, {-16, 0}}));
  };
  EXPECT_TRUE(Steps(4));
  EXPECT_FALSE(Steps(5));
}

TEST(LLVMFrameRegions, TheDistanceToAWalkedPlaceIsNoIndex) {
  // A number is written backwards from the end of an array.
  Lifted L("i64 @f(i32 %n)", at("end", -24) + at("q", -16) + R"(
  store i64 7, ptr %q
  call void @take(ptr %q, i64 0)
  br label %loop
loop:
  %p = phi ptr [ %end, %frame_setup ], [ %next, %loop ]
  %v = phi i32 [ %n, %frame_setup ], [ %rest, %loop ]
  %next = getelementptr i8, ptr %p, i64 -1
  %digit = urem i32 %v, 10
  %low = trunc i32 %digit to i8
  %letter = add i8 %low, 48
  store i8 %letter, ptr %next
  %rest = udiv i32 %v, 10
  %done = icmp eq i32 %rest, 0
  br i1 %done, label %out, label %loop
out:
  %first = ptrtoint ptr %next to i64
  %length = sub i64 %end.n, %first
  call void @take(ptr %next, i64 %length)
  %r = load i64, ptr %q
  ret i64 %r
)",
           "declare void @take(ptr, i64)");
  EXPECT_TRUE(L.split(objects({{-40, -24}, {-16, 0}})));
  EXPECT_EQ(L.allocations(), "frame:[32 x i8]/16{-40,-24@0}{-16,0@16}");
  L.runs(R"(
static char seen[4];
void take(void *p, uint64_t length) {
  if (length == 3)
    __builtin_memcpy(seen, p, 3);
}
int main(void) { return f(905) != 7 || __builtin_memcmp(seen, "905", 4); }
)");
}

TEST(LLVMFrameRegions, ATagLeavesAnAddressInItsObject) {
  const auto Tags = [](int64_t Disp, int64_t Bits, int64_t End = -24) {
    Lifted L("i64 @f()",
             at("p", Disp) + at("q", -16) + "  %tagged = or i64 %p.n, " +
                 std::to_string(Bits) + R"(
  store i64 5, ptr %p
  store i64 7, ptr %q
  %r = call i64 @take(i64 %tagged, ptr %q)
  ret i64 %r
)",
             "declare i64 @take(i64, ptr)");
    const bool Split = L.split(objects({{Disp, End}, {-16, 0}}));
    if (Split)
      L.runs("#define TAG " + std::to_string(Bits) + R"(
uint64_t take(uint64_t tagged, void *q) {
  return tagged % 16 % (2 * TAG) == TAG
             ? *(uint64_t *)(tagged - TAG) + *(uint64_t *)q
             : 0;
}
int main(void) { return f() != 12; }
)");
    return Split ? L.allocations() : "whole";
  };
  EXPECT_EQ(Tags(-40, 1), "frame:[32 x i8]/16{-40,-24@0}{-16,0@16}");
  // Only the bits it takes have to be clear where the object lies now.
  EXPECT_EQ(Tags(-32, 1), "frame:[24 x i8]/8{-32,-24@0}{-16,0@8}");
  EXPECT_EQ(Tags(-32, 4), "frame:[24 x i8]/8{-32,-24@0}{-16,0@8}");
  EXPECT_EQ(Tags(-40, 8, -32), "frame:[24 x i8]/16{-40,-32@0}{-16,0@8}");
  // What the stack's alignment does not tell of the address may be set.
  EXPECT_EQ(Tags(-40, 16), "whole");
  EXPECT_EQ(Tags(-56, 16), "whole");
  EXPECT_EQ(Tags(-32, 8), "whole");
}

TEST(LLVMFrameRegions, NoCallerReadsWhatIsLeftInTheReturnRegister) {
  // `mov rax, rsp` in the prologue of a function without a value.
  const auto Leaves = [](const std::string &End, bool Returns) {
    Lifted L("i64 @f(i1 %c)", at("p", -40) + at("q", -16) + R"(
  call void @use(ptr %p)
  call void @use(ptr %q)
  br i1 %c, label %one, label %both
one:
  %r = call i64 @next()
  br label %both
both:
)" + End,
             "declare void @use(ptr)\ndeclare i64 @next()");
    if (!Returns)
      llvm_value_provenance::markReturnsNoValue(*L.F);
    if (!L.split(objects({{-40, -24}, {-16, -8}})))
      return std::string("whole");
    EXPECT_NE(L.text().find("ret i64 0"), std::string::npos) << L.text();
    return L.allocations();
  };
  for (const char *End : {R"(
  %left = phi i64 [ %rsp_init, %frame_setup ], [ %r, %one ]
  %out = freeze i64 %left
  ret i64 %out
)",
                          "  ret i64 %rsp_init\n"}) {
    EXPECT_EQ(Leaves(End, true), "whole");
    EXPECT_EQ(Leaves(End, false), "frame:[24 x i8]/16{-40,-24@0}{-16,-8@16}");
  }
}

TEST(LLVMFrameRegions, ACallCanObserveTheLowBitsOfASmallObject) {
  // The entry stack pointer is eight past a multiple of sixteen. Passing
  // the same pointer to a memory-only use needs no extra alignment.
  for (const bool Observed : {true, false}) {
    Lifted L("i64 @f()", at("p", -16) + R"(
  %v = call i64 @use(ptr %p)
  ret i64 %v
)",
             "declare i64 @use(ptr)");
    ASSERT_TRUE(L.split(objects({{-16, -8, Observed ? 16u : 0u}})));
    EXPECT_EQ(L.allocations(), Observed ? "frame:[16 x i8]/16{-16,-8@8}"
                                        : "frame:[8 x i8]/8{-16,-8@0}");
  }
}

TEST(LLVMFrameRegions, TheBorrowedResidueSurvivesTheMetadata) {
  for (const uint64_t Alignment : {4, 8, 16, 1, 6, 32}) {
    SCOPED_TRACE(Alignment);
    Lifted L("i64 @f()", at("p", -13) + R"(
  %v = call i64 @use(ptr %p)
  ret i64 %v
)",
             "declare i64 @use(ptr)");
    const bool Split = L.split(objects({{-13, -12, Alignment}}));
    if (Alignment == 1 || Alignment == 6 || Alignment == 32) {
      EXPECT_FALSE(Split);
      continue;
    }
    ASSERT_TRUE(Split);
    const auto Offset = Alignment == 16 ? 11 : 3;
    EXPECT_EQ(L.allocations(), "frame:[" + std::to_string(Offset + 1) +
                                   " x i8]/" + std::to_string(Alignment) +
                                   "{-13,-12@" + std::to_string(Offset) + "}");
  }
}

TEST(LLVMFrameRegions, TheStacksAlignmentAnswersAMask) {
  // `and rsp, -16` where the frame's bytes are.
  Lifted L("i64 @f(i64 %a)", R"(
  %low = add i64 %rsp_init, -20
  %masked = and i64 %low, -16
  %p = inttoptr i64 %masked to ptr
  store i64 %a, ptr %p
)" + at("q", -24) + R"(
  %r = load i64, ptr %q
  ret i64 %r
)");
  EXPECT_TRUE(L.split(objects({{-24, -16}})));
  EXPECT_EQ(L.allocations(), "var_m18:i64/8@-24");
}

TEST(LLVMFrameRegions, NoAlignmentAnswersALargerMask) {
  // `and rax, -32` leads to one of two places, which the stack's alignment
  // tells the compiler lie no farther than twenty bytes below.
  Lifted L("i64 @f(i64 %a)", R"(
  %low = add i64 %rsp_init, -20
  %masked = and i64 %low, -32
  %p = inttoptr i64 %masked to ptr
  store i64 %a, ptr %p
  %r = load i64, ptr %p
  ret i64 %r
)");
  FrameObjects Objects = objects({{-56, -8}});
  Objects.Indexed = true;
  EXPECT_TRUE(L.split(Objects));
  EXPECT_EQ(L.allocations(), "frame:[48 x i8]/16{-56,-8@0}");
}

TEST(LLVMFrameRegions, WhatHoldsNoObjectGoes) {
  // The argument the entry stores for the original's callee, and a register
  // put back for its caller.
  Lifted L("i64 @f(i64 %a)", at("home", 8) + at("saved", -48) + at("p", -16) +
                                 R"(
  store i64 %a, ptr %home
  store i64 %a, ptr %p
  %back = load i64, ptr %saved
  %copy = add i64 %back, 0
  %r = load i64, ptr %p
  ret i64 %r
)");
  EXPECT_TRUE(L.split(objects({{-16, -8}})));
  EXPECT_EQ(L.allocations(), "var_m10:i64/8@-16");
}

TEST(LLVMFrameRegions, AFunctionThatReturnsAgainKeepsItsObjectsInMemory) {
  Lifted L("i32 @f(i32 %a)", at("p", -16) + R"(
  store i32 %a, ptr %p
  %again = call i32 @_setjmp(ptr @buffer) returns_twice
  %r = load i32, ptr %p
  ret i32 %r
)",
           "@buffer = external global [32 x i64]\n"
           "declare i32 @_setjmp(ptr) returns_twice");
  EXPECT_TRUE(L.split(objects({{-16, -8}})));
  EXPECT_EQ(L.allocations(), "frame:[8 x i8]/8{-16,-8@0}");
  FrameObjects Known = objects({{-16, -8}});
  Known.ReturnsAgain = true;
  Lifted Named("i32 @f(i32 %a)", at("p", -16) + R"(
  store i32 %a, ptr %p
  %r = load i32, ptr %p
  ret i32 %r
)");
  EXPECT_TRUE(Named.split(Known));
  EXPECT_EQ(Named.allocations(), "frame:[8 x i8]/8{-16,-8@0}");
}

TEST(LLVMFrameRegions, WhatReadsTheFramesLayoutKeepsIt) {
  const char *Uses = "declare void @use(ptr)";
  const std::vector<FrameRegion> Two{{-40, -24}, {-16, 0}};
  const auto Whole = [&](const std::string &Body) {
    Lifted L("void @f(i64 %a)", Body + "  ret void\n", Uses);
    return !L.split(objects(Two));
  };
  // Each of the regions' own bytes splits.
  EXPECT_FALSE(Whole(at("p", -16) + "  store i64 %a, ptr %p\n"));
  // Bytes of no region, or of two.
  EXPECT_TRUE(
      Whole(at("p", -16) + at("q", -24) +
            "  store i64 %a, ptr %p\n  %v = load i64, ptr %q\n"
            "  %w = inttoptr i64 %v to ptr\n  call void @use(ptr %w)\n"));
  EXPECT_TRUE(Whole(at("p", -28) + "  store i64 %a, ptr %p\n"));
  // The frame itself, as a callback takes it, whatever lies at its start.
  Lifted Callback("void @f(i64 %a)",
                  "  call void @use(ptr %frame)\n  ret void\n", Uses);
  EXPECT_FALSE(Callback.split(objects({{-56, -40}, {-16, 0}})));
  // A read the program can see, and a store the entry does not make for a
  // callee.
  EXPECT_TRUE(Whole(at("p", -56) + "  %v = load volatile i64, ptr %p\n"));
  EXPECT_FALSE(Whole(at("p", -56) + "  %v = load i64, ptr %p\n"));
  EXPECT_FALSE(Whole(at("p", -56) + "  store i64 %a, ptr %p\n"));
  EXPECT_TRUE(Whole("  br label %next\nnext:\n" + at("p", -56) +
                    "  store i64 %a, ptr %p\n"));
  // Two places told apart where only one holds an object.
  EXPECT_TRUE(Whole(at("p", -16) + at("q", -20) +
                    "  %lies = icmp ult ptr %p, %q\n"
                    "  %v = zext i1 %lies to i64\n"
                    "  %w = inttoptr i64 %v to ptr\n"
                    "  call void @use(ptr %w)\n"));
  // An index can lead from one region to another.
  EXPECT_TRUE(Whole(at("p", -40) + "  %i = add i64 %p.n, %a\n"
                                   "  %q = inttoptr i64 %i to ptr\n"
                                   "  store i64 1, ptr %q\n"));
  EXPECT_TRUE(Whole(at("p", -40) + "  %q = getelementptr i8, ptr %p, i64 %a\n"
                                   "  store i64 1, ptr %q\n"));
  // An address no object has, which goes elsewhere.
  EXPECT_TRUE(Whole(at("p", -20) + "  call void @use(ptr %p)\n"));
  EXPECT_TRUE(Whole(at("p", -20) + at("q", -16) +
                    "  store ptr %p, ptr %q\n  call void @use(ptr %q)\n"));
}

TEST(LLVMFrameRegions, WhatNothingReadsKeepsNoLayout) {
  // A predicated ARM epilogue leaves a choice of two stack pointers behind.
  const auto Splits = [](const std::string &Made, bool Reads) {
    Lifted L("void @f(i64 %a, i1 %c)",
             at("p", -40) + at("q", -20) + "  store i64 %a, ptr %p\n" + Made +
                 (Reads ? "  store volatile i64 %v, ptr @kept\n" : "") +
                 "  ret void\n",
             "@kept = global i64 0");
    return L.split(objects({{-40, -24}, {-16, 0}}));
  };
  for (const char *Made :
       {// The address of a byte that no object has.
        "  %v = select i1 %c, i64 %p.n, i64 %q.n\n", "  %v = or i64 %q.n, %a\n",
        // A number made of it, whose bits lead nowhere.
        "  %s = select i1 %c, i64 %q.n, i64 %a\n  %v = mul i64 %s, 3\n",
        // Two places told apart where only one holds an object.
        "  %l = icmp ult ptr %p, %q\n  %v = zext i1 %l to i64\n",
        // A sum of a run-time distance.
        "  %v = add i64 %p.n, %a\n"}) {
    EXPECT_TRUE(Splits(Made, false)) << Made;
    EXPECT_FALSE(Splits(Made, true)) << Made;
  }
}

TEST(LLVMFrameRegions, AnIndexReachesTheOneObjectThereIs) {
  Lifted L("i64 @f(i64 %a)", at("p", -40) + at("q", -32) + R"(
  store i64 1, ptr %p
  store i64 2, ptr %q
  %from = add i64 %rsp_init, -48
  %scaled = mul i64 %a, 8
  %i = add i64 %from, %scaled
  %r = inttoptr i64 %i to ptr
  %v = load i64, ptr %r
  ret i64 %v
)");
  FrameObjects Objects = objects({{-48, -24}});
  Objects.Indexed = true;
  EXPECT_TRUE(L.split(Objects));
  EXPECT_EQ(L.allocations(), "frame:[32 x i8]/16{-48,-24@8}");
  L.runs("\nint main(void) { return f(1) != 1 || f(2) != 2; }\n");
}

TEST(LLVMFrameRegions, TheRecordNamesWhatTheFunctionUses) {
  // A number, bytes only a block copy touches, and those a callee gets the
  // address of. The padding the compiler makes by itself has no name.
  const auto Members = [](unsigned Cleared, const std::string &More = "") {
    Lifted L("void @f(i64 %a)",
             at("p", -40) + at("q", -32) + "  store i64 %a, ptr %p\n" + More +
                 "  call void @llvm.memset.p0.i64(ptr %q, i8 0, i64 " +
                 std::to_string(Cleared) +
                 ", i1 false)\n  call void @use(ptr %p)\n  ret void\n",
             "declare void @use(ptr)\n"
             "declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)");
    EXPECT_TRUE(L.split(objects({{-40, -8}})));
    return L.members();
  };
  const std::string Start = "uint64_t var_m28; uint64_t var_m20; ";
  EXPECT_EQ(Members(24), Start + "uint8_t var_m18[16];");
  EXPECT_EQ(Members(12), Start + "uint8_t var_m18[4]; uint8_t var_m14[12];");
  EXPECT_EQ(Members(18), Start + "uint8_t var_m18[10];");
  EXPECT_EQ(Members(12, at("r", -16) + "  store i32 1, ptr %r\n"),
            Start +
                "uint8_t var_m18[4]; uint8_t var_m14[4]; uint32_t var_m10;");
  EXPECT_EQ(Members(12, at("r", -20) + "  store i32 1, ptr %r\n"),
            Start +
                "uint8_t var_m18[4]; uint32_t var_m14; uint8_t var_m10[8];");
  EXPECT_EQ(Members(12, at("r", -14) + "  call void @use(ptr %r)\n"),
            Start +
                "uint8_t var_m18[4]; uint8_t var_m14[6]; uint8_t var_mE[6];");
  // A number, and a word no member holds, among the bytes the copy touches.
  EXPECT_EQ(Members(24, at("r", -16) + "  store i32 1, ptr %r\n"),
            Start + "uint8_t var_m18[8]; uint32_t var_m10; uint8_t var_mC[4];");
  EXPECT_EQ(Members(24, at("r", -24) + "  store i64 1, ptr %r\n"),
            Start + "uint8_t var_m18[8]; uint8_t var_m10[8];");
  // No address leads to what lies in front of it, and one that is only for
  // what a call fills leads no farther.
  const auto Behind = [](const std::string &First) {
    Lifted L("void @f(i64 %a)",
             at("p", -40) + at("q", -16) + First +
                 "  call void @use(ptr %q)\n  ret void\n",
             "declare void @use(ptr)\n"
             "declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)");
    EXPECT_TRUE(L.split(objects({{-40, 0}})));
    return L.members();
  };
  const std::string Rest = " uint64_t var_m10; uint8_t var_m8[8];";
  const std::string Fills =
      "  call void @llvm.memset.p0.i64(ptr %p, i8 0, i64 8, i1 false)\n";
  EXPECT_EQ(Behind("  store i32 1, ptr %p\n"),
            "uint32_t var_m28; uint8_t gap4[20];" + Rest);
  EXPECT_EQ(Behind(Fills), "uint64_t var_m28; uint8_t gap8[16];" + Rest);
  EXPECT_EQ(Behind(Fills + "  call void @use(ptr %p)\n"),
            "uint64_t var_m28; uint8_t var_m20[16];" + Rest);
  // Words that share bytes are one run of them.
  EXPECT_EQ(Members(4, at("r", -24) + at("s", -20) +
                           "  store i64 1, ptr %r\n"
                           "  store i64 1, ptr %s, align 4\n"),
            Start + "uint8_t var_m18[12];");
}

TEST(LLVMFrameRegions, AWholeFramesAddressLeadsUpToTheNextUse) {
  // Nothing tells where the objects of this frame end.
  Lifted L("i64 @f(i64 %a)",
           at("p", -48) + at("q", -40) + at("r", -24) + at("s", -8) +
               at("t", 0) + R"(
  store i64 %a, ptr %p
  store i64 2, ptr %q
  store i64 3, ptr %r
  store i64 4, ptr %t
  call void @use(ptr %p, ptr %s)
  %x = load i64, ptr %q
  %y = load i64, ptr %r
  %z = load i64, ptr %t
  %xy = mul i64 %x, %y
  %xyz = mul i64 %xy, %z
  ret i64 %xyz
)",
           "declare void @use(ptr, ptr)");
  EXPECT_EQ(L.members(),
            "uint8_t gap0[8]; uint64_t var_m30; uint8_t var_m28[8]; "
            "uint8_t var_m20[8]; uint8_t var_m18[8]; uint8_t gap28[8]; "
            "uint64_t var_m8; uint8_t var_0[8]; uint8_t gap40[8];");
  L.runs(R"(
    void use(void *first, void *last) {
      ((uint64_t *)first)[1] += ((uint64_t *)first)[0];
      ((uint64_t *)last)[1] += 1;
    }
    int main(void) { return f(5) != 7 * 3 * 5; }
  )");
  // An address that only goes to memory leads there just the same.
  Lifted Kept("void @f(ptr %out)", at("p", -40) + at("q", -16) + R"(
  store ptr %p, ptr %out
  call void @use(ptr %q)
  ret void
)",
              "declare void @use(ptr)");
  EXPECT_EQ(Kept.members(),
            "uint8_t gap0[16]; uint8_t var_m28[24]; uint64_t var_m10; "
            "uint8_t var_m8[24];");
}

TEST(LLVMFrameRegions, ThePaddingBehindAnObjectIsNoneOfItsBytes) {
  Lifted L("void @f(i64 %a)",
           at("p", -56) + at("end", -44) + at("q", -24) + at("r", -20) + R"(
  store i64 %a, ptr %p
  store i32 7, ptr %q
  call void @use(ptr %p, ptr %end)
  call void @use(ptr %r, ptr %r)
  ret void
)",
           "declare void @use(ptr, ptr)");
  EXPECT_TRUE(L.split(objects({{-56, -44}, {-24, -12}})));
  EXPECT_EQ(L.members(), "uint64_t var_m38; uint8_t var_m30[4]; "
                         "uint8_t gapC[4]; uint32_t var_m18; "
                         "uint8_t var_m14[8];");
}

TEST(LLVMFrameRegions, WhatLeavesTheFramePrintsUnderItsPlace) {
  // None of the allocations is the frame, however large.
  Lifted L("i64 @f(i64 %a)",
           at("p", -48) + at("q", -40) + at("r", -16) +
               R"(
  call void @llvm.memset.p0.i64(ptr %p, i8 1, i64 24, i1 false)
  store volatile i64 %a, ptr %r
  %total = load i64, ptr %q
  %own = load volatile i64, ptr %r
  %sum = add i64 %total, %own
  ret i64 %sum
)",
           "declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)");
  EXPECT_TRUE(L.split(objects({{-48, -24}, {-16, -8}})));
  EXPECT_EQ(L.allocations(), "var_m30:[24 x i8]/8@-48 var_m10:i64/8@-16");
  const auto Declares = [&](const std::string &Locals) {
    const std::string Source = L.source();
    EXPECT_NE(Source.find("\n" + Locals + "\n"), std::string::npos) << Source;
    EXPECT_EQ(Source.find("frame0"), std::string::npos) << Source;
  };
  const std::string ByPlace = "    _Alignas(8) uint8_t var_m30[24];\n"
                              "    uint64_t var_m10;\n";
  Declares(ByPlace);
  L.runs("\nint main(void) { return f(5) != 0x0101010101010106; }\n");
  // Debug information names what it gives the extent of.
  Locals Debug;
  Debug.has("bytes", -48, NdType::makeArray(NdType::makeInt(1, false), 24, 24))
      .has("own", -16, NdType::makeInt(8, false));
  L.Debug = &Debug;
  Declares("    _Alignas(8) uint8_t bytes[24];\n    uint64_t own;\n");
  Locals Other;
  Other.has("bytes", -48, NdType::makeArray(NdType::makeInt(1, false), 16, 16))
      .has("a", -16, NdType::makeInt(8, false));
  L.Debug = &Other;
  Declares("    _Alignas(8) uint8_t var_m30[24];\n    uint64_t a_;\n");
  // Not after a parameter the function keeps there.
  Other.Known[-16].IsParam = true;
  Declares(ByPlace);
}

TEST(LLVMFrameRegions, AMemberIsNamedByItsPlaceInTheOriginal) {
  // The second object lies behind the first now, so the address past the first
  // is the second's as well.
  Lifted L("i64 @f(i64 %a)",
           at("p", -56) + at("end", -40) + at("q", -24) + at("r", -12) + R"(
  store i64 %a, ptr %p
  store i64 7, ptr %q
  store i32 9, ptr %r
  call void @use(ptr %p, ptr %end)
  call void @use(ptr %q, ptr %r)
  %held = load i64, ptr %q
  ret i64 %held
)",
           "declare void @use(ptr, ptr)");
  EXPECT_TRUE(L.split(objects({{-56, -40}, {-24, -8}})));
  EXPECT_EQ(L.allocations(), "frame:[32 x i8]/16{-56,-40@0}{-24,-8@16}");
  EXPECT_EQ(L.members(), "uint64_t var_m38; uint8_t var_m30[8]; "
                         "uint64_t var_m18; uint8_t var_m10[4]; "
                         "uint32_t var_mC;");
  // No object reaches past its bytes, whatever its type says.
  Locals Debug;
  auto Record = NdType::makeNamedRecord("Readback", 24);
  Record->FieldDisplayNames = {"first", "bits", "more"};
  Record->FieldDisplayOffsets = {0, 8, 16};
  Record->FieldDisplayTypes = {NdType::makeInt(8, false),
                               NdType::makeInt(8, false),
                               NdType::makeInt(8, false)};
  Debug.has("record", -56, Record).has("last", -12, NdType::makeInt(4, false));
  L.Debug = &Debug;
  EXPECT_EQ(L.members(),
            "uint8_t var_m38[8]; uint8_t var_m30[8]; "
            "uint64_t var_m18; uint8_t var_m10[4]; uint32_t last;");
}

/// A field of a record: its name, its offset and its type.
struct Field {
  std::string Name;
  uint16_t Offset;
  TypeRef Type;
};

TypeRef record(const std::string &Name, uint16_t Size,
               const std::vector<Field> &Fields, uint16_t Alignment = 8) {
  auto Record = NdType::makeNamedRecord(Name, Size);
  for (const Field &Each : Fields) {
    Record->FieldDisplayNames.push_back(Each.Name);
    Record->FieldDisplayOffsets.push_back(Each.Offset);
    Record->FieldDisplayTypes.push_back(Each.Type);
  }
  Record->Alignment = Alignment;
  return Record;
}

TypeRef word() { return NdType::makeInt(8, false); }
TypeRef half() { return NdType::makeInt(4, false); }
TypeRef address() { return NdType::makePtr(NdType::makeVoid()); }

/// `struct Part { uint64_t length; void *data; }`.
TypeRef part() {
  return record("Part", 16, {{"length", 0, word()}, {"data", 8, address()}});
}
constexpr char kPart[] = "uint64_t length; void *data;";

/// `struct Name { uint64_t x, y, z; }`.
TypeRef triple(const std::string &Name) {
  return record(Name, 24,
                {{"x", 0, word()}, {"y", 8, word()}, {"z", 16, word()}});
}

TEST(LLVMFrameRegions, APointerParameterTellsNoExtent) {
  // use(parts, 2) walks both parts, whatever `Part *` points to.
  const std::string Body =
      at("p", -40) + at("q", -32) + at("r", -24) + at("s", -16) + R"(
  store i64 1, ptr %p
  store i64 %a, ptr %q
  store i64 2, ptr %r
  store i64 %b, ptr %s
  call void @use(ptr %p, i32 2)
  %held = load i64, ptr %r
  ret i64 %held
)";
  Locals Debug;
  Debug.takes("parts", NdType::makePtr(part()))
      .takes("count", NdType::makeInt(4));
  Lifted Both("i64 @f(i64 %a, i64 %b)", Body, "declare void @use(ptr, i32)");
  EXPECT_TRUE(Both.split(objects({{-40, -8}})));
  Both.Debug = &Debug;
  Both.Records["Part"] = kPart;
  EXPECT_EQ(Both.members(),
            "Part var_m28; uint8_t var_m18[8]; uint8_t var_m10[8];");
  Both.runs(R"(
    void use(void *first, uint32_t count) {
      Part *parts = first;
      for (uint32_t i = 0; i < count; i++)
        parts[1].length += parts[i].length * (uint64_t)(uintptr_t)parts[i].data;
    }
    int main(void) { return f(10, 100) != 2 + 10 + 12 * 100; }
  )");
  const std::string Source = Both.source();
  EXPECT_NE(Source.find("frame0.var_m28.data = (void*)(uintptr_t)(a);"),
            std::string::npos)
      << Source;
}

TEST(LLVMFrameRegions, AnObjectItsTypeFillsIsALocal) {
  // The region is one part, and no address leads past it.
  Locals Debug;
  Debug.takes("first", NdType::makePtr(part()))
      .takes("second", NdType::makePtr(part()));
  const auto Printed = [&](const std::string &Body, FrameObjects Objects,
                           DebugContext *Known) {
    Lifted L("i64 @f(i64 %a)",
             at("p", -48) + at("q", -40) + at("end", -32) + at("r", -24) +
                 "  store i64 %a, ptr %p\n  store i64 0, ptr %q\n"
                 "  store i64 9, ptr %r\n" +
                 Body + R"(
  %held = load i64, ptr %p
  %other = load i64, ptr %r
  %sum = add i64 %held, %other
  ret i64 %sum
)",
             "declare void @use(ptr, ptr)");
    EXPECT_TRUE(L.split(Objects));
    L.Debug = Known;
    L.Records["Part"] = kPart;
    return L.source();
  };
  const std::string Calls = "  call void @use(ptr %p, ptr %r)\n";
  const FrameObjects Parts = objects({{-48, -32}, {-24, -8}});
  const std::string Source = Printed(Calls, Parts, &Debug);
  EXPECT_NE(Source.find("    Part var_m30;\n    Part var_m18;\n"),
            std::string::npos)
      << Source;
  EXPECT_NE(Source.find("use(&var_m30, &var_m18);"), std::string::npos)
      << Source;
  EXPECT_EQ(Source.find("frame0"), std::string::npos) << Source;
  // Each of these leaves an address that can mean more than the part there.
  Locals Untyped;
  Untyped.takes("first", NdType::makePtr(part()))
      .takes("second", NdType::makePtr(NdType::makeVoid()));
  for (const std::string &Kept :
       {Printed(Calls, objects({{-48, -32}, {-24, 0}}), &Debug),
        Printed(Calls + "  call void @use(ptr %p, ptr %end)\n", Parts, &Debug),
        Printed(Calls, Parts, &Untyped)}) {
    EXPECT_NE(Kept.find("} frame0;"), std::string::npos) << Kept;
    EXPECT_NE(Kept.find("use(&frame0"), std::string::npos) << Kept;
  }
}

TEST(LLVMFrameRegions, ALocalHasEveryByteItsCalleesReach) {
  // The function itself touches a part of each object it passes.
  const auto Printed = [](const std::string &Body, FrameObjects Objects,
                          Locals &Debug, const std::string &Uses) {
    Lifted L("i64 @f(i64 %a)", Body, "declare void @use(ptr)");
    EXPECT_TRUE(L.split(Objects));
    L.Debug = &Debug;
    L.Records["Part"] = kPart;
    L.runs(Uses);
    return L.source();
  };
  const auto Declares = [](const std::string &Source,
                           const std::string &Locals) {
    EXPECT_NE(Source.find("\n" + Locals + "\n"), std::string::npos) << Source;
    EXPECT_EQ(Source.find("frame0"), std::string::npos) << Source;
  };
  const std::string Uses = R"(
    void use(void *part) {
      ((Part *)part)->length += 2;
      ((Part *)part)->data = part;
    }
    int main(void) { return f(30) != 32 + 11; }
  )";
  // The debug information names one of the two locals.
  const std::string Two = at("p", -48) + at("q", -40) + at("r", -24) + R"(
  store i64 %a, ptr %p
  store i64 0, ptr %q
  store i64 9, ptr %r
  call void @use(ptr %p)
  call void @use(ptr %r)
  %held = load i64, ptr %p
  %other = load i64, ptr %r
  %sum = add i64 %held, %other
  ret i64 %sum
)";
  const FrameObjects Parts = objects({{-48, -32}, {-24, -8}});
  Locals OneNamed;
  OneNamed.has("known", -48, part());
  Declares(Printed(Two, Parts, OneNamed, Uses),
           "    Part known;\n    Part var_m18;");
  // It names both alike.
  Locals SameName;
  SameName.has("shared", -48, part()).has("shared", -24, part());
  Declares(Printed(Two, Parts, SameName, Uses),
           "    Part shared;\n    Part var_m18;");
  // Another scope keeps a smaller local in the bytes of the second.
  Locals OtherScope;
  OtherScope.has("known", -48, part())
      .has("other", -24, NdType::makeInt(8, false))
      .takes("part", NdType::makePtr(part()));
  Declares(Printed(Two, Parts, OtherScope, Uses),
           "    Part known;\n    Part other;");
  // Two words of the buffer are cleared at once.
  Locals Buffer;
  Buffer.has("buffer", -40,
             NdType::makeArray(NdType::makeInt(1, false), 32, 32));
  Declares(Printed(at("p", -40) + at("q", -16) + R"(
  store i128 0, ptr %p, align 8
  call void @use(ptr %p)
  %held = load i64, ptr %p
  %last = load i64, ptr %q
  %sum = add i64 %held, %last
  %all = add i64 %sum, %a
  ret i64 %all
)",
                   objects({{-40, -8}}), Buffer, R"(
    void use(void *buffer) {
      for (int i = 0; i < 4; i++)
        ((uint64_t *)buffer)[i] += 1;
      ((uint64_t *)buffer)[3] = 12;
    }
    int main(void) { return f(30) != 1 + 12 + 30; }
  )"),
           "    uint8_t buffer[32];");
}

TEST(LLVMFrameRegions, AViewHasTheKindOfItsAccess) {
  // Numbers in the bytes of a buffer, and the low half of a pointer.
  Locals Debug;
  Debug.has("buffer", -40, NdType::makeArray(NdType::makeInt(1, false), 16, 16))
      .has("next", -16, address());
  Lifted L("i64 @f(double %x, i64 %a, i32 %b)",
           at("p", -40) + at("q", -32) + at("n", -16) + R"(
  store double %x, ptr %p
  store double 2.5, ptr %q
  store i64 %a, ptr %n
  store i32 %b, ptr %n
  call void @use(ptr %p, ptr %n)
  %u = load double, ptr %p
  %v = load double, ptr %q
  %sum = fadd double %u, %v
  %whole = fptoui double %sum to i64
  %left = load i64, ptr %n
  %all = add i64 %whole, %left
  ret i64 %all
)",
           "declare void @use(ptr, ptr)");
  EXPECT_TRUE(L.split(objects({{-40, -24}, {-16, -8}})));
  L.Debug = &Debug;
  L.prints({"uint8_t buffer[16];\n", "    void* next;\n",
            "*(double *)&buffer = x;\n",
            "*(double *)((char *)&buffer + 8) = 2.5E+0;\n",
            "*(uint32_t *)&next = b;\n"});
  L.runs(R"(
    void use(void *p, void *n) {
      ((double *)p)[1] *= *(uint32_t *)n;
    }
    int main(void) { return f(1.5, 0x500000009, 2) != 6 + 0x500000002; }
  )");
}

TEST(LLVMFrameRegions, AnAddressBetweenTwoObjectsMeansEither) {
  // Nothing tells where the objects of this frame end.
  const auto Printed = [](int64_t Second, Locals Debug) {
    Lifted L("i64 @f(i64 %a)", at("p", -48) + at("q", Second) + R"(
  store i64 %a, ptr %p
  store i64 1, ptr %q
  call void @use(ptr %p, ptr %q)
  %x = load i64, ptr %p
  %y = load i64, ptr %q
  %sum = add i64 %x, %y
  ret i64 %sum
)",
             "declare void @use(ptr, ptr)");
    L.Debug = &Debug;
    L.Records["Part"] = kPart;
    L.runs(R"(
      void use(void *first, void *end) {
        ((Part *)first)->length += 10;
        if (*(uint64_t *)end != 1)
          ((Part *)first)->length = 0;
      }
      int main(void) { return f(5) != 5 + 10 + 1; }
    )");
    return L.source();
  };
  Locals Beside, Apart;
  Beside.has("first", -48, part()).has("second", -32, part());
  Apart.has("first", -48, part()).has("second", -24, part());
  const std::string Kept = Printed(-32, Beside), Split = Printed(-24, Apart);
  EXPECT_NE(Kept.find("use(&frame0.first, &frame0.second);"), std::string::npos)
      << Kept;
  EXPECT_NE(Split.find("use(&first, &second);"), std::string::npos) << Split;
}

TEST(LLVMFrameRegions, AnObjectIsTheLargestItsCalleesTake) {
  // The debug information knows a word there, and one of the parameters the
  // part it begins.
  const TypeRef Part = NdType::makePtr(part()), Any = address();
  for (const auto &[First, Second] : {std::pair(Part, Any), {Any, Part}}) {
    Locals Debug;
    Debug.has("head", -40, word())
        .takes("first", First)
        .takes("second", Second);
    Lifted L("i64 @f(i64 %a)", at("p", -40) + R"(
  store i64 %a, ptr %p
  call void @use(ptr %p, ptr %p)
  %x = load i64, ptr %p
  ret i64 %x
)",
             "declare void @use(ptr, ptr)");
    EXPECT_TRUE(L.split(objects({{-40, -24}})));
    L.Debug = &Debug;
    L.Records["Part"] = kPart;
    L.prints({"    Part head;\n", "    head.length = a;\n"});
    L.runs(R"(
      void use(void *first, void *second) {
        ((Part *)first)->data = second;
        ((Part *)second)->length += ((Part *)first)->data == first;
      }
      int main(void) { return f(5) != 6; }
    )");
  }
}

TEST(LLVMFrameRegions, ALocalNoAccessFitsLeavesTheFrameWhole) {
  // Another scope keeps a smaller variable in the word the function moves.
  Locals Debug;
  Debug.has("first", -48, part()).has("small", -24, half());
  const std::string Body = at("p", -48) + at("q", -24) + R"(
  store i64 %a, ptr %p
  store i64 %a, ptr %q
  call void @use(ptr %p, ptr %q)
  %x = load i64, ptr %q
  ret i64 %x
)";
  const char *Runs = R"(
    void use(void *first, void *second) {
      ((Part *)first)->data = second;
      *(uint32_t *)second += 1;
    }
    int main(void) { return f(0x700000005) != 0x700000006; }
  )";
  Lifted L("i64 @f(i64 %a)", Body, "declare void @use(ptr, ptr)");
  EXPECT_TRUE(L.split(objects({{-48, -32}, {-24, -16}})));
  L.Debug = &Debug;
  L.Records["Part"] = kPart;
  L.prints({"    use(&frame0.first, &frame0.small);\n",
            "    *(uint64_t *)(uintptr_t)(&frame0.small) = a;\n"});
  L.runs(Runs);
  // One that begins in the middle of what the function moves at once.
  Locals Tail;
  Tail.has("tail", -32, part());
  Lifted Wide("i64 @f(i64 %a)", at("p", -40) + at("q", -32) + R"(
  %low = zext i64 %a to i128
  %both = shl i128 %low, 64
  store i128 %both, ptr %p, align 8
  call void @use(ptr %q)
  %x = load i64, ptr %q
  ret i64 %x
)",
              "declare void @use(ptr)");
  Wide.Debug = &Tail;
  Wide.Records["Part"] = kPart;
  Wide.prints({"    use(&frame0.tail);\n"});
  Wide.runs(R"(
    void use(void *tail) { ((Part *)tail)->length += 1; }
    int main(void) { return f(5) != 6; }
  )");
}

TEST(LLVMFrameRegions, AParametersHomeIsAsLongAsTheParameter) {
  Locals Debug;
  Debug.has("count", -24, word()).Known[-24].IsParam = true;
  Lifted L("i64 @f(i64 %count)", at("p", -24) + R"(
  store i64 %count, ptr %p
  call void @use(ptr %p)
  %x = load i64, ptr %p
  ret i64 %x
)",
           "declare void @use(ptr)");
  EXPECT_TRUE(L.split(objects({{-24, -16}})));
  L.Debug = &Debug;
  L.prints({"    uint64_t var_m18;\n", "    use(&var_m18);\n"});
  L.runs(R"(
    void use(void *p) { *(uint64_t *)p += 2; }
    int main(void) { return f(5) != 7; }
  )");
}

TEST(LLVMFrameRegions, ACalleesRecordHoldsWhatTheFunctionPutsInIt) {
  // The function touches the second field alone. The callee's parameter says
  // which object that is a part of.
  Locals Debug;
  Debug.takes("part", NdType::makePtr(part()));
  Lifted L("i64 @f(i64 %a)", at("p", -48) + at("q", -40) + R"(
  store i64 %a, ptr %q
  call void @use(ptr %p)
  %x = load i64, ptr %q
  ret i64 %x
)",
           "declare void @use(ptr)");
  EXPECT_TRUE(L.split(objects({{-48, -32}})));
  L.Debug = &Debug;
  L.Records["Part"] = kPart;
  L.prints(
      {"    Part var_m30;\n", "    var_m30.data = (void*)(uintptr_t)(a);\n"});
  L.runs(R"(
    void use(void *part) { ++*(char **)&((Part *)part)->data; }
    int main(void) { return f(5) != 6; }
  )");

  // What lies behind it is no part of it.
  Lifted Behind("i64 @f(i64 %a)",
                at("p", -48) + at("q", -40) + at("r", -24) +
                    R"(
  store i64 %a, ptr %q
  store i32 3, ptr %r
  call void @use(ptr %p)
  %x = load i64, ptr %q
  %y = load i32, ptr %r
  %wide = zext i32 %y to i64
  %sum = add i64 %x, %wide
  ret i64 %sum
)",
                "declare void @use(ptr)");
  EXPECT_TRUE(Behind.split(objects({{-48, -16}})));
  Behind.Debug = &Debug;
  Behind.Records["Part"] = kPart;
  EXPECT_EQ(Behind.members(), "Part var_m30; uint8_t var_m20[8]; "
                              "uint32_t var_m18; uint8_t var_m14[4];");

  // A move that begins before it writes a part of both.
  Lifted Across("i64 @f(i64 %a)",
                at("p", -56) + at("q", -48) + at("r", -40) +
                    R"(
  %low = zext i64 %a to i128
  %high = shl i128 %low, 64
  %both = or i128 %low, %high
  store i128 %both, ptr %p
  store i64 3, ptr %r
  call void @use(ptr %q)
  %all = load i128, ptr %p
  %down = lshr i128 %all, 64
  %x = trunc i128 %down to i64
  %y = load i64, ptr %r
  %sum = add i64 %x, %y
  ret i64 %sum
)",
                "declare void @use(ptr)");
  EXPECT_TRUE(Across.split(objects({{-56, -32}})));
  Across.Debug = &Debug;
  Across.Records["Part"] = kPart;
  EXPECT_EQ(Across.members(), "unsigned __int128 var_m38; "
                              "uint8_t var_m28[8];");
  Across.runs(R"(
    void use(void *part) { ++*(uint64_t *)part; ++((uint64_t *)part)[1]; }
    int main(void) { return f(5) != 6 + 4; }
  )");
}

TEST(LLVMFrameRegions, AnObjectEndsWithItsRegion) {
  // The debug information describes a larger object in the first bytes, that
  // of another scope. The function reads what lies behind them.
  Locals Debug;
  Debug.has("large", -40, triple("Large"));
  Lifted L("i64 @f(i64 %a)", at("p", -40) + at("q", -32) + R"(
  store i64 %a, ptr %q
  call void @use(ptr %p, ptr %q)
  %x = load i64, ptr %q
  ret i64 %x
)",
           "declare void @use(ptr, ptr)");
  EXPECT_TRUE(L.split(objects({{-40, -32}, {-32, -16}})));
  L.Debug = &Debug;
  L.Records["Large"] = "uint64_t x, y, z;";
  EXPECT_EQ(L.members(),
            "uint8_t var_m28[8]; uint64_t var_m20; uint8_t var_m18[8];");
}

TEST(LLVMFrameRegions, AnElementPrintsWhateverIsReadFirst) {
  Locals Debug;
  Debug.has("table", -48, NdType::makeArray(word(), 4, 32));
  Lifted L("i64 @f(i64 %a)", at("p", -48) + at("q", -40) + at("r", -16) + R"(
  store i64 %a, ptr %q
  store i64 3, ptr %r
  call void @use(ptr %p, ptr %r)
  %x = load i64, ptr %q
  ret i64 %x
)",
           "declare void @use(ptr, ptr)");
  EXPECT_TRUE(L.split(objects({{-48, 0}})));
  L.Debug = &Debug;
  EXPECT_EQ(L.members(), "uint64_t table[4]; uint64_t var_m10; "
                         "uint8_t var_m8[8];");
  L.prints({"    frame0.table[1] = a;\n",
            "    use(&frame0.table, &frame0.var_m10);\n"});
}

TEST(LLVMFrameRegions, ARecordNobodyDefinesIsItsBytes) {
  Locals Debug;
  Debug.has("whole", -48, triple("Whole"));
  Lifted L("i64 @f(i64 %a)", at("p", -48) + at("q", -40) + at("r", -16) + R"(
  store i64 %a, ptr %q
  store i64 3, ptr %r
  call void @use(ptr %p, ptr %r)
  %x = load i64, ptr %q
  ret i64 %x
)",
           "declare void @use(ptr, ptr)");
  EXPECT_TRUE(L.split(objects({{-48, 0}})));
  L.Debug = &Debug;
  L.DefinesRecords = false;
  EXPECT_EQ(L.members(), "uint8_t whole[24]; uint8_t var_m18[8]; "
                         "uint64_t var_m10; uint8_t var_m8[8];");
  L.runs(R"(
    void use(void *p, void *r) { ((uint64_t *)p)[1] += *(uint64_t *)r; }
    int main(void) { return f(5) != 8; }
  )");
}

TEST(LLVMFrameRegions, ARegisterThatHoldsAnAddressUsesNone) {
  // Before optimization each value of the stack pointer has a local. What
  // reads it uses the address, not the store that puts it there.
  const auto Printed = [](const std::string &More, const std::string &After) {
    Locals Debug;
    Debug.has("part", -48, part());
    Lifted L("i64 @f(i64 %a)", R"(
  %rsp = alloca i64
  %rsp1 = alloca i64
  store i64 %rsp_init, ptr %rsp
  %entered = load i64, ptr %rsp
  %moved = sub i64 %entered, 48
  store i64 %moved, ptr %rsp1
  %at = load i64, ptr %rsp1
  %p = inttoptr i64 %at to ptr
  store i64 %a, ptr %p
  call void @use(ptr %p)
  %held = load i64, ptr %p
)" + More + "  %all = add i64 %held, %more\n  ret i64 %all\n",
             "@kept = external global ptr\n"
             "declare void @use(ptr)\ndeclare i64 @look()");
    L.Debug = &Debug;
    L.Records["Part"] = kPart;
    L.runs(R"(
      void *kept;
      void use(void *part) {
        ((Part *)part)->length += 2;
        ((Part *)part)->data = part;
        kept = part;
      }
      uint64_t look(void) { return *(uint64_t *)kept; }
      int main(void) { return )" +
           After + "; }\n");
    return L.source();
  };
  const std::string Local = Printed("  %more = add i64 0, 1\n", "f(5) != 8");
  EXPECT_NE(Local.find("\n    Part part;\n"), std::string::npos) << Local;
  EXPECT_NE(Local.find("use(&part);"), std::string::npos) << Local;
  EXPECT_EQ(Local.find("frame0"), std::string::npos) << Local;
  // The entry's place holds no object, and here the function computes with it.
  const std::string Kept = Printed(R"(
  %own = ptrtoint ptr %p to i64
  %distance = sub i64 %entered, %own
  %more = mul i64 %distance, 2
)",
                                   "f(5) != 7 + 96");
  EXPECT_NE(Kept.find("} frame0;"), std::string::npos) << Kept;
  EXPECT_NE(Kept.find("use(&frame0.part);"), std::string::npos) << Kept;
  // Half of it, or the register as a place in memory, gives nobody an address
  // in the frame that could be seen where it is used.
  const std::string Half = Printed(R"(
  %copy = alloca i64
  store i64 %entered, ptr %copy
  %low = load i32, ptr %copy
  %own = ptrtoint ptr %p to i64
  %part = trunc i64 %own to i32
  %apart = sub i32 %low, %part
  %distance = zext i32 %apart to i64
  %more = mul i64 %distance, 2
)",
                                   "f(5) != 7 + 96");
  EXPECT_NE(Half.find("} frame0;"), std::string::npos) << Half;
  const std::string Lent = Printed(R"(
  %copy = alloca i64
  store i64 %entered, ptr %copy
  store ptr %copy, ptr @kept
  %seen = call i64 @look()
  %own = ptrtoint ptr %p to i64
  %distance = sub i64 %seen, %own
  %more = mul i64 %distance, 2
)",
                                   "f(5) != 7 + 96");
  EXPECT_NE(Lent.find("} frame0;"), std::string::npos) << Lent;
}

TEST(LLVMFrameRegions, ARecordWithoutATagIsItsBytes) {
  // `typedef struct { uint64_t first, second; } Pair;` names no struct that
  // the unit could declare a local of, an array or a parameter by.
  const TypeRef Pair =
      record("", 16, {{"first", 0, word()}, {"second", 8, word()}});
  const auto Compare = NdType::makePtr(
      NdType::makeFunc(NdType::makeInt(4), {NdType::makePtr(Pair)}));
  Locals Debug;
  Debug.has("pair", -56, Pair)
      .has("row", -40, NdType::makeArray(Pair, 2, 32))
      .has("compare", -8, Compare)
      .takes("pair", NdType::makePtr(Pair))
      .takes("row", NdType::makePtr(Pair))
      .takes("compare", NdType::makePtr(Compare));
  Lifted L("i64 @f(i64 %a, ptr %c)",
           at("p", -56) + at("q", -40) + at("r", -24) + at("s", -8) + R"(
  store i64 %a, ptr %p
  store i64 7, ptr %r
  store ptr %c, ptr %s
  call void @use(ptr %p, ptr %q, ptr %s)
  %first = load i64, ptr %p
  %third = load i64, ptr %r
  %sum = add i64 %first, %third
  ret i64 %sum
)",
           "declare void @use(ptr, ptr, ptr)");
  EXPECT_TRUE(L.split(objects({{-56, -40}, {-40, -8}, {-8, 0}})));
  L.Debug = &Debug;
  L.prints({"_Alignas(8) uint8_t pair[16];\n", "_Alignas(8) uint8_t row[32];\n",
            "    void* compare;\n"});
  L.runs(R"(
    void use(void *pair, void *row, void *compare) {
      *(uint64_t *)pair += ((uint64_t *)row)[2];
      ((uint64_t *)row)[2] = **(uint64_t **)compare;
    }
    int main(void) {
      uint64_t nine = 9;
      return f(5, &nine) != 5 + 7 + 9;
    }
  )");
}

TEST(LLVMFrameRegions, AnObjectReadAsANumberGivesItsBits) {
  // C computes with a member of a union or with the bits of a record, never
  // with the object as a whole.
  Locals Debug;
  Debug
      .has("word", -56,
           record("Word", 8,
                  {{"number", 0, NdType::makeFloat(8)}, {"bits", 0, word()}}))
      .has("halves", -40,
           record("Halves", 8, {{"low", 0, half()}, {"high", 4, half()}}, 4))
      .has("other", -24,
           record("Halves", 8, {{"low", 0, half()}, {"high", 4, half()}}, 4))
      .has("apart", -8,
           record("Apart", 8, {{"a", 0, half()}, {"b", 4, half()}}, 4));
  Lifted L("i64 @f(i64 %a, double %b)",
           at("p", -56) + at("q", -40) + at("r", -24) + at("s", -8) + R"(
  store double %b, ptr %p
  call void @use(ptr %p)
  %bits = load i64, ptr %p
  %number = load double, ptr %p
  store i64 %a, ptr %q
  call void @use(ptr %q)
  %both = load i64, ptr %q
  store i64 %both, ptr %r
  %again = load i64, ptr %q
  store i64 %again, ptr %s
  call void @use(ptr %r)
  call void @use(ptr %s)
  %more = load i64, ptr %r
  %most = load i64, ptr %s
  %whole = fptoui double %number to i64
  %x = xor i64 %bits, %whole
  %y = xor i64 %x, %more
  %z = add i64 %y, %most
  ret i64 %z
)",
           "declare void @use(ptr)");
  EXPECT_TRUE(L.split(objects({{-56, -48}, {-40, -32}, {-24, -16}, {-8, 0}})));
  L.Debug = &Debug;
  L.Records["Word"] = "union { double number; uint64_t bits; };";
  L.Records["Halves"] = "uint32_t low, high;";
  L.Records["Apart"] = "uint32_t a, b;";
  L.prints({"    word.number = b;\n", "word.bits", "word.number;\n",
            "halves = __builtin_bit_cast(Halves, (uint64_t)(a));\n",
            "    other = halves;\n", "    apart = *((Apart *)&halves);\n",
            "__builtin_bit_cast(uint64_t, other)",
            "__builtin_bit_cast(uint64_t, apart)"});
  L.runs(R"(
    void use(void *object) { ((uint32_t *)object)[0] += 1; }
    int main(void) {
      uint64_t bits = 0x4022000000000001;
      return f(0x500000006, 9.0) != ((bits ^ 9 ^ 0x500000008) + 0x500000008);
    }
  )");
}

TEST(LLVMFrameRegions, ATypeWithoutASpellingIsDeclaredAsC) {
  // C cannot write a function that takes a record without a tag, so that a
  // pointer to one leads to void.
  const TypeRef Pair =
      record("", 16, {{"first", 0, word()}, {"second", 8, word()}});
  const auto Compare = NdType::makePtr(
      NdType::makeFunc(NdType::makeInt(4), {NdType::makePtr(Pair)}));
  Locals Debug;
  Debug.has("table", -56, NdType::makeArray(Compare, 2, 16))
      .has("compare", -40, Compare)
      .has("turn", -24, NdType::makeComplex(8))
      .has("kept", -32, Compare)
      .takes("table", NdType::makePtr(Compare))
      .takes("compare", NdType::makePtr(Compare))
      .takes("turn", NdType::makePtr(NdType::makeComplex(8)));
  Lifted L("i64 @f(i64 %c, double %b)",
           at("p", -56) + at("p2", -48) + at("q", -40) + at("r", -24) +
               at("r2", -16) + at("s", -32) + R"(
  store i64 %c, ptr %p
  store i64 0, ptr %p2
  store i64 %c, ptr %q
  store i64 %c, ptr %s
  store double %b, ptr %r
  store double 2.0, ptr %r2
  call void @use(ptr %p, ptr %q, ptr %r)
  %second = load i64, ptr %p2
  %held = load i64, ptr %s
  %set = icmp eq i64 %second, %held
  %one = zext i1 %set to i64
  %real = load double, ptr %r
  %imaginary = load double, ptr %r2
  %number = fsub double %real, %imaginary
  %whole = fptoui double %number to i64
  %all = add i64 %whole, %one
  ret i64 %all
)",
           "declare void @use(ptr, ptr, ptr)");
  EXPECT_TRUE(L.split(objects({{-56, -40}, {-40, -24}, {-24, -8}})));
  L.Debug = &Debug;
  L.prints({"void* table[2];\n", "void* compare;\n", "double _Complex turn;\n",
            "void* kept;\n"});
  L.runs(R"(
    void use(void *table, void *compare, void *turn) {
      ((void **)table)[1] = *(void **)compare;
      ((double *)turn)[0] *= 2;
    }
    int main(void) { uint64_t word; return f((uintptr_t)&word, 9.0) != 17; }
  )");
}

TEST(LLVMFrameRegions, ARecordIsCopiedOnlyWhereItStillHoldsWhatWasRead) {
  // use() adds one to the record's first word.
  const auto Copies = [](TypeRef From, TypeRef To, const std::string &Copied,
                         const std::string &Kept) {
    const bool Wide = From->Size == 16;
    const std::string Bits = Wide ? "i128" : "i64";
    for (const bool Changes : {true, false}) {
      SCOPED_TRACE(Changes);
      Locals Debug;
      Debug.has("from", -56, From).has("to", -24, To);
      Lifted L("i64 @f(i64 %a)",
               at("p", -56) + at("q", -24) + "  store i64 %a, ptr %p\n" +
                   (Wide ? at("p2", -48) + "  store i64 0, ptr %p2\n" : "") +
                   "  call void @use(ptr %p)\n  %read = load " + Bits +
                   ", ptr %p, align 8\n" +
                   (Changes ? "  call void @use(ptr %p)\n" : "") + "  store " +
                   Bits + R"( %read, ptr %q, align 8
  call void @use(ptr %q)
  %one = load i64, ptr %p
  %two = load i64, ptr %q
  %x = mul i64 %one, 100
  %all = add i64 %x, %two
  ret i64 %all
)",
               "declare void @use(ptr)");
      const int64_t Size = From->Size;
      EXPECT_TRUE(L.split(objects({{-56, -56 + Size}, {-24, -24 + Size}})));
      L.Debug = &Debug;
      L.Records["Halves"] = "uint32_t low, high;";
      L.Records["Apart"] = "uint32_t a, b;";
      L.Records["Part"] = kPart;
      L.Records["Words"] = "uint64_t x, y;";
      const std::string Source = L.source();
      EXPECT_NE(Source.find(Changes ? Kept : Copied), std::string::npos)
          << Source;
      EXPECT_EQ(Source.find(Changes ? Copied : Kept), std::string::npos)
          << Source;
      L.runs(std::string(R"(
        void use(void *object) { *(uint64_t *)object += 1; }
        int main(void) { return f(5) != )") +
             (Changes ? "707" : "607") + "; }\n");
    }
  };
  const TypeRef Halves =
      record("Halves", 8, {{"low", 0, half()}, {"high", 4, half()}}, 4);
  const TypeRef Apart =
      record("Apart", 8, {{"a", 0, half()}, {"b", 4, half()}}, 4);
  const TypeRef Words =
      record("Words", 16, {{"x", 0, word()}, {"y", 8, word()}});
  Copies(Halves, Halves, "    to = from;\n",
         "    to = __builtin_bit_cast(Halves, ");
  Copies(Halves, Apart, "    to = *((Apart *)&from);\n",
         "    to = __builtin_bit_cast(Apart, ");
  Copies(part(), part(), "    to = from;\n",
         "    to = __builtin_bit_cast(Part, ");
  Copies(part(), Words, "    to = *((Words *)&from);\n",
         "    to = __builtin_bit_cast(Words, ");
}

TEST(LLVMFrameRegions, AWidenedReadIsNoCopyOfItsRecord) {
  // `movq xmm0, [from]; movups [to], xmm0` clears the second word. It does not
  // copy the one behind what it reads.
  Locals Debug;
  Debug.has("from", -56, part())
      .has("to", -24,
           record("Words", 16, {{"x", 0, word()}, {"y", 8, word()}}));
  Lifted L("i64 @f(i64 %a)",
           at("p", -56) + at("p2", -48) + at("q", -24) + at("q2", -16) + R"(
  store i64 %a, ptr %p
  store i64 7, ptr %p2
  call void @use(ptr %p)
  %read = load i64, ptr %p
  %wide = zext i64 %read to i128
  store i128 %wide, ptr %q, align 8
  call void @use(ptr %q)
  %x = load i64, ptr %q
  %y = load i64, ptr %q2
  %high = mul i64 %y, 100
  %all = add i64 %x, %high
  ret i64 %all
)",
           "declare void @use(ptr)");
  EXPECT_TRUE(L.split(objects({{-56, -40}, {-24, -8}})));
  L.Debug = &Debug;
  L.Records["Part"] = kPart;
  L.Records["Words"] = "uint64_t x, y;";
  L.runs(R"(
    void use(void *object) { *(uint64_t *)object += 1; }
    int main(void) { return f(5) != 7; }
  )");
}

TEST(LLVMFrameRegions, APartOfARecordIsNoCopyOfItAll) {
  // `movups` moves two of three words. The third is not the source's.
  Locals Debug;
  Debug.has("from", -56, triple("Triple")).has("to", -32, triple("Triple"));
  Lifted L("i64 @f(i64 %a)",
           at("p", -56) + at("p2", -48) + at("p3", -40) + at("q", -32) +
               at("q2", -24) + at("q3", -16) + R"(
  store i64 %a, ptr %p
  store i64 7, ptr %p2
  store i64 9, ptr %p3
  call void @use(ptr %p)
  store i64 4, ptr %q3
  %read = load i128, ptr %p, align 8
  store i128 %read, ptr %q, align 8
  call void @use(ptr %q)
  %x = load i64, ptr %q
  %y = load i64, ptr %q2
  %z = load i64, ptr %q3
  %tens = mul i64 %y, 10
  %hundreds = mul i64 %z, 100
  %sum = add i64 %x, %tens
  %all = add i64 %sum, %hundreds
  ret i64 %all
)",
           "declare void @use(ptr)");
  EXPECT_TRUE(L.split(objects({{-56, -32}, {-32, -8}})));
  L.Debug = &Debug;
  L.Records["Triple"] = "uint64_t x, y, z;";
  L.runs(R"(
    void use(void *object) { *(uint64_t *)object += 1; }
    int main(void) { return f(5) != 477; }
  )");
}

TEST(LLVMFrameRegions, AMemberWithoutATagIsStoredWhole) {
  // C names the type of the second member by the member alone.
  const std::vector<Field> Fields = {{"low", 0, half()}, {"high", 4, half()}};
  const TypeRef Holder = record("Holder", 24,
                                {{"part", 0, record("Halves", 8, Fields, 4)},
                                 {"other", 8, record("", 8, Fields, 4)},
                                 {"number", 16, word()}});
  Locals Debug;
  Debug.has("from", -56, Holder).has("to", -32, Holder);
  Lifted L("i64 @f(i64 %number)",
           at("p", -56) + at("p8", -48) + at("q", -32) + at("q8", -24) +
               at("q16", -16) + R"(
  call void @use(ptr %p)
  store i64 %number, ptr %q16
  %part = load i64, ptr %p, align 4
  store i64 %part, ptr %q8, align 4
  %other = load i64, ptr %p8, align 4
  store i64 %other, ptr %q, align 4
  call void @use(ptr %q)
  %more = add i64 %number, 1
  store i64 %more, ptr %p8, align 4
  %again = load i64, ptr %p8, align 4
  store i64 %again, ptr %q8, align 4
  call void @use(ptr %q)
  ret i64 0
)",
           "declare void @use(ptr)");
  EXPECT_TRUE(L.split(objects({{-56, -32}, {-32, -8}})));
  L.Debug = &Debug;
  L.Records["Halves"] = "uint32_t low, high;";
  L.Records["Holder"] = "Halves part; struct { uint32_t low, high; } other; "
                        "uint64_t number;";
  L.prints({"    to.other = *((__typeof__(to.other) *)&from.part);\n",
            "    to.part = *((Halves *)&from.other);\n",
            "    from.other = __builtin_bit_cast(__typeof__(from.other), "
            "(uint64_t)((number + 1)));\n",
            "    to.other = *((__typeof__(to.other) *)&from.other);\n"});
  L.runs(R"(
    static int calls;
    static int wrong;
    static void is(uint32_t low, uint32_t high, uint32_t x, uint32_t y) {
      wrong += low != x || high != y;
    }
    void use(void *p) {
      Holder *h = p;
      if (calls++ == 0)
        *h = (Holder){{1, 2}, {3, 4}, 5};
      else {
        is(h->part.low, h->part.high, 3, 4);
        is(h->other.low, h->other.high, calls == 2 ? 1 : 10, calls == 2 ? 2 : 9);
        is(h->number, h->number >> 32, 9, 9);
      }
    }
    int main(void) { return f(0x900000009) != 0 || calls != 3 || wrong; }
  )");
}

TEST(LLVMFrameRegions, APointerWithoutASpellingTakesAnAddress) {
  const TypeRef Compare = NdType::makePtr(
      NdType::makeFunc(NdType::makeInt(4),
                       {NdType::makePtr(record("", 8, {{"x", 0, word()}}))}));
  Locals Debug;
  Debug.has(
      "table", -40,
      record("Table", 16, {{"compare", 0, Compare}, {"count", 8, word()}}));
  Lifted L("i64 @f(i64 %a)", at("p", -40) + at("q", -32) + R"(
  store i64 %a, ptr %p
  store i64 2, ptr %q
  call void @use(ptr %p)
  %count = load i64, ptr %q
  ret i64 %count
)",
           "declare void @use(ptr)");
  EXPECT_TRUE(L.split(objects({{-40, -24}})));
  L.Debug = &Debug;
  L.Records["Table"] = "int (*compare)(void *); uint64_t count;";
  L.prints(
      {"    table.compare = (__typeof__(table.compare))(uintptr_t)(a);\n"});
  L.runs(R"(
    static int less(void *p) { return *(int *)p; }
    void use(void *p) {
      int five = 5;
      ((Table *)p)->count += ((Table *)p)->compare(&five);
    }
    int main(void) { return f((uintptr_t)less) != 7; }
  )");
}

TEST(LLVMFrameRegions, ALibraryRoutineTakesARecordOfAnotherType) {
  // Either the local or what the debug information says the routine takes is
  // of a type without a tag.
  const std::vector<Field> Fields = {{"seconds", 0, word()},
                                     {"micros", 8, word()}};
  const TypeRef Tagless = record("", 16, Fields);
  const TypeRef Clock = record("Clock", 16, Fields);
  const auto Passes = [](const TypeRef &Local, const TypeRef &Declared,
                         const char *Argument) {
    Locals Debug;
    Debug.has("now", -40, Local)
        .takes("now", NdType::makePtr(Declared))
        .takes("zone", address());
    Lifted L("i64 @f(i64 %a)", at("p", -40) + at("q", -32) + R"(
  store i64 %a, ptr %p
  store i64 %a, ptr %q
  %failed = call i32 @gettimeofday(ptr %p, ptr null)
  %seconds = load i64, ptr %p
  %micros = load i64, ptr %q
  %later = icmp ugt i64 %seconds, %a
  %part = icmp ult i64 %micros, 1000000
  %both = and i1 %later, %part
  %all = zext i1 %both to i64
  ret i64 %all
)",
             "declare i32 @gettimeofday(ptr, ptr)");
    EXPECT_TRUE(L.split(objects({{-40, -24}})));
    L.Debug = &Debug;
    rewrite_source::setOriginalVA(*L.Module->getFunction("gettimeofday"),
                                  0x2000);
    L.Records["Clock"] = "uint64_t seconds, micros;";
    L.prints({Argument});
    L.runs("\nint main(void) { return f(1000) != 1; }\n");
  };
  Passes(Tagless, Clock, "gettimeofday((void *)&now, ");
  Passes(Clock, Tagless, "gettimeofday((void *)&now, ");
  Passes(Tagless, Tagless, "gettimeofday((void *)&now, ");
}

TEST(LLVMFrameRegions, AnEnumerationIsANumber) {
  Locals Debug;
  auto State = NdType::makeNamedRecord("State", 4);
  State->IsEnum = true;
  Debug.has("state", -8, State);
  Lifted L("i32 @f(i32 %s)", at("p", -8) + R"(
  store i32 %s, ptr %p
  call void @use(ptr %p)
  %state = load i32, ptr %p
  %more = mul i32 %state, 3
  ret i32 %more
)",
           "declare void @use(ptr)");
  EXPECT_TRUE(L.split(objects({{-8, -4}})));
  L.Debug = &Debug;
  L.Enumerations["State"] = "Off, On, Broken = 9";
  L.prints({"    State state;\n", "    state = s;\n"});
  const std::string Source = L.source();
  EXPECT_EQ(Source.find("__builtin_bit_cast"), std::string::npos) << Source;
  L.runs(R"(
    void use(void *state) { *(uint32_t *)state += 1; }
    int main(void) { return f(1) != 6; }
  )");
}

TEST(LLVMFrameRegions, AnEnumerationBehindAPointerIsNoRecord) {
  struct Signature : NullDebugContext {
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      if (Address != 0x1000)
        return std::nullopt;
      auto State = NdType::makeNamedRecord("State", 4);
      State->IsEnum = true;
      FunctionSym Function;
      Function.Addr = Address;
      Function.Name = "f";
      Function.ReturnType = NdType::makeInt(4, false);
      Function.Params = {{"state", NdType::makePtr(State)}};
      return Function;
    }
    bool hasInfo() const override { return true; }
  } Debug;
  Lifted L("i32 @f(ptr %state)", "store i32 1, ptr %state\nret i32 0\n");
  L.Debug = &Debug;
  L.Enumerations["State"] = "Off, On";
  L.prints({"typedef enum State State;\n", "f(State* state)"});
  EXPECT_EQ(L.source().find("struct State"), std::string::npos) << L.source();
  L.runs(R"(
    int main(void) {
      State state = Off;
      return f(&state) != 0 || state != On;
    }
  )");
}

/// f's C with \p Debug, whose callee gets the address of -48 and which also
/// does \p Body, has each of \p Texts and runs with \p After. The object's
/// region goes on to \p End.
void besideAnObject(Locals &Debug, const std::string &Body,
                    std::initializer_list<const char *> Texts,
                    const std::string &After, int64_t End = 0) {
  Lifted L("i64 @f(i64 %a, i32 %b)",
           at("p", -48) + at("q", -40) + at("r", -32) + at("s", -28) +
               at("t", -24) + at("u", -16) + Body,
           "declare void @use(ptr)\ndeclare void @more(ptr)");
  EXPECT_TRUE(L.split(objects({{-48, End}})));
  L.Debug = &Debug;
  L.Records["Part"] = kPart;
  L.Records["Triple"] = "uint64_t x, y, z;";
  L.Records["Small"] = "uint32_t a, b, c;";
  L.prints(Texts);
  L.runs(After);
}

TEST(LLVMFrameRegions, WhatLiesBesideAnObjectIsALocalToo) {
  // The debug information describes the object alone. The region goes on to
  // the end of the frame.
  Locals Debug;
  Debug.has("known", -48, part());
  besideAnObject(Debug, R"(
  store volatile i64 %a, ptr %r
  store volatile i32 %b, ptr %t
  store volatile i128 7, ptr %u
  store i64 5, ptr %p
  call void @use(ptr %p)
  %x = load volatile i64, ptr %r
  %y = load volatile i32, ptr %t
  %z = load volatile i128, ptr %u
  %v = load i64, ptr %p
  %yy = zext i32 %y to i64
  %zz = trunc i128 %z to i64
  %xy = add i64 %x, %yy
  %xz = add i64 %xy, %zz
  %xv = add i64 %xz, %v
  ret i64 %xv
)",
                 {"    Part known;\n", "    uint64_t var_m20;\n",
                  "    uint32_t var_m18;\n", "    unsigned __int128 var_m10;\n",
                  "    use(&known);\n"},
                 R"(
    void use(void *p) { ((Part *)p)->length += 1; }
    int main(void) { return f(100, 20) != 100 + 20 + 7 + 6; }
  )");
}

TEST(LLVMFrameRegions, BytesLeftOpenBehindAnObjectAreOfALargerOne) {
  // A temporary the debug information does not tell of takes turns with the
  // object it describes: the callee fills all that lies up to the next word.
  const auto Printed = [](const std::string &Next, const std::string &Type,
                          uint64_t Words,
                          std::optional<TypeRef> Described = std::nullopt) {
    Locals Debug;
    Debug.has("known", -48, part());
    if (Described)
      Debug.has("next", std::stoi(Next), *Described);
    Lifted L("i64 @f(i64 %a)",
             at("p", -48) + at("next", std::stoi(Next)) + "  store volatile " +
                 Type + " 7, ptr %next, align 4" + R"(
  store i64 %a, ptr %p
  call void @use(ptr %p)
  %x = load i64, ptr %p
  %y = load volatile )" +
                 Type + ", ptr %next, align 4\n" +
                 (Type == "i64" ? "  %wide = add i64 %y, 0\n"
                                : "  %wide = zext " + Type + " %y to i64\n") +
                 "  %sum = add i64 %x, %wide\n  ret i64 %sum\n",
             "declare void @use(ptr)");
    EXPECT_TRUE(L.split(objects({{-48, 0}})));
    L.Debug = &Debug;
    L.Records["Part"] = kPart;
    L.Records["Triple"] = "uint64_t x, y, z;";
    L.runs("void use(void *p) {\n"
           "  for (int i = 0; i < " +
           std::to_string(Words) +
           "; ++i)\n    ((uint64_t *)p)[i] += i ? 1000 : 1;\n}\n"
           "int main(void) { return f(5) != 13; }\n");
    return L.source().find("} frame0;") == std::string::npos;
  };
  EXPECT_TRUE(Printed("-32", "i64", 2));
  // Another word would have found its place there.
  EXPECT_FALSE(Printed("-24", "i64", 3));
  EXPECT_FALSE(Printed("-16", "i64", 4));
  EXPECT_FALSE(Printed("-28", "i32", 2));
  // This one could not have.
  EXPECT_TRUE(Printed("-32", "i32", 2));
  // One the debug information describes tells how it is aligned. Compilers
  // align an array or a record to as much as the stack, and one of unknown
  // type may be such.
  EXPECT_FALSE(Printed("-28", "i32", 2, half()));
  EXPECT_TRUE(Printed("-24", "i64", 2, NdType::makeArray(word(), 3, 24)));
  EXPECT_TRUE(Printed("-24", "i64", 2, triple("Triple")));
  EXPECT_TRUE(Printed("-24", "i64", 2, TypeRef()));
}

TEST(LLVMFrameRegions, TheAddressPastAnObjectKeepsWhatLiesThere) {
  // The function tells how far its callee came by the address of the word
  // behind the object, or hands that on for the end.
  const auto Printed = [](bool Compares, const std::string &After,
                          bool Named = false) {
    Locals Debug;
    Debug.has("known", -48, part());
    const std::string Ends = Compares ? R"(
  %next = call ptr @skip(ptr %p)
  %same = icmp eq ptr %next, %r
)"
                                      : R"(
  %same = call i1 @ends(ptr %p, ptr %r)
)";
    Lifted L("i64 @f(i64 %a)",
             at("p", -48) + at("r", -32) +
                 "  store i64 %a, ptr %p\n  store volatile i64 9, ptr %r\n" +
                 Ends + R"(
  %x = load volatile i64, ptr %r
  %y = load volatile i64, ptr %p
  %z = select i1 %same, i64 %x, i64 0
  %sum = add i64 %y, %z
  ret i64 %sum
)",
             "declare ptr @skip(ptr)\ndeclare i1 @ends(ptr, ptr)");
    if (Named)
      L.Edits[-32] = {"mine", word()};
    else
      EXPECT_TRUE(L.split(objects({{-48, 0}})));
    L.Debug = &Debug;
    L.Records["Part"] = kPart;
    L.runs(After + "int main(void) { return f(5) != 14; }\n");
    return L.source();
  };
  // That is so whether or not an analyst says what the word is.
  for (const bool Named : {false, true}) {
    const std::string Compared = Printed(
        true, "void *skip(void *p) { return (uint8_t *)p + sizeof(Part); }\n",
        Named);
    EXPECT_NE(Compared.find("        Part known;\n"), std::string::npos)
        << Compared;
    EXPECT_EQ(Compared.find("        uint64_t mine;\n") != std::string::npos,
              Named)
        << Compared;
  }
  const std::string Handed = Printed(
      false,
      "uint8_t ends(void *p, void *end) { return (Part *)p + 1 == end; }\n");
  EXPECT_NE(Handed.find("        Part known;\n"), std::string::npos) << Handed;

  // Where the address leads to no object at all, only the callee knows of
  // which it is the end.
  Locals Debug;
  Debug.has("known", -48, part());
  Lifted L("i64 @f(i64 %a)", at("p", -48) + at("r", -32) + at("u", -24) + R"(
  store i64 %a, ptr %p
  store volatile i64 9, ptr %r
  %next = call ptr @skip(ptr %p)
  %same = icmp eq ptr %next, %u
  %x = load volatile i64, ptr %r
  %y = load volatile i64, ptr %p
  %z = select i1 %same, i64 %x, i64 0
  %sum = add i64 %y, %z
  ret i64 %sum
)",
           "declare ptr @skip(ptr)");
  EXPECT_TRUE(L.split(objects({{-48, -16}})));
  L.Debug = &Debug;
  L.Records["Part"] = kPart;
  L.prints({"        Part known;\n"});
  L.runs("void *skip(void *p) { return (uint8_t *)p + 24; }\n"
         "int main(void) { return f(5) != 14; }\n");
}

TEST(LLVMFrameRegions, AnUpdateInPlaceHandsNoAddressOn) {
  Locals Debug;
  Debug.has("known", -48, part());
  Lifted L("i64 @f(i64 %a, i32 %b)",
           at("p", -48) + at("r", -32) + at("t", -24) + R"(
  call void @llvm.lifetime.start.p0(ptr %frame)
  store volatile i64 %a, ptr %r
  store volatile i32 %b, ptr %t
  store i64 5, ptr %p
  call void @use(ptr %p)
  %x = atomicrmw add ptr %r, i64 3 seq_cst
  %pair = cmpxchg ptr %t, i32 20, i32 6 seq_cst seq_cst
  %y = extractvalue { i32, i1 } %pair, 0
  %u = load volatile i64, ptr %r
  %v = load i64, ptr %p
  %yy = zext i32 %y to i64
  %xy = add i64 %x, %yy
  %xu = add i64 %xy, %u
  %xv = add i64 %xu, %v
  ret i64 %xv
)",
           "declare void @use(ptr)\n"
           "declare void @llvm.lifetime.start.p0(ptr)");
  L.Debug = &Debug;
  L.Records["Part"] = kPart;
  L.prints({"    Part known;\n", "    uint64_t var_m20;\n",
            "    uint32_t var_m18;\n"});
  L.runs(R"(
    void use(void *p) { ((Part *)p)->length += 1; }
    int main(void) { return f(100, 20) != 100 + 20 + 103 + 6; }
  )");
}

TEST(LLVMFrameRegions, ALocalIsAsAlignedAsItsType) {
  // The original's frame has the object where a wide access is aligned. C puts
  // a local anywhere its type allows.
  const auto Asks = [](const std::string &Source) {
    unsigned Packed = 0;
    for (size_t At = Source.find("packed"); At != std::string::npos;
         At = Source.find("packed", At + 1))
      ++Packed;
    return Packed;
  };
  const auto Relies = [&](TypeRef Type, Arch TheArch = Arch::X64,
                          bool Defines = true) {
    Locals Debug;
    Debug.has("known", -56, std::move(Type));
    Lifted L("i64 @f(i64 %a)", at("p", -40) + at("q", -56) + R"(
  %wide = zext i64 %a to i128
  store volatile i128 %wide, ptr %p, align 16
  store volatile i64 5, ptr %q
  %x = load volatile i128, ptr %p, align 16
  %y = load volatile i64, ptr %q
  %low = trunc i128 %x to i64
  %sum = add i64 %low, %y
  ret i64 %sum
)");
    L.Debug = &Debug;
    L.TheArch = TheArch;
    L.DefinesRecords = Defines;
    L.Records["Pairs"] = "uint64_t cells[6];";
    L.runs("\nint main(void) { return f(7) != 12; }\n");
    const std::string Source = L.source();
    EXPECT_EQ(Source.find("frame0"), std::string::npos) << Source;
    // Both accesses or none.
    const unsigned Packed = Asks(Source);
    EXPECT_NE(Packed, 1u) << Source;
    return !Packed;
  };
  const TypeRef Cells = NdType::makeArray(word(), 6, 48),
                Pairs = record("Pairs", 48, {{"cells", 0, Cells}}),
                Hidden = NdType::makeNamedRecord("Hidden", 48);
  EXPECT_FALSE(Relies(Pairs));
  // x86-64 aligns a long array by itself, and a record whose alignment nobody
  // states is declared with the stack's.
  EXPECT_TRUE(Relies(Cells));
  EXPECT_FALSE(Relies(Cells, Arch::AArch64));
  EXPECT_TRUE(Relies(Hidden, Arch::X64, /*Defines=*/false));

  // The whole frame is as aligned as the original's, whatever its objects ask
  // for.
  Locals Debug;
  Debug.has("known", -56, Pairs);
  Lifted Whole("i64 @f(i64 %a)", at("p", -40) + at("q", -56) + at("r", -8) + R"(
  %wide = zext i64 %a to i128
  store volatile i128 %wide, ptr %p, align 16
  store volatile i64 5, ptr %q
  call void @use(ptr %r)
  %x = load volatile i128, ptr %p, align 16
  %y = load volatile i64, ptr %q
  %low = trunc i128 %x to i64
  %sum = add i64 %low, %y
  ret i64 %sum
)",
               "declare void @use(ptr)");
  Whole.Debug = &Debug;
  Whole.Records["Pairs"] = "uint64_t cells[6];";
  EXPECT_NE(Whole.source().find("} frame0;"), std::string::npos);
  EXPECT_EQ(Asks(Whole.source()), 0u) << Whole.source();
  Whole.runs("\nvoid use(void *p) {}\nint main(void) { return f(7) != 12; }\n");

  // Memory that is not the function's is as aligned as the original relies on.
  for (const unsigned Alignment : {8, 16}) {
    const std::string At = ", ptr %p, align " + std::to_string(Alignment);
    Lifted L("i64 @f(ptr %p)", "  %x = load volatile i128" + At +
                                   "\n  %y = add i128 %x, 1\n"
                                   "  store volatile i128 %y" +
                                   At +
                                   "\n  %low = trunc i128 %x to i64\n"
                                   "  ret i64 %low\n");
    const std::string Source = L.source();
    EXPECT_EQ(Asks(Source), Alignment == 16 ? 0u : 2u) << Source;
    L.runs("_Alignas(16) uint64_t words[4] = {0, 5, 7};\n"
           "int main(void) {\n"
           "  return f(words + " +
           std::to_string(16 / Alignment - 1) +
           ") != " + (Alignment == 16 ? "0" : "5") + ";\n}\n");
  }
}

TEST(LLVMFrameRegions, AWideAccessAsksNoAlignmentItsObjectLacks) {
  // Two words of a record of three, and two in the middle of an array.
  for (const TypeRef &Type :
       {triple("Triple"), NdType::makeArray(word(), 5, 40)}) {
    const bool Array = Type->Kind == NdTypeKind::Array;
    Locals Debug;
    Debug.has("known", -48, Type);
    Lifted L("i64 @f(i64 %a)", at("p", Array ? -40 : -48) + at("q", -48) + R"(
  store i64 %a, ptr %q
  store i128 0, ptr %p, align 8
  call void @use(ptr %q)
  %x = load i64, ptr %q
  ret i64 %x
)",
             "declare void @use(ptr)");
    EXPECT_TRUE(L.split(objects({{-48, Array ? -8 : -24}})));
    L.Debug = &Debug;
    L.Records["Triple"] = "uint64_t x, y, z;";
    const std::string Source = L.source();
    EXPECT_EQ(Source.find("frame0"), std::string::npos) << Source;
    EXPECT_EQ(Source.find("*(unsigned __int128 *)"), std::string::npos)
        << Source;
    L.runs(std::string("void use(void *p) { ((uint64_t *)p)[0] += "
                       "((uint64_t *)p)[1] + 1; }\n"
                       "int main(void) { return f(5) != ") +
           (Array ? "6" : "1") + "; }\n");
  }
}

TEST(LLVMFrameRegions, AnObjectIsWholeWhicheverPartAnAccessTakesFirst) {
  // Four elements at a time go in and out, and others by themselves.
  Locals Debug;
  Debug.has("cells", -56, NdType::makeArray(half(), 8, 32));
  Lifted L("i32 @f(i32 %a)", at("p", -56) + at("r", -36) + at("s", -28) + R"(
  store i128 3, ptr %p, align 16
  store volatile i32 %a, ptr %r
  store volatile i32 7, ptr %s
  %x = load volatile i32, ptr %r
  %y = load volatile i32, ptr %s
  %four = load i128, ptr %p, align 16
  %first = trunc i128 %four to i32
  %product = mul i32 %x, %y
  %sum = add i32 %product, %first
  ret i32 %sum
)");
  L.Debug = &Debug;
  L.prints({"    uint32_t cells[8];\n", "*(unsigned __int128 *)&cells"});
  L.runs("\nint main(void) { return f(5) != 38; }\n");

  // Also where nothing takes another part.
  Lifted Wide("i32 @f(i32 %a)", at("p", -56) + R"(
  %wide = zext i32 %a to i128
  store volatile i128 %wide, ptr %p, align 16
  %four = load volatile i128, ptr %p, align 16
  %first = trunc i128 %four to i32
  ret i32 %first
)");
  Wide.Debug = &Debug;
  Wide.prints({"    uint32_t cells[8];\n"});
  Wide.runs("\nint main(void) { return f(5) != 5; }\n");

  // The analyst can say that one of them is a variable. The others are not
  // its bytes.
  Lifted Edited("i32 @f(i32 %a)", at("p", -56) + at("r", -36) + R"(
  store volatile i32 7, ptr %p
  store volatile i32 %a, ptr %r
  %x = load volatile i32, ptr %r
  %y = load volatile i32, ptr %p
  %product = mul i32 %x, %y
  ret i32 %product
)");
  Edited.Debug = &Debug;
  Edited.Edits[-56] = {"first", half()};
  Edited.prints({"    uint32_t first;\n", "    uint32_t var_m24;\n"});
  Edited.runs("\nint main(void) { return f(5) != 35; }\n");
}

TEST(LLVMFrameRegions, AReadPrintsBeforeTheWriteThatFollowsIt) {
  const auto Runs = [](const std::string &Reads, const char *Text,
                       int Expected) {
    Locals Debug;
    Debug.has("first", -56, word());
    Debug.has("second", -48, word());
    Lifted L("i64 @f(i64 %a)", at("p", -56) + at("q", -48) + R"(
  store volatile i64 %a, ptr %p
  store volatile i64 5, ptr %q
  %x = load i64, ptr %q
)" + Reads + R"(
  store volatile i64 %first, ptr %q
  %r = load volatile i64, ptr %q
  %both = add i64 %second, %r
  %all = add i64 %both, %third
  ret i64 %all
)");
    L.Debug = &Debug;
    L.prints({"    uint64_t first;\n", "    uint64_t second;\n", Text});
    L.runs("\nint main(void) { return f(3) != " + std::to_string(Expected) +
           "; }\n");
  };
  // The sum has several users and yet no statement of its own: each prints
  // it. Some do so behind the store to the bytes it read.
  Runs(R"(
  %sum = add i64 %x, %a
  %first = mul i64 %sum, 3
  %second = xor i64 %sum, 7
  %third = shl i64 %sum, 1
)",
       " = second;\n", 24 + 15 + 16);
  // So has one of its users.
  Runs(R"(
  %sum = add i64 %x, %a
  %odd = xor i64 %sum, 7
  %first = mul i64 %odd, 3
  %second = add i64 %odd, 1
  %third = shl i64 %sum, 1
)",
       " = second;\n", 45 + 16 + 16);
  // A value with a statement of its own is read there.
  Runs(R"(
  %sum = lshr i64 %x, 1
  %first = mul i64 %sum, 3
  %second = xor i64 %sum, 7
  %third = shl i64 %sum, 1
)",
       " = (uint64_t)(second) >> 1;\n", 6 + 5 + 4);
}

TEST(LLVMFrameRegions, AnAnalystsVariablesAreLocalsBesideOthers) {
  const auto Printed =
      [](TypeRef Known, std::map<int64_t, CEmitterOptions::FrameVariable> Edits,
         std::initializer_list<const char *> Texts) {
        Locals Debug;
        Debug.has("known", -48, std::move(Known));
        Lifted L("i64 @f(i64 %a)",
                 at("p", -48) + at("s", -40) + at("q", -24) + at("r", -16) + R"(
  store i64 1, ptr %p
  store i64 4, ptr %s
  store i64 %a, ptr %q
  store i64 3, ptr %r
  call void @use(ptr %p)
  %x = load volatile i64, ptr %p
  %w = load volatile i64, ptr %s
  %y = load volatile i64, ptr %q
  %z = load volatile i64, ptr %r
  %xy = mul i64 %x, %y
  %wz = mul i64 %w, %z
  %sum = add i64 %xy, %wz
  ret i64 %sum
)",
                 "declare void @use(ptr)");
        L.Debug = &Debug;
        L.Records["Triple"] = "uint64_t x, y, z;";
        L.Edits = std::move(Edits);
        L.prints(Texts);
        L.runs(R"(
      void use(void *p) { *(uint64_t *)p += 1; }
      int main(void) { return f(5) != 2 * 5 + 4 * 3; }
    )");
      };
  // One of them is what a callee gets.
  Printed(word(),
          {{-16, {"count", word()}}, {-48, {"mine", NdType::makeInt(8, true)}}},
          {"    uint64_t count;\n", "    int64_t mine;\n",
           "    uint64_t var_m18;\n", "    uint64_t var_m28;\n",
           "    use(&mine);\n"});
  // It has as many bytes as the callee reaches.
  Printed(triple("Triple"), {{-48, {"mine", word()}}},
          {"    Triple mine;\n", "    use(&mine);\n"});
  // It is a part of that.
  Printed(triple("Triple"), {{-40, {"inner", word()}}},
          {"        uint64_t inner;\n", "    } frame0;\n"});
}

TEST(LLVMFrameRegions, WhatSharesItsBytesKeepsTheFrame) {
  // Two accesses to one word, of which neither is all there is.
  Locals Debug;
  Debug.has("known", -48, part());
  besideAnObject(Debug, R"(
  store volatile i64 %a, ptr %r
  store volatile i32 %b, ptr %s
  store i64 5, ptr %p
  call void @use(ptr %p)
  %x = load volatile i64, ptr %r
  %v = load i64, ptr %p
  %xv = add i64 %x, %v
  ret i64 %xv
)",
                 {"        Part known;\n", "    use(&frame0.known);\n"}, R"(
    void use(void *p) { ((Part *)p)->length += 1; }
    int main(void) { return f(100, 2) != 0x200000000 + 100 + 6; }
  )");
  // A pointer to one of two words, wherever they are.
  besideAnObject(Debug, R"(
  store i64 5, ptr %p
  store i64 %a, ptr %r
  store i64 2, ptr %u
  %first = icmp eq i32 %b, 0
  %either = select i1 %first, ptr %r, ptr %u
  call void @use(ptr %p)
  store i64 9, ptr %either
  %x = load i64, ptr %r
  %y = load i64, ptr %u
  %v = load i64, ptr %p
  %xy = mul i64 %x, %y
  %sum = add i64 %xy, %v
  ret i64 %sum
)",
                 {"        Part known;\n", "    use(&frame0.known);\n"}, R"(
    void use(void *p) { ((Part *)p)->length += 1; }
    int main(void) { return f(100, 2) != 900 + 6 || f(100, 0) != 18 + 6; }
  )");
  // One that moves the end of an object with what lies behind it, whether a
  // callee gets the object or only the debug information knows it.
  Locals Small;
  Small.has("small", -40,
            record("Small", 12,
                   {{"a", 0, half()}, {"b", 4, half()}, {"c", 8, half()}}, 4));
  const std::string Merged = R"(
  store i64 %a, ptr %q
  store i64 34359738375, ptr %r
  call void @use(ptr %q)
  %x = load i32, ptr %r
  %y = load i32, ptr %s
  %xy = mul i32 %x, %y
  %sum = add i32 %xy, %b
  %wide = zext i32 %sum to i64
  ret i64 %wide
)";
  besideAnObject(Small, Merged,
                 {"        Small small;\n", "    use(&frame0.small);\n"}, R"(
    void use(void *p) { ((Small *)p)->c += 1; }
    int main(void) { return f(100, 2) != 8 * 8 + 2; }
  )");
  Small.has("known", -48, word());
  besideAnObject(Small, R"(
  store i64 5, ptr %p
  store volatile i64 34359738375, ptr %r
  call void @use(ptr %p)
  %x = load volatile i32, ptr %r
  %y = load volatile i32, ptr %s
  %xy = mul i32 %x, %y
  %wide = zext i32 %xy to i64
  %v = load i64, ptr %p
  %sum = add i64 %wide, %v
  ret i64 %sum
)",
                 {"        Small small;\n", "    use(&frame0.known);\n"}, R"(
    void use(void *p) { *(uint64_t *)p += 1; }
    int main(void) { return f(100, 2) != 7 * 8 + 6; }
  )");
}

TEST(LLVMFrameRegions, ACalleesObjectHoldsWhatOtherScopesKeepInIt) {
  // Both views of the bytes are right, each in its scope. An access does not
  // tell which it is made for.
  Locals Debug;
  Debug.has("known", -48, triple("Triple")).has("inner", -40, word());
  const std::string Both = R"(
  store i64 %a, ptr %q
  call void @use(ptr %p)
  %x = load i64, ptr %q
  ret i64 %x
)";
  const char *Runs = R"(
    void use(void *p) { ((uint64_t *)p)[1] += 1; }
    int main(void) { return f(5, 0) != 6; }
  )";
  besideAnObject(Debug, Both, {"    Triple known;\n", "    known.y = a;\n"},
                 Runs, /*End=*/-16);
  // Two callees get one each.
  besideAnObject(Debug, "  call void @more(ptr %q)\n" + Both,
                 {"    } frame0;\n", "    more(&frame0.inner);\n"},
                 std::string("void more(void *p) {}\n") + Runs);
}

TEST(LLVMFrameRegions, AnAnalystsVariableTakesPrecedenceOverACalleesRecord) {
  Locals Debug;
  Debug.takes("part", NdType::makePtr(part()));
  Lifted L("i64 @f(i64 %a)", at("p", -40) + at("q", -32) + R"(
  store i64 %a, ptr %p
  store i64 2, ptr %q
  call void @use(ptr %p)
  %x = load i64, ptr %q
  ret i64 %x
)",
           "declare void @use(ptr)");
  EXPECT_TRUE(L.split(objects({{-40, -16}})));
  L.Debug = &Debug;
  L.Records["Part"] = kPart;
  EXPECT_EQ(L.members(), "Part var_m28; uint8_t var_m18[8];");
  L.Edits[-32] = {"mine", word()};
  EXPECT_EQ(L.members(),
            "uint64_t var_m28; uint64_t mine; uint8_t var_m18[8];");
}

TEST(LLVMFrameRegions, OneObjectOfAFrameIsNotTheFrame) {
  // The third word of the first object lies as far from its start as a stack
  // argument does from the entry stack pointer.
  Locals Debug;
  Debug.has("fifth", 8, word());
  Lifted L("i64 @f(i64 %a)", at("p", -56) + at("q", -48) + at("r", -40) + R"(
  store volatile i64 %a, ptr %p
  store volatile i64 2, ptr %q
  store volatile i64 3, ptr %r
  %v = load volatile i128, ptr %p, align 8
  %high = lshr i128 %v, 64
  %x = trunc i128 %high to i64
  %y = load volatile i64, ptr %r
  %sum = add i64 %x, %y
  ret i64 %sum
)");
  EXPECT_TRUE(L.split(objects({{-56, -24}, {-16, -8}})));
  EXPECT_EQ(L.allocations(), "var_m38:[16 x i8]/16@-56 var_m28:i64/8@-40");
  L.Debug = &Debug;
  EXPECT_EQ(L.source().find("fifth"), std::string::npos) << L.source();
  L.runs("\nint main(void) { return f(1) != 5; }\n");
}

TEST(LLVMFrameRegions, AFieldOfAMemberPrintsByName) {
  // The object goes on past the record, so the frame stays one.
  Locals Debug;
  Debug.has("whole", -48,
            record("Whole", 40,
                   {{"count", 0, half()},
                    {"flags", 4, half()},
                    {"parts", 8, NdType::makeArray(word(), 2, 16)},
                    {"next", 24, address()},
                    {"ratio", 32, NdType::makeFloat(8)}}));
  Lifted L("i64 @f(i64 %a, i32 %b)",
           at("count", -48) + at("flags", -44) + at("first", -40) +
               at("second", -32) + at("next", -24) + at("ratio", -16) +
               at("more", -8) + R"(
  store i32 %b, ptr %count
  store i32 2, ptr %flags
  store i64 %a, ptr %first
  store i64 5, ptr %second
  store i64 %a, ptr %next
  store i64 4607182418800017408, ptr %ratio
  store i64 7, ptr %more
  call void @use(ptr %count, ptr %second, ptr %more)
  %n = load i32, ptr %count
  %wide = zext i32 %n to i64
  %other = load i64, ptr %second
  %left = load i64, ptr %next
  %bits = load i64, ptr %ratio
  %x = add i64 %wide, %other
  %y = add i64 %x, %left
  %z = add i64 %y, %bits
  ret i64 %z
)",
           "declare void @use(ptr, ptr, ptr)");
  EXPECT_TRUE(L.split(objects({{-48, 0}})));
  L.Debug = &Debug;
  L.Records["Whole"] = "uint32_t count, flags; uint64_t parts[2]; void *next; "
                       "double ratio;";
  EXPECT_EQ(L.members(), "uint8_t gap0[8]; Whole whole; uint64_t var_m8;");
  const std::string Source = L.source();
  for (const char *Text :
       {"frame0.whole.count = b;", "frame0.whole.flags = 2;",
        "frame0.whole.parts[0] = a;", "frame0.whole.parts[1] = 5;",
        "frame0.whole.next = (void*)(uintptr_t)(a);",
        // C would convert a number of the same bits.
        "frame0.whole.ratio = 1.0;", "*(uint64_t *)&frame0.whole.ratio",
        "use(&frame0.whole, &frame0.whole.parts[1], &frame0.var_m8);"})
    EXPECT_NE(Source.find(Text), std::string::npos) << Text << '\n' << Source;
  L.runs(R"(
    void use(void *first, void *second, void *more) {
      Whole *whole = first;
      whole->count += whole->flags;
      *(uint64_t *)second += *(uint64_t *)more;
      whole->next = (char *)whole->next + (whole->ratio == 1.0);
      whole->ratio = 0;
    }
    int main(void) { return f(1000, 30) != 32 + 12 + 1001; }
  )");
}

TEST(LLVMFrameRegions, AnAddressInAMemberIsThatOfTheObjectThere) {
  // Not that of the first field the object has.
  const auto Printed = [](const std::string &Name, TypeRef Type,
                          const std::string &Definition,
                          std::initializer_list<const char *> Texts) {
    Locals Debug;
    Debug.has("all", -56, std::move(Type));
    Lifted L("i64 @f(i64 %a)",
             at("first", -56) + at("second", -32) + at("last", -16) + R"(
  store i64 %a, ptr %first
  store i64 2, ptr %second
  store i64 3, ptr %last
  call void @use(ptr %first, ptr %second, ptr %last)
  %x = load i64, ptr %first
  %y = load i64, ptr %second
  %z = load i64, ptr %last
  %xy = add i64 %x, %y
  %xyz = add i64 %xy, %z
  ret i64 %xyz
)",
             "declare void @use(ptr, ptr, ptr)");
    EXPECT_TRUE(L.split(objects({{-56, 0}})));
    L.Debug = &Debug;
    L.Records["Part"] = kPart;
    if (!Name.empty())
      L.Records[Name] = Definition;
    const std::string Source = L.source();
    for (const char *Text : Texts)
      EXPECT_NE(Source.find(Text), std::string::npos) << Text << '\n' << Source;
    L.runs(R"(
      void use(void *first, void *second, void *last) {
        *(uint64_t *)first += 10;
        *(uint64_t *)second *= 10;
        *(uint64_t *)last += *(uint64_t *)first;
      }
      int main(void) { return f(5) != 15 + 20 + 18; }
    )");
  };
  Printed("Whole",
          record("Whole", 56,
                 {{"first", 0, word()},
                  {"parts", 8, NdType::makeArray(part(), 2, 32)},
                  {"last", 40, part()}}),
          "uint64_t first; struct Part parts[2], last;",
          {"frame0.all.first = a;", "frame0.all.parts[1].length = 2;",
           "frame0.all.last.length = 3;",
           "use(&frame0.all, &frame0.all.parts[1], &frame0.all.last);"});
  // A part begins in the middle of the first element here.
  Printed("Row",
          NdType::makeArray(
              record("Row", 24, {{"count", 0, word()}, {"part", 8, part()}}), 2,
              48),
          "uint64_t count; struct Part part;",
          {"frame0.all[0].count = a;", "frame0.all[1].count = 2;",
           "frame0.all[1].part.data = (void*)(uintptr_t)(3);",
           "use(&frame0.all, &frame0.all[1], &frame0.all[1].part.data);"});
}

TEST(LLVMFrameRegions, AnAccessNamesTheFieldThatHoldsItAsItIs) {
  // Of the fields that share their bytes the one the function reads, and none
  // whose size nobody states.
  Locals Debug;
  Debug.has(
      "held", -48,
      record("Holder", 32,
             {{"cell", 0,
               record("Cell", 32,
                      {{"number", 0, NdType::makeFloat(8)},
                       {"bits", 0, word()},
                       {"count", 8, word()},
                       {"next", 8, address()},
                       {"open", 16, NdType::makeInt(0, false)},
                       {"rest", 24, NdType::makeNamedRecord("Blob", 8)}})}}));
  Lifted L("i64 @f(i64 %a)",
           at("p", -48) + at("q", -40) + at("r", -32) + at("t", -24) +
               at("s", -16) + R"(
  store i64 %a, ptr %p
  store i64 5, ptr %q
  store i64 9, ptr %r
  store i64 4, ptr %t
  store i64 7, ptr %s
  call void @use(ptr %p, ptr %s)
  %bits = load i64, ptr %p
  ret i64 %bits
)",
           "declare void @use(ptr, ptr)");
  EXPECT_TRUE(L.split(objects({{-48, -8}})));
  L.Debug = &Debug;
  L.Records["Blob"] = "char bytes[8];";
  L.Records["Cell"] = "union { double number; uint64_t bits; }; "
                      "union { uint64_t count; void *next; }; uint64_t open; "
                      "struct Blob rest;";
  L.Records["Holder"] = "struct Cell cell;";
  const std::string Source = L.source();
  for (const char *Text :
       {"frame0.held.cell.bits = a;", "frame0.held.cell.count = 5;",
        "*(uint64_t *)(uintptr_t)(&frame0.held.cell.open) = 9;",
        "*(uint64_t *)(uintptr_t)(&frame0.held.cell.rest) = 4;"})
    EXPECT_NE(Source.find(Text), std::string::npos) << Text << '\n' << Source;
  L.runs(R"(
    void use(void *held, void *more) {
      const uint64_t *words = held;
      ((Holder *)held)->cell.number =
          (double)(words[1] + words[2] + words[3] + *(uint64_t *)more);
    }
    int main(void) { return f(1) != 0x4039000000000000; }
  )");
}

TEST(LLVMFrameRegions, ARecordMemberIsWhatItsAccessesAre) {
  // The callee's parameter names the fields of what the function reads and
  // writes there, as long as they are fields of it.
  const auto Members = [](const std::string &Body, Locals &Debug,
                          const std::string &Passed = "ptr %p",
                          bool Defined = true, int64_t End = -24) {
    const bool Two = Passed.find(',') != std::string::npos;
    Lifted L("i64 @f(i64 %a)",
             at("p", -48) + at("q", -40) + at("mid", -44) + at("late", -36) +
                 at("next", -32) + "  store i64 %a, ptr %next\n" + Body +
                 "  call void @use(" + Passed + ")\n  ret i64 %a\n",
             Two ? "declare void @use(ptr, ptr)" : "declare void @use(ptr)");
    EXPECT_TRUE(L.split(objects({{-48, End}})));
    L.Debug = &Debug;
    L.Records["Part"] = kPart;
    L.DefinesRecords = Defined;
    return L.members();
  };
  Locals Debug;
  Debug.takes("part", NdType::makePtr(part()));
  const std::string Next = " uint8_t var_m20[8];";
  EXPECT_EQ(Members("  store i64 1, ptr %p\n", Debug), "Part var_m30;" + Next);
  // Moved as a whole, or untouched.
  EXPECT_EQ(Members("  store i128 1, ptr %p, align 8\n", Debug),
            "Part var_m30;" + Next);
  EXPECT_EQ(Members("", Debug), "Part var_m30;" + Next);
  // Half of one field, and half of each.
  EXPECT_EQ(Members("  store i32 1, ptr %mid\n", Debug),
            "uint64_t var_m30; uint8_t var_m28[8];" + Next);
  EXPECT_EQ(Members("  store i64 1, ptr %mid, align 4\n", Debug),
            "uint64_t var_m30; uint8_t var_m28[4]; uint8_t var_m24[4];" + Next);
  // The debug information describes a local in the same bytes.
  Locals Described;
  Described.takes("part", NdType::makePtr(part()))
      .has("local", -40, NdType::makeInt(8, false));
  EXPECT_EQ(
      Members("  store i64 1, ptr %p\n  store i64 2, ptr %q\n", Described),
      "uint64_t var_m30; uint64_t local;" + Next);
  // The unit does not define the record.
  EXPECT_EQ(Members("  store i64 1, ptr %p\n", Debug, "ptr %p", false),
            "uint64_t var_m30; uint8_t var_m28[8];" + Next);
  // No part lies at an odd place, or goes on past the object.
  EXPECT_EQ(Members("", Debug, "ptr %mid"), "uint8_t frame0[24];");
  EXPECT_EQ(Members("", Debug, "ptr %next"),
            "uint8_t gap0[16]; uint64_t var_m20;");
  const auto Takes = [](TypeRef First, TypeRef Second = nullptr) {
    Locals Known;
    Known.takes("first", NdType::makePtr(std::move(First)));
    if (Second)
      Known.takes("second", NdType::makePtr(std::move(Second)));
    return Known;
  };
  // Another record holds only a part of a word the function moves, or all of
  // it.
  Locals Pair =
      Takes(record("Pair", 8, {{"low", 0, half()}, {"high", 4, half()}}, 4));
  EXPECT_EQ(Members("  store i64 1, ptr %mid, align 4\n", Pair, "ptr %q"),
            "uint8_t frame0[32];");
  EXPECT_EQ(Members("  store i64 1, ptr %late, align 4\n", Pair, "ptr %q"),
            "uint8_t gap0[16]; uint64_t var_m28; uint8_t var_m20[8];");
  EXPECT_EQ(Members("  store i64 1, ptr %q\n", Pair, "ptr %q"),
            "uint8_t gap0[16]; Pair var_m28;" + Next);
  // Two fields move at once.
  Locals Triple = Takes(record(
      "Triple", 24, {{"x", 0, word()}, {"y", 8, word()}, {"z", 16, word()}}));
  EXPECT_EQ(
      Members("  store i128 1, ptr %q, align 8\n", Triple, "ptr %p", true, -16),
      "uint8_t gap0[8]; Triple var_m30; uint8_t var_m18[8];");
  // Of two records at one place the one that says more, and of two that share
  // bytes the outer one, unless it has no room.
  const TypeRef Head = record("Head", 8, {{"length", 0, word()}});
  Locals Richer = Takes(Head, part()), Richest = Takes(part(), Head);
  for (Locals *Known : {&Richer, &Richest})
    EXPECT_EQ(Members("", *Known, "ptr %p, ptr %p"), "Part var_m30;" + Next);
  Locals Inner = Takes(
      part(), record("Sized", 24, {{"size", 0, word()}, {"part", 8, part()}}));
  EXPECT_EQ(Members("", Inner, "ptr %q, ptr %p"),
            "uint8_t gap0[8]; Sized var_m30;");
  Locals Larger = Takes(
      record("Large", 40, {{"size", 0, word()}, {"part", 8, part()}}), part());
  EXPECT_EQ(Members("", Larger, "ptr %p, ptr %q"),
            "uint8_t gap0[8]; uint64_t var_m30; Part var_m28;");
  // The part lies elsewhere.
  Locals Elsewhere = Takes(part(), NdType::makeVoid());
  EXPECT_EQ(Members("  %other = alloca [16 x i8], align 8\n", Elsewhere,
                    "ptr %other, ptr %p"),
            "uint64_t var_m30; uint8_t var_m28[8];" + Next);
}

TEST(LLVMFrameRegions, NoTwoMembersShareAName) {
  const auto Members = [&](Locals Debug, const std::string &Passed) {
    Lifted L("i64 @f(i64 %a)",
             at("p", -40) + at("q", -24) + at("r", -16) + R"(
  store i64 %a, ptr %p
  store i64 1, ptr %q
  store i64 3, ptr %r
  call void @use(ptr )" +
                 Passed +
                 R"()
  %x = load i64, ptr %p
  %y = load i64, ptr %q
  %sum = add i64 %x, %y
  ret i64 %sum
)",
             "declare void @use(ptr)");
    EXPECT_TRUE(L.split(objects({{-40, -8}})));
    L.Debug = &Debug;
    L.runs(R"(
      void use(void *p) { *(uint64_t *)p += 10; }
      int main(void) { return f(5) != 5 + 1 + )" +
           std::string(Passed == "%q" ? "10" : "0") + "; }\n");
    return L.members();
  };
  // The debug information calls the first as the second is called by its
  // place.
  Locals Debug;
  Debug.has("var_m18", -40, word());
  EXPECT_EQ(Members(Debug, "%r"),
            "uint64_t var_m18_; uint8_t gap8[8]; uint8_t var_m18[8]; "
            "uint64_t var_m10;");
  EXPECT_EQ(Members(Debug, "%q"),
            "uint64_t var_m18_; uint8_t gap8[8]; uint64_t var_m18; "
            "uint8_t var_m10[8];");
  // One that is called by its own place is that.
  Locals Own;
  Own.has("var_m18", -24, word());
  EXPECT_EQ(Members(Own, "%q"),
            "uint8_t var_m28[8]; uint8_t gap8[8]; uint64_t var_m18; "
            "uint8_t var_m10[8];");
  // One that is called as the unused bytes behind it are.
  Locals Unused;
  Unused.has("gap8", -40, word());
  EXPECT_EQ(Members(Unused, "%q"),
            "uint64_t gap8; uint8_t gap8_[8]; uint64_t var_m18; "
            "uint8_t var_m10[8];");
  // Two scopes have a variable of the name.
  Locals Scopes;
  Scopes.has("value", -40, word()).has("value", -24, word());
  EXPECT_EQ(Members(Scopes, "%q"),
            "uint64_t value; uint8_t gap8[8]; uint64_t var_m18; "
            "uint8_t var_m10[8];");
}

TEST(LLVMFrameRegions, AVariableIsCalledApartFromWhatTheCodeNames) {
  // Its own names, a parameter, a function f calls, two objects f uses and a
  // word of C are not to be had.
  Locals Debug;
  Debug.has("count", -48, word())
      .has("use", -40, word())
      .has("total", -32, word())
      .has("table", -24, word())
      .has("register", -16, word())
      .has("other", -8, word());
  const auto Prints = [&](FrameObjects Objects, const std::string &Passed,
                          std::initializer_list<const char *> Texts) {
    Lifted L("i64 @f(i64 %count)",
             at("a", -48) + at("b", -40) + at("c", -32) + at("d", -24) +
                 at("e", -16) + at("g", -8) + R"(
  store volatile i64 %count, ptr %a
  store volatile i64 2, ptr %b
  %total = load i64, ptr @total
  store volatile i64 %total, ptr %c
  %row = getelementptr i64, ptr @table, i64 %count
  %element = load i64, ptr %row
  store volatile i64 %element, ptr %d
  store volatile i64 5, ptr %e
  store volatile i64 6, ptr %g
  call void @use(ptr )" +
                 Passed + R"()
  %x = load volatile i64, ptr %a
  %y = load volatile i64, ptr %b
  %z = load volatile i64, ptr %c
  %u = load volatile i64, ptr %d
  %v = load volatile i64, ptr %e
  %w = load volatile i64, ptr %g
  %xy = add i64 %x, %y
  %xz = add i64 %xy, %z
  %xu = add i64 %xz, %u
  %xv = add i64 %xu, %v
  %xw = add i64 %xv, %w
  ret i64 %xw
)",
             "@total = external global i64\n"
             "@table = external constant [4 x i64]\n"
             "declare void @use(ptr)");
    EXPECT_TRUE(L.split(Objects));
    L.Debug = &Debug;
    L.prints(Texts);
    L.runs(R"(
      const uint64_t table[4] = {10, 11, 12, 13};
      uint64_t total = 1000;
      void use(void *p) {
        if (p)
          *(uint64_t *)p += 100;
      }
      int main(void) { return f(1) != 1 + 2 + 1000 + 11 + 5 + 6 + )" +
           std::string(Passed == "null" ? "0" : "100") + "; }\n");
  };
  const FrameObjects Six = objects(
      {{-48, -40}, {-40, -32}, {-32, -24}, {-24, -16}, {-16, -8}, {-8, 0}});
  for (const char *Passed : {"null", "%b"})
    Prints(Six, Passed,
           {"    uint64_t count_;\n", "    uint64_t use_;\n",
            "    uint64_t total_;\n", "    uint64_t table_;\n",
            "    uint64_t nd_register;\n", "    uint64_t other;\n",
            "    count_ = count;\n", "    use_ = 2;\n"});
  // A member of the frame's record is called as the local would be.
  Prints(objects({{-48, 0}}), "%b",
         {"        uint8_t gap0[8];\n"
          "        uint64_t count_;\n"
          "        uint64_t use_;\n"
          "        uint64_t total_;\n"
          "        uint64_t table_;\n"
          "        uint64_t nd_register;\n"
          "        uint64_t other;\n"
          "    } frame0;\n",
          "    frame0.count_ = count;\n", "    use(&frame0.use_);\n"});
}

TEST(LLVMFrameRegions, AnObjectWithoutANameIsApartFromTheParameters) {
  // A parameter has the name the object's place would give it.
  const auto Printed = [](FrameObjects Objects, const std::string &Passed) {
    Lifted L("i64 @f(i64 %var_m10)", at("p", -40) + at("q", -16) + R"(
  store i64 1, ptr %p
  store volatile i64 %var_m10, ptr %q
  call void @use(ptr )" + Passed + R"()
  %x = load volatile i64, ptr %q
  %y = load i64, ptr %p
  %sum = add i64 %x, %y
  ret i64 %sum
)",
             "declare void @use(ptr)");
    EXPECT_TRUE(L.split(Objects));
    L.runs(R"(
      void use(void *p) { *(uint64_t *)p += 1; }
      int main(void) { return f(5) != 7; }
    )");
    return L.source();
  };
  const std::string Alone = Printed(objects({{-40, -32}, {-16, -8}}), "%p"),
                    Member = Printed(objects({{-40, 0}}), "%q");
  EXPECT_NE(Alone.find("    uint64_t var_m10_;\n"), std::string::npos) << Alone;
  EXPECT_NE(Alone.find("    var_m10_ = var_m10;\n"), std::string::npos)
      << Alone;
  EXPECT_NE(Member.find("    frame0.var_m10_ = var_m10;\n"), std::string::npos)
      << Member;
}

TEST(LLVMFrameRegions, AVariableAndAValueShareNoName) {
  // What the function's calls return is called call0, call1 and so on.
  Locals Debug;
  Debug.has("call0", -40, word()).has("call1", -16, word());
  Lifted L("i64 @f(i64 %a)", at("p", -40) + at("q", -16) + R"(
  %r = call i64 @next()
  store i64 %a, ptr %p
  store volatile i64 %r, ptr %q
  call void @use(ptr %p)
  %s = call i64 @next()
  %x = load volatile i64, ptr %q
  %y = load i64, ptr %p
  %xy = mul i64 %x, %y
  %rs = mul i64 %r, %s
  %sum = add i64 %xy, %rs
  ret i64 %sum
)",
           "declare void @use(ptr)\ndeclare i64 @next()");
  EXPECT_TRUE(L.split(objects({{-40, -32}, {-16, -8}})));
  L.Debug = &Debug;
  L.prints({"    uint64_t call0;\n", "    uint64_t call1;\n"});
  L.runs(R"(
    uint64_t next(void) { static uint64_t last = 2; return ++last; }
    void use(void *p) { *(uint64_t *)p += 1; }
    int main(void) { return f(10) != 3 * 11 + 3 * 4; }
  )");
}

TEST(LLVMFrameRegions, OneOfTwoAlikeIsCalledByItsPlace) {
  // Neither leaves the function, so each has an allocation.
  Locals Debug;
  Debug.has("value", -40, word()).has("value", -16, word());
  Lifted L("i64 @f(i64 %a)", at("p", -40) + at("q", -16) + R"(
  store volatile i64 %a, ptr %p
  store volatile i64 3, ptr %q
  %x = load volatile i64, ptr %p
  %y = load volatile i64, ptr %q
  %sum = mul i64 %x, %y
  ret i64 %sum
)");
  EXPECT_TRUE(L.split(objects({{-40, -32}, {-16, -8}})));
  L.Debug = &Debug;
  L.prints({"    uint64_t value;\n", "    uint64_t var_m10;\n"});
  L.runs("\nint main(void) { return f(5) != 15; }\n");
}

TEST(LLVMFrameRegions, ARecordReadLateHasItsFields) {
  Locals Debug;
  Debug.Later = part();
  Debug.has("known", -40, NdType::makeNamedRecord("Part", 16));
  Lifted L("i64 @f(i64 %a)", at("p", -40) + at("q", -32) + R"(
  store i64 %a, ptr %p
  store i64 1, ptr %q
  call void @use(ptr %p)
  %x = load i64, ptr %p
  ret i64 %x
)",
           "declare void @use(ptr)");
  EXPECT_TRUE(L.split(objects({{-40, -24}})));
  L.Debug = &Debug;
  L.Records["Part"] = kPart;
  L.prints({"    Part known;\n", "    known.length = a;\n",
            "    known.data = (void*)(uintptr_t)(1);\n"});
}

TEST(LLVMFrameRegions, AVariableIsCalledApartFromTheImagesObjects) {
  // A routine LLVM names in its own way, an object the function only uses at a
  // distance, and two of the image that nothing declares in the module: one
  // the function before f has printed, and one it has not.
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::ELF;
  Image.Bits = Bitness::Bits64;
  Segment Data;
  Data.VA = 0x3000;
  Data.Data.assign(64, 0);
  Data.Size = Data.FileSz = Data.Data.size();
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Image.Segments.push_back(Data);
  for (const auto &[Name, At] :
       {std::pair("shown", 0x3000), {"unshown", 0x3010}}) {
    Symbol Object;
    Object.Name = Name;
    Object.Addr = At;
    Object.Size = 8;
    Image.Symbols.push_back(Object);
  }
  Locals Debug;
  Debug.has("memset", -56, word())
      .has("table", -48, word())
      .has("shown", -40, word())
      .has("unshown", -32, word())
      .has("free", -24, word());
  const std::string Reads = "  %first = load volatile i64, ptr inttoptr (i64 "
                            "12288 to ptr)\n";
  Lifted L("i64 @f(ptr %into)",
           at("a", -56) + at("b", -48) + at("c", -40) + at("d", -32) +
               at("e", -24) + R"(
  store volatile i64 1, ptr %a
  store volatile i64 2, ptr %b
  store volatile i64 3, ptr %c
  store volatile i64 4, ptr %d
  store volatile i64 5, ptr %e
  call void @llvm.memset.p0.i64(ptr %into, i8 1, i64 64, i1 false)
  %row = load volatile i64, ptr getelementptr (i8, ptr @table, i64 8)
)" + Reads + R"(
  %second = load volatile i64, ptr inttoptr (i64 12304 to ptr)
  %la = load volatile i64, ptr %a
  %lb = load volatile i64, ptr %b
  %lc = load volatile i64, ptr %c
  %ld = load volatile i64, ptr %d
  %le = load volatile i64, ptr %e
  %ab = add i64 %la, %lb
  %cd = add i64 %lc, %ld
  %abcd = add i64 %ab, %cd
  %all = add i64 %abcd, %le
  %x = add i64 %row, %first
  %y = add i64 %x, %second
  %sum = add i64 %all, %y
  ret i64 %sum
)",
           "@table = external global [4 x i64]\n"
           "declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)\n"
           "define i64 @before() {\n" +
               Reads + "  ret i64 %first\n}\n");
  EXPECT_TRUE(L.split(
      objects({{-56, -48}, {-48, -40}, {-40, -32}, {-32, -24}, {-24, -16}})));
  L.Debug = &Debug;
  L.Image = &Image;
  L.prints({"    uint64_t memset_;\n", "    uint64_t table_;\n",
            "    uint64_t shown_;\n", "    uint64_t unshown_;\n",
            "    uint64_t free;\n"});
}

TEST(LLVMFrameRegions, EachFunctionHasItsOwnNames) {
  // What the first function calls is no name of the second's.
  Locals Debug;
  Debug.has("helper", -16, word());
  const std::string Body = at("q", -16) + R"(
  store volatile i64 %a, ptr %q
  %x = load volatile i64, ptr %q
  ret i64 %x
)";
  Lifted L("i64 @f(i64 %a)", Body,
           R"(
declare void @helper()
define i64 @before(i64 %a) {
  %helper = alloca i64
  store volatile i64 %a, ptr %helper
  call void @helper()
  ret i64 %a
}
)");
  EXPECT_TRUE(L.split(objects({{-16, -8}})));
  L.Debug = &Debug;
  L.prints({"    uint64_t helper;\n"});
}

TEST(LLVMFrameRegions, AMemberHoldsNoMoreThanItsBytes) {
  // Both variables are set at once.
  Locals Debug;
  Debug.has("low", -40, half()).has("high", -36, half());
  Lifted L("i32 @f(i64 %a)", at("p", -40) + at("q", -36) + R"(
  %x = load volatile i32, ptr %p
  store i64 %a, ptr %p
  call void @use(ptr %q)
  %y = load i32, ptr %p
  %z = load i32, ptr %q
  %sum = add i32 %y, %z
  ret i32 %sum
)",
           "declare void @use(ptr)");
  EXPECT_TRUE(L.split(objects({{-40, -24}})));
  L.Debug = &Debug;
  EXPECT_EQ(L.members(), "uint32_t low; uint32_t high; uint8_t var_m20[8];");
  L.prints({"    *(uint64_t *)(uintptr_t)(&frame0.low) = a;\n"});
  L.runs(R"(
    void use(void *p) { *(uint32_t *)p += 1; }
    int main(void) { return f(0x300000004) != 8; }
  )");
}

TEST(LLVMFrameRegions, AVariableOfUnknownTypeIsWhatItsAccessesAre) {
  Locals Debug;
  Debug.has("count", -40, nullptr).has("limit", -24, nullptr);
  const auto Members = [&](FrameObjects Objects) {
    Lifted L("i32 @f(i32 %a)", at("p", -40) + at("q", -36) + at("r", -24) + R"(
  store i32 %a, ptr %p
  store i32 2, ptr %q
  store i32 3, ptr %r
  call void @use(ptr %p)
  %x = load i32, ptr %p
  %y = load i32, ptr %q
  %z = load volatile i32, ptr %r
  %xy = mul i32 %x, %y
  %xz = add i32 %xy, %z
  ret i32 %xz
)",
             "declare void @use(ptr)");
    EXPECT_TRUE(L.split(Objects));
    L.Debug = &Debug;
    L.prints({" uint32_t limit;\n"});
    L.runs(R"(
      void use(void *p) { *(uint32_t *)p += 1; }
      int main(void) { return f(5) != 6 * 2 + 3; }
    )");
    return L.members();
  };
  EXPECT_EQ(Members(objects({{-40, -32}, {-24, -16}})),
            "uint32_t count; uint32_t var_m24;");
  EXPECT_EQ(Members(objects({{-40, -8}})),
            "uint32_t count; uint32_t var_m24; uint8_t var_m20[8]; "
            "uint32_t limit; uint8_t var_m14[12];");
}

TEST(LLVMFrameRegions, ABoundedRecordBeginsWithItsFirstMember) {
  // Two words a call clears at once, wherever they lie in the frame.
  const auto Printed = [](int64_t First, const std::string &Word) {
    const int64_t Bytes = Word == "i64" ? 8 : 4;
    Lifted L("i64 @f(" + Word + " %a)",
             at("p", First) + at("q", First + Bytes) + "  store " + Word +
                 " %a, ptr %q, align 4\n"
                 "  call void @llvm.memset.p0.i64(ptr %p, i8 0, i64 " +
                 std::to_string(2 * Bytes) + ", i1 false)\n  store " + Word +
                 " %a, ptr %q, align 4\n  %x = load " + Word +
                 ", ptr %p, align 4\n  %y = load " + Word +
                 ", ptr %q, align 4\n  %sum = add " + Word + " %x, %y\n" +
                 (Bytes == 8 ? "  ret i64 %sum\n"
                             : "  %wide = zext i32 %sum to i64\n"
                               "  ret i64 %wide\n"),
             "declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)");
    L.prints({"memset(((uint8_t *)&frame0 + 0), 0, "});
    L.runs("\nint main(void) { return f(77) != 77; }\n");
    return L.members();
  };
  EXPECT_EQ(Printed(-12, "i32"), "uint32_t var_mC; uint32_t var_m8;");
  EXPECT_EQ(Printed(-20, "i64"), "uint64_t var_m14; uint64_t var_mC;");
  // Another word lies apart from them.
  Lifted L("i64 @f(i64 %a)", at("p", -36) + at("q", -28) + at("r", -12) + R"(
  store i64 %a, ptr %r, align 4
  store i64 %a, ptr %q, align 4
  call void @llvm.memset.p0.i64(ptr %p, i8 0, i64 16, i1 false)
  store i64 7, ptr %q, align 4
  %x = load i64, ptr %p, align 4
  %y = load i64, ptr %q, align 4
  %z = load i64, ptr %r, align 4
  %xy = add i64 %x, %y
  %sum = add i64 %xy, %z
  ret i64 %sum
)",
           "declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)");
  EXPECT_EQ(L.members(), "uint64_t var_m24; uint64_t var_m1C; "
                         "uint8_t gap10[8]; uint64_t var_mC;");
  L.runs("\nint main(void) { return f(77) != 84; }\n");
}

TEST(LLVMFrameRegions, ALocalsFieldHoldsAnAccessAsItIs) {
  // The function moves the bits of a floating field.
  Locals Debug;
  Debug.has("pair", -40,
            record("Pair", 16,
                   {{"count", 0, word()}, {"ratio", 8, NdType::makeFloat(8)}}));
  Lifted L("i64 @f(i64 %a)", at("p", -40) + at("q", -32) + R"(
  store i64 %a, ptr %p
  store i64 4607182418800017408, ptr %q
  call void @use(ptr %p)
  %x = load i64, ptr %p
  %y = load i64, ptr %q
  %sum = add i64 %x, %y
  ret i64 %sum
)",
           "declare void @use(ptr)");
  EXPECT_TRUE(L.split(objects({{-40, -24}})));
  L.Debug = &Debug;
  L.Records["Pair"] = "uint64_t count; double ratio;";
  L.prints({"    Pair pair;\n", "    pair.count = a;\n",
            "    pair.ratio = 1.0;\n",
            "    return (pair.count + *(uint64_t *)&pair.ratio);\n"});
  L.runs(R"(
    void use(void *p) { ((Pair *)p)->count += ((Pair *)p)->ratio == 1.0; }
    int main(void) { return f(6) != 7 + 0x3FF0000000000000; }
  )");
}

TEST(LLVMFrameRegions, ScalarReplacementLeavesAValueItsName) {
  Lifted L("i64 @f(i64 %a, i64 %b)", R"(
  %frame.sroa.0 = alloca i64
  %frame.sroa.4.sroa.5 = alloca i64
  store volatile i64 %a, ptr %frame.sroa.0
  store volatile i64 %b, ptr %frame.sroa.4.sroa.5
  %frame.sroa.0.0.count = load volatile i64, ptr %frame.sroa.0
  %frame.sroa.4.sroa.5.8.frame.sroa.4.16.total = load volatile i64, ptr %frame.sroa.4.sroa.5
  %frame.sroa.0.0. = load volatile i64, ptr %frame.sroa.0
  %x = mul i64 %frame.sroa.0.0.count, %frame.sroa.0.0.count
  %y = mul i64 %frame.sroa.4.sroa.5.8.frame.sroa.4.16.total, %frame.sroa.4.sroa.5.8.frame.sroa.4.16.total
  %z = mul i64 %frame.sroa.0.0., %frame.sroa.0.0.
  %xy = add i64 %x, %y
  %xyz = add i64 %xy, %z
  ret i64 %xyz
)");
  const std::string Source = L.source();
  for (const char *Name : {"count0", "total1", "frame_sroa_0_0_2"})
    EXPECT_NE(Source.find("uint64_t " + std::string(Name) + ";"),
              std::string::npos)
        << Source;
}

TEST(LLVMFrameRegions, NothingComesBetweenACallAndItsMark) {
  Lifted L("void @f(i64 %a) personality ptr @__C_specific_handler",
           at("p", -16) + R"(
  store i64 %a, ptr %p
  call void @llvm.sideeffect() [ "neverd.call"(i64 1) ]
  invoke void @use(ptr %p) to label %out unwind label %pad
pad:
  %switch = catchswitch within none [label %handler] unwind to caller
handler:
  %entered = catchpad within %switch [ptr null]
  catchret from %entered to label %out
out:
  ret void
)",
           "declare i32 @__C_specific_handler(...)\n"
           "declare void @use(ptr)\ndeclare void @llvm.sideeffect()");
  EXPECT_TRUE(L.split(objects({{-24, 0}})));
  EXPECT_EQ(L.allocations(), "frame:[24 x i8]/8{-24,0@0}");
  for (const llvm::Instruction &I : llvm::instructions(*L.F))
    if (llvm::isa<llvm::InvokeInst>(I)) {
      const auto *Before =
          llvm::dyn_cast_or_null<llvm::IntrinsicInst>(I.getPrevNode());
      ASSERT_TRUE(Before) << L.text();
      EXPECT_EQ(Before->getIntrinsicID(), llvm::Intrinsic::sideeffect);
    }
}

} // namespace
