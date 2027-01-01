#include "CSourceText.h"
#include "NeverDLiftFixture.h"

#include "neverd/decode/Decoder.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/support/BinaryEncoding.h"

class AArch64_MTE : public NeverDLiftTest {
protected:
  void expectPairedClangSyntax(const fs::path &CFile,
                               const std::string &Source) {
    auto syntax = checkHighCClangSyntax(
        CFile, {"-target", "aarch64-none-elf", "-ffreestanding",
                "-march=armv8.5-a+memtag", "-std=gnu11"});
    EXPECT_EQ(syntax.exitCode, 0) << syntax.err << "\n" << Source;
  }
};

static fs::path testObj() { return fs::path(TEST_OBJ_DIR) / "test_mte_a64.o"; }

static std::string functionIR(const std::string &IR, const std::string &Name) {
  auto NamePos = IR.find("@" + Name + "(");
  if (NamePos == std::string::npos)
    return {};
  auto Begin = IR.rfind("define ", NamePos);
  auto End = IR.find("\n}", NamePos);
  if (Begin == std::string::npos || End == std::string::npos)
    return {};
  return IR.substr(Begin, End + 2 - Begin);
}

TEST_F(AArch64_MTE, StgAndLdgUseArchitecturalLLVMIntrinsics) {
  auto r = liftToLLVMIR(testObj());
  ASSERT_EQ(r.exitCode, 0) << r.err;
  auto F = functionIR(r.out, "test_ldg_after_stg_a64");
  ASSERT_FALSE(F.empty()) << r.out;

  EXPECT_NE(F.find("@llvm.aarch64.stg"), std::string::npos) << F;
  EXPECT_NE(F.find("@llvm.aarch64.ldg"), std::string::npos) << F;
  EXPECT_EQ(F.find("asm sideeffect \"stg\""), std::string::npos) << F;
}

TEST_F(AArch64_MTE, IrgPreservesTheMaskAndDiscardedGeneration) {
  auto R = liftToLLVMIR(testObj());
  ASSERT_EQ(R.exitCode, 0) << R.err;
  const auto F = functionIR(R.out, "test_irg_full_a64");
  ASSERT_FALSE(F.empty()) << R.out;
  const auto First = F.find("@llvm.aarch64.irg(");
  ASSERT_NE(First, std::string::npos) << F;
  EXPECT_NE(F.find("@llvm.aarch64.irg(", First + 1), std::string::npos) << F;
  EXPECT_NE(F.find("i64 0)"), std::string::npos) << F;
  EXPECT_NE(F.find("i64 %arg1)"), std::string::npos) << F;
}

TEST_F(AArch64_MTE, AddgSubgPreserveAddressAndTagImmediates) {
  auto r = liftToLLVMIR(testObj());
  ASSERT_EQ(r.exitCode, 0) << r.err;

  auto Add = functionIR(r.out, "test_addg_immediates_a64");
  ASSERT_FALSE(Add.empty()) << r.out;
  EXPECT_NE(Add.find("@llvm.aarch64.addg"), std::string::npos) << Add;
  EXPECT_NE(Add.find("getelementptr i8"), std::string::npos) << Add;
  EXPECT_NE(Add.find("i64 48"), std::string::npos) << Add;
  EXPECT_NE(Add.find("i64 5"), std::string::npos) << Add;
  EXPECT_EQ(Add.find("add i64 %arg0, 16"), std::string::npos) << Add;

  auto Sub = functionIR(r.out, "test_subg_immediates_a64");
  ASSERT_FALSE(Sub.empty()) << r.out;
  EXPECT_NE(Sub.find("@llvm.aarch64.subg"), std::string::npos) << Sub;
  EXPECT_NE(Sub.find("i64 112"), std::string::npos) << Sub;
  EXPECT_NE(Sub.find("i64 9"), std::string::npos) << Sub;
  EXPECT_EQ(Sub.find("sub i64 %arg0, 16"), std::string::npos) << Sub;
}

TEST_F(AArch64_MTE, HighCUsesACLEAndCompiles) {
  auto r = decompileToHighC(testObj());
  ASSERT_EQ(r.exitCode, 0) << r.err;

  auto cFile = tmpFile("decompiled_high.c");
  ASSERT_TRUE(fs::exists(cFile));
  std::ifstream input(cFile);
  ASSERT_TRUE(input.good());
  std::string source((std::istreambuf_iterator<char>(input)),
                     std::istreambuf_iterator<char>());
  const auto Body = [&](const char *Name) {
    const auto Begin = neverd::test::cDefinitionAt(source, Name);
    if (Begin == std::string::npos)
      return std::string();
    const auto End = source.find("\n}", Begin);
    return End == std::string::npos ? std::string()
                                    : source.substr(Begin, End + 2 - Begin);
  };
  const auto Add = Body("test_addg_immediates_a64");
  const auto Sub = Body("test_subg_immediates_a64");
  const auto LoadStore = Body("test_ldg_after_stg_a64");
  for (const auto *F : {&Add, &Sub, &LoadStore}) {
    ASSERT_FALSE(F->empty()) << source;
    EXPECT_EQ(F->find("__neverd"), std::string::npos) << *F;
    EXPECT_EQ(F->find("__builtin_trap"), std::string::npos) << *F;
    EXPECT_EQ(F->find("return arg0;"), std::string::npos) << *F;
  }
  EXPECT_NE(LoadStore.find("__arm_mte_set_tag"), std::string::npos)
      << LoadStore;
  EXPECT_NE(LoadStore.find("__arm_mte_get_tag"), std::string::npos)
      << LoadStore;
  EXPECT_NE(Add.find("__builtin_arm_addg"), std::string::npos) << Add;
  EXPECT_NE(Add.find(" + 0x30"), std::string::npos) << Add;
  EXPECT_NE(Add.find(", 5)"), std::string::npos) << Add;
  EXPECT_NE(Sub.find("__builtin_arm_subg"), std::string::npos) << Sub;
  EXPECT_NE(Sub.find(", 0x70, 9)"), std::string::npos) << Sub;

  expectPairedClangSyntax(cFile, source);
}

TEST_F(AArch64_MTE, TagStoreAccessPrecedesBaseWriteback) {
  using namespace neverd;
  struct Case {
    uint32_t Word;
    Intrinsic Id;
    uint64_t Source;
    uint64_t Base;
    int64_t Displacement;
    bool Post;
    bool Writeback;
  };
  const Case Cases[] = {
      {0xd9201401, Intrinsic::Stg, a64reg::X1, a64reg::X0, 16, true, true},
      {0xd97fec01, Intrinsic::Stzg, a64reg::X1, a64reg::X0, -32, false, true},
      {0xd9a03801, Intrinsic::St2g, a64reg::X1, a64reg::X0, 48, false, false},
      {0xd9e02400, Intrinsic::Stz2g, a64reg::X0, a64reg::X0, 32, true, true},
      {0xd93ff7ff, Intrinsic::Stg, a64reg::SP, a64reg::SP, -16, true, true},
  };
  Decoder Decode;
  ASSERT_TRUE(Decode.init(Arch::AArch64));
  Decode.setStrict(true);
  for (const auto &C : Cases)
    for (bool Fast : {false, true}) {
      SCOPED_TRACE(C.Word);
      SCOPED_TRACE(Fast);
      uint8_t Bytes[4];
      writeLE<uint32_t>(Bytes, C.Word);
      DecodedInsn I;
      ASSERT_EQ(Fast ? Decode.decodeOneForLift(Bytes, sizeof(Bytes), 0, I)
                     : Decode.decodeOne(Bytes, sizeof(Bytes), 0, I),
                sizeof(Bytes));
      std::vector<LowOp> Ops;
      Decode.liftToLow(I, Ops);
      const auto Base = NdVar::reg(C.Base, 8);
      const auto Store =
          std::find_if(Ops.begin(), Ops.end(), [](const auto &Op) {
            return Op.Opcode == NdOp::INTRINSIC;
          });
      ASSERT_NE(Store, Ops.end());
      EXPECT_EQ(Store->Output.Size, 0);
      ASSERT_EQ(Store->NumInputs, 3);
      EXPECT_EQ(Store->Inputs[0].Offset, static_cast<uint64_t>(C.Id));
      EXPECT_EQ(Store->Inputs[1], NdVar::reg(C.Source, 8));
      const auto Add = std::find_if(Ops.begin(), Ops.end(), [](const auto &Op) {
        return Op.Opcode == NdOp::INT_ADD;
      });
      ASSERT_NE(Add, Ops.end());
      EXPECT_EQ(Add->Inputs[1].Offset, static_cast<uint64_t>(C.Displacement));
      EXPECT_EQ(Store->Inputs[2], C.Post ? Base : Add->Output);
      EXPECT_EQ(Store < Add, C.Post);
      EXPECT_EQ(Ops.back().Output == Base, C.Writeback);
      if (C.Writeback)
        EXPECT_EQ(Ops.back().Inputs[0], C.Post ? Base : Store->Inputs[2]);
    }
}

TEST_F(AArch64_MTE, PackedTagAccessDirectionAndOperands) {
  using namespace neverd;
  struct Case {
    uint32_t Word;
    Intrinsic Id;
  };
  // LDGM X2, [X1]; STGM X2, [X1]; STZGM X2, [X1].
  const Case Cases[] = {{0xd9e00022, Intrinsic::Ldgm},
                        {0xd9a00022, Intrinsic::Stgm},
                        {0xd9200022, Intrinsic::Stzgm}};
  Decoder Decode;
  ASSERT_TRUE(Decode.init(Arch::AArch64));
  Decode.setStrict(true);
  for (const auto &C : Cases)
    for (bool Fast : {false, true}) {
      SCOPED_TRACE(C.Word);
      SCOPED_TRACE(Fast);
      uint8_t Bytes[4];
      writeLE<uint32_t>(Bytes, C.Word);
      DecodedInsn I;
      ASSERT_EQ(Fast ? Decode.decodeOneForLift(Bytes, sizeof(Bytes), 0, I)
                     : Decode.decodeOne(Bytes, sizeof(Bytes), 0, I),
                sizeof(Bytes));
      ASSERT_TRUE(I.Raw && I.Raw->detail);
      const auto &A = I.Raw->detail->aarch64;
      const bool Load = C.Id == Intrinsic::Ldgm;
      ASSERT_EQ(A.op_count, 2);
      EXPECT_EQ(A.operands[0].access, Load ? CS_AC_WRITE : CS_AC_READ);
      EXPECT_EQ(A.operands[1].access, Load ? CS_AC_READ : CS_AC_WRITE);
      EXPECT_FALSE(I.Raw->detail->writeback);
      std::vector<LowOp> Ops;
      Decode.liftToLow(I, Ops);
      ASSERT_EQ(Ops.size(), 1u);
      const auto &Access = Ops.back();
      ASSERT_EQ(Access.Opcode, NdOp::INTRINSIC);
      ASSERT_EQ(Access.NumInputs, Load ? 2 : 3);
      EXPECT_EQ(Access.Inputs[0].Offset, static_cast<uint64_t>(C.Id));
      EXPECT_EQ(Load ? Access.Output : Access.Inputs[1],
                NdVar::reg(a64reg::X2, 8));
      EXPECT_EQ(Access.Output.Size, Load ? 8 : 0);
      EXPECT_EQ(Access.Inputs[Access.NumInputs - 1], NdVar::reg(a64reg::X1, 8));
    }
}

TEST_F(AArch64_MTE, TagBlockAndIndexedAccessesSurviveBothCRoutes) {
  for (const std::string Mode : {"high", "llvm", "llvm-o0"}) {
    SCOPED_TRACE(Mode);
    for (const std::string Name :
         {"test_ldg_after_stg_a64", "test_tag_writeback_a64",
          "test_tag_block_a64", "test_irg_full_a64", "test_irg_tag_a64",
          "test_irg_reuse_a64"}) {
      SCOPED_TRACE(Name);
      const auto Out = tmpFile("tags.c");
      std::vector<std::string> Args{"decompile", "--func=" + Name, "-o",
                                    Out.string(), testObj().string()};
      if (Mode != "high")
        Args.push_back("--llvm");
      if (Mode == "llvm-o0")
        Args.push_back("--llvm-opt=O0");
      const auto Result = exec(ndBin(), Args);
      ASSERT_EQ(Result.exitCode, 0) << Result.err;
      std::ifstream Input(Out);
      ASSERT_TRUE(Input.good());
      const std::string Source((std::istreambuf_iterator<char>(Input)),
                               std::istreambuf_iterator<char>());
      ASSERT_NE(neverd::test::cDefinitionAt(Source, Name), std::string::npos)
          << Source;
      EXPECT_EQ(Source.find("__builtin_trap"), std::string::npos) << Source;
      EXPECT_EQ(Source.find("__arm_mte_set_tag()"), std::string::npos)
          << Source;
      if (Name == "test_irg_tag_a64") {
        EXPECT_NE(Source.find("irg %0, %0"), std::string::npos) << Source;
        EXPECT_EQ(Source.find("neverd_x8_body_"), std::string::npos) << Source;
        EXPECT_EQ(Source.find("arg0"), std::string::npos) << Source;
      } else if (Name == "test_irg_full_a64" || Name == "test_irg_reuse_a64") {
        EXPECT_NE(Source.find("return "), std::string::npos) << Source;
        constexpr auto Tag = "__arm_mte_create_random_tag(";
        const auto First = Source.find(Tag);
        ASSERT_NE(First, std::string::npos) << Source;
        EXPECT_EQ(Source.find(Tag, First + 1) != std::string::npos,
                  Name == "test_irg_full_a64")
            << Source;
        EXPECT_EQ(Source.find("irg %0, %0"), std::string::npos) << Source;
      } else if (Name == "test_ldg_after_stg_a64") {
        EXPECT_NE(Source.find("__arm_mte_get_tag("), std::string::npos)
            << Source;
        EXPECT_NE(Source.find("__arm_mte_set_tag("), std::string::npos)
            << Source;
      } else if (Name == "test_tag_writeback_a64") {
        EXPECT_NE(Source.find("__arm_mte_set_tag("), std::string::npos)
            << Source;
        for (const auto *Op : {"stzg", "st2g", "stz2g"})
          EXPECT_NE(Source.find(std::string(Op) + " %0, [%1]"),
                    std::string::npos)
              << Source;
      } else {
        for (const auto *Op : {"ldgm", "stgm", "stzgm"})
          EXPECT_NE(Source.find(std::string(Op) + " %0, [%1]"),
                    std::string::npos)
              << Source;
        EXPECT_NE(Source.find("\"=r\""), std::string::npos) << Source;
      }
      expectPairedClangSyntax(Out, Source);
    }
  }
}
