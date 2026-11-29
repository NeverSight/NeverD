//===- X86ModeSgxMeasurementTests.inc - SHA-384 enclave builds ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Independent hashlib transcripts and an OpenSSL-verified RSA-3072 fixture
/// for the explicitly selected 128-byte EEXTEND and 48-byte SIGSTRUCT profile.
//===----------------------------------------------------------------------===//

TEST_F(X86ModeSgxSupervisorTest,
       WideBuildAndLaunchUseTheBoundMeasurementFormat) {
  std::string Path = __FILE__;
  Path.resize(Path.find_last_of("/\\") + 1);
  std::ifstream File(Path + "Inputs/sgx-sha384.sigstruct", std::ios::binary);
  ASSERT_TRUE(File);
  const std::vector<uint8_t> Signed{std::istreambuf_iterator<char>(File), {}};
  ASSERT_EQ(Signed.size(), 1808u);
  const auto Signer = llvm::fromHex(
      "5a92f96f5800683f2d174a7b6970cbd2b6274c787e456a75bb2ee577631adb8"
      "9e4445dcb9b766dc75dbb390f1c4aef96");
  struct LaunchPlatform final : SgxReferencePlatform {
    std::array<uint8_t, 304> Issued{};
    mutable unsigned MACChecks = 0;
    llvm::Expected<bool>
    verifyLaunchMAC(std::span<const uint8_t, 304> Input) const override {
      ++MACChecks;
      return std::equal(Issued.begin(), Issued.end(), Input.begin());
    }
  };
  enum class Case {
    UnknownBitmap,
    ZeroBitmap,
    UnknownExtend,
    UnknownSignature,
    WrongUpperKey,
    BadSignature,
    MeasuredLaunch,
    TokenLaunch,
    TokenKeyType,
    TokenMeasurement,
    TokenMAC,
    UnknownTokenType
  };
  for (auto C :
       {Case::UnknownBitmap, Case::ZeroBitmap, Case::UnknownExtend,
        Case::UnknownSignature, Case::WrongUpperKey, Case::BadSignature,
        Case::MeasuredLaunch, Case::TokenLaunch, Case::TokenKeyType,
        Case::TokenMeasurement, Case::TokenMAC, Case::UnknownTokenType}) {
    SCOPED_TRACE(unsigned(C));
    X86SgxFeatures F;
    F.IndirectBranchTracking = F.SHA384Measurements = true;
    const bool Token = C == Case::TokenLaunch || C == Case::TokenKeyType ||
                       C == Case::TokenMeasurement || C == Case::TokenMAC ||
                       C == Case::UnknownTokenType;
    F.SGX256 = Token;
    if (Token && C != Case::UnknownTokenType)
      F.LaunchToken256 = C != Case::TokenKeyType;
    F.SHA384Extend128 = C != Case::UnknownExtend;
    F.SHA384SignatureHash48 = C != Case::UnknownSignature;
    if (C != Case::UnknownBitmap)
      F.MeasureLegacyBitmap = C != Case::ZeroBitmap;
    std::array<uint8_t, 32> Low;
    std::copy_n(Signer.begin(), 32, Low.begin());
    std::copy_n(Signer.begin() + 32, 16, F.LaunchKeyHashHigh.emplace().begin());
    if (C == Case::WrongUpperKey)
      F.LaunchKeyHashHigh->back() ^= 1;
    setup(Low, F);
    value(Src + 48, 4 | X86SgxFeatures::CET | X86SgxFeatures::SHA384);
    value(Src + 24, 0x1000);
    const auto Create = leaf(0, Info, Root);
    const auto Digest = [&]() {
      auto H = Memory->sgxMemory()->buildingMeasurementBytes(Root);
      return H ? llvm::toHex(*H, true) : std::string{};
    };
    if (C == Case::UnknownBitmap) {
      EXPECT_EQ(Create.Status, X86LegacyExecutionStatus::ModeUnavailable);
      EXPECT_EQ(Create.Completions, 0u);
      EXPECT_TRUE(Digest().empty());
      continue;
    }
    ASSERT_EQ(Create.Completions, 1u) << Create.OwnerError;
    if (C == Case::ZeroBitmap) {
      EXPECT_EQ(Digest(), "6e28770fcc57d31f6a4116835aad02acf0c57bdc6dc22142930c"
                          "27b931bfa96186c24658495fb8280defa0a712cecb1f");
      continue;
    }
    EXPECT_EQ(Digest(), "705cbec134b97605fe0579b50d5c1af2d73000c0ca6ba3625301ce"
                        "ce4baac225433d373c9914d9a3b9dcb36502e182e4");
    ASSERT_FALSE(Memory->sgxMemory()->buildingMeasurement(Root));
    auto &R = Machine.Core.Core.Core.Core.Core.Core;
    if (C == Case::MeasuredLaunch &&
        X86ModeExecution::supportsAuthenticatedSgxPaging()) {
      const auto Before = Digest();
      ASSERT_EQ(leaf(10, 3, VA).Completions, 1u);
      value(Info + 8, 0x22000);
      value(Info + 16, 0x24000);
      R.GPR[2] = VA;
      for (unsigned Op : {11, 8}) {
        ASSERT_EQ(leaf(Op, Info, Root).Completions, 1u);
        ASSERT_EQ(R.GPR[0], 0u);
      }
      EXPECT_EQ(Digest(), Before);
      value(Info + 8, Src);
      value(Info + 16, SI);
    }
    std::array<uint8_t, 4096> PageBytes;
    for (unsigned I = 0; I != PageBytes.size(); ++I)
      PageBytes[I] = uint8_t(I * 7 + I / 256);
    store(Src, PageBytes);
    value(Info, Base + 0x2000);
    value(Info + 24, Root);
    value(SI, 0x205);
    ASSERT_EQ(leaf(1, Info, Page).Completions, 1u);
    const auto Added = Digest();
    ASSERT_EQ(Added, "0482d76255b53c88bfa22fed3b124165fd67dabfdf871d5f4f78078ec"
                     "e3596f684392fc0429fa27b2a559a3309f5df58");
    auto Extend = leaf(6, Root, Page + 0x300);
    if (C == Case::UnknownExtend) {
      EXPECT_EQ(Extend.Status, X86LegacyExecutionStatus::ModeUnavailable);
      EXPECT_EQ(Extend.Completions, 0u);
      EXPECT_EQ(Digest(), Added);
      continue;
    }
    ASSERT_EQ(Extend.Completions, 1u) << Extend.OwnerError;
    EXPECT_EQ(Digest(),
              llvm::toHex(llvm::ArrayRef(Signed).slice(960, 48), true));
    auto Signature = Signed;
    if (C == Case::BadSignature)
      Signature[1007] ^= 1;
    store(0x20000, Signature);
    auto Platform = std::make_shared<LaunchPlatform>();
    if (Token) {
      auto &Issued = Platform->Issued;
      Issued[0] = 3;
      Issued[192] = 0x44;
      llvm::support::endian::write64le(
          Issued.data() + 48, 4 | X86SgxFeatures::CET | X86SgxFeatures::SHA384);
      llvm::support::endian::write64le(Issued.data() + 56, 3);
      std::copy_n(Signed.begin() + 960, 48, Issued.begin() + 64);
      llvm::copy(Signer, Issued.begin() + 128);
      if (C == Case::TokenMeasurement)
        Issued[111] ^= 1;
      auto Input = Issued;
      if (C == Case::TokenMAC)
        Input[256] ^= 1;
      store(0x21000, Input);
      Memory->sgxMemory()->bindKeyPlatform(Platform);
    }
    R.GPR[2] = 0x21000;
    auto Init = leaf(2, 0x20000, Root);
    EXPECT_EQ(Platform->MACChecks, Token ? 1u : 0u);
    if (C == Case::UnknownSignature || C == Case::UnknownTokenType) {
      EXPECT_EQ(Init.Status, X86LegacyExecutionStatus::ModeUnavailable);
      EXPECT_EQ(Init.Completions, 0u);
    } else {
      ASSERT_EQ(Init.Completions, 1u) << Init.OwnerError;
      const unsigned Expected = C == Case::WrongUpperKey ||
                                        C == Case::TokenKeyType ||
                                        C == Case::TokenMAC
                                    ? 16
                                : C == Case::BadSignature     ? 8
                                : C == Case::TokenMeasurement ? 4
                                                              : 0;
      EXPECT_EQ(R.GPR[0], Expected);
      EXPECT_EQ(R.RFlags & 0x8d5u, Expected ? 0x40u : 0u);
    }
    EXPECT_EQ(Digest().empty(),
              C == Case::MeasuredLaunch || C == Case::TokenLaunch);
  }
}
