from pathlib import Path
p=Path('unittests/sbf/SBFRegisterTraceTests.cpp')
s=p.read_text()
anchor='TEST_F(SBFRegisterTraceTest, RouteChecksGuestEntryAndNormalReturn) {'
assert s.count(anchor)==1
p.write_text(s.replace(anchor,'''TEST_F(SBFRegisterTraceTest, PathBindsOnlyDistinctFullWidthEqualityEdges) {
  std::vector<uint8_t> Code{0x18, 0x01, 0, 0, 0, 0, 0, 0, // 0: lddw r1, target
                            0,    0,    0, 0, 0, 0, 0, 0,
                            0x1d, 0x12, 1, 0, 0, 0, 0, 0, // 2: jeq r2, r1, +1
                            0x8d, 0x02, 0, 0, 0, 0, 0, 0, // 3: callx r2
                            0x8d, 0x02, 0, 0, 0, 0, 0, 0, // 4: callx r2
                            0x95, 0,    0, 0, 0, 0, 0, 0};
  load(Version::V3, Code);
  const uint64_t Address = Program.Low.TextAddress + 5 * kInstructionSize;
  llvm::support::endian::write32le(Code.data() + 4,
                                   static_cast<uint32_t>(Address));
  llvm::support::endian::write32le(Code.data() + 12,
                                   static_cast<uint32_t>(Address >> 32));
  load(Version::V3, Code);
  EXPECT_EQ(llvm::cantFail(proveCallXPath(Program, {0, 2, 4})), 5U);
  EXPECT_FALSE(llvm::cantFail(proveCallXPath(Program, {0, 2, 3})));
  EXPECT_FALSE(llvm::cantFail(proveCallXPath(Program, {2, 4})));

  Code[16] = 0x5d; // jne r1, r2: the fallthrough is now the equality edge.
  Code[17] = 0x21;
  load(Version::V3, Code);
  EXPECT_EQ(llvm::cantFail(proveCallXRoute(Program, {0, 2, 3})), 5U);
  EXPECT_FALSE(llvm::cantFail(proveCallXRoute(Program, {0, 2, 4})));
  EXPECT_FALSE(llvm::cantFail(proveCallXRoute(Program, {0, 2, 3, 4})));

  Code[16] = 0x1e; // jeq32 does not constrain the upper bits.
  load(Version::V3, Code);
  EXPECT_FALSE(llvm::cantFail(proveCallXPath(Program, {0, 2, 4})));
  Code[16] = 0x1d;
  Code[18] = 0; // Both comparison outcomes lead to slot 3.
  load(Version::V3, Code);
  EXPECT_FALSE(llvm::cantFail(proveCallXRoute(Program, {0, 2, 3})));
}

TEST_F(SBFRegisterTraceTest, RoutePropagatesImmediateEqualityUntilClobber) {
  load(Version::V3, {0x55, 0x02, 3, 0, 0, 0, 0, 0,   // 0: jne r2, 0, +3
                     0x0f, 0x12, 0, 0, 0, 0, 0, 0,   // 1: add r2, r1
                     0x8d, 0x02, 0, 0, 0, 0, 0, 0,   // 2: callx r2
                     0x8d, 0x02, 0, 0, 0, 0, 0, 0,   // 3: callx r2
                     0x95, 0,    0, 0, 0, 0, 0, 0});
  MachineState Initial;
  Initial.Registers[1] = {RegisterValue::Kind::Constant,
                          Program.Low.TextAddress + 4 * kInstructionSize};
  EXPECT_EQ(llvm::cantFail(proveCallXRoute(Program, {0, 1, 2}, &Initial)), 4U);
  EXPECT_FALSE(
      llvm::cantFail(proveCallXRoute(Program, {0, 1, 2, 3}, &Initial)));
  EXPECT_FALSE(llvm::cantFail(proveCallXRoute(Program, {1, 2}, &Initial)));
}

'''+anchor))
