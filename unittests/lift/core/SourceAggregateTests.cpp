#include "gtest/gtest.h"

#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/render/CTypeFormat.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/low/SourceFrameEffects.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedABIPass.h"
#include "neverd/ir/med/MedTypePass.h"
#include "neverd/loader/ObjC/ObjCEncoding.h"

#include "llvm/Support/raw_ostream.h"

using namespace neverd;

namespace {
#define SOURCE_AGGREGATE_VALUE(Type, Name, Value) constexpr Type Name = Value;
#include "SourceAggregateFixtures.def"

TypeRef pair(unsigned Bytes = 8) {
  return NdType::makeStruct(
      {NdType::makeFloat(Bytes), NdType::makeFloat(Bytes)});
}
TypeRef quad(unsigned Bytes = 8) {
  return NdType::makeStruct({pair(Bytes), pair(Bytes)});
}
SourceFunctionTypeHint declaration(TypeRef Record) {
  SourceFunctionTypeHint Hint;
  Hint.ReturnType = Record;
  Hint.Parameters = {{"self", NdType::makePtr(NdType::makeVoid())},
                     {"cmd", NdType::makePtr(NdType::makeVoid())},
                     {"value", Record}};
  return Hint;
}

TEST(SourceAggregate,
     RecordLayoutPreservesNestedMembersAndRejectsMalformedGraphs) {
  auto Q = quad();
  ASSERT_TRUE(Q);
  EXPECT_EQ(Q->Size, 32);
  EXPECT_EQ(Q->Alignment, 8);
  EXPECT_EQ(Q->FieldOffsets, (std::vector<uint16_t>{0, 16}));
  EXPECT_TRUE(equalSourceTypes(Q, quad()));
  EXPECT_FALSE(equalSourceTypes(
      Q, NdType::makeStruct({NdType::makeFloat(8), NdType::makeFloat(8),
                             NdType::makeFloat(8), NdType::makeFloat(8)})));
  auto Padded = NdType::makeStruct({NdType::makeInt(1), NdType::makeFloat(8)});
  ASSERT_TRUE(Padded);
  EXPECT_EQ(Padded->Size, 16);
  EXPECT_EQ(Padded->FieldOffsets, (std::vector<uint16_t>{0, 8}));
  EXPECT_TRUE(sourceAggregateMembers(Padded).empty());
  Q->FieldOffsets[1] = 8;
  EXPECT_FALSE(equalSourceTypes(Q, Q));
  EXPECT_FALSE(NdType::makeStruct({Q}));
  EXPECT_FALSE(NdType::makeStruct({}));
  EXPECT_FALSE(NdType::makeStruct({NdType::makeVoid()}));
  auto Cycle = quad();
  Cycle->Fields[0] = Cycle;
  EXPECT_FALSE(NdType::makeStruct({Cycle}));
  EXPECT_FALSE(equalSourceTypes(Cycle, Cycle));
  Cycle->Fields.clear();
  auto Deep = pair();
  for (unsigned I = 0; I < 17 && Deep; ++I)
    Deep = NdType::makeStruct({Deep});
  EXPECT_FALSE(Deep);
}

TEST(SourceAggregate, ARegisterReturnRecordHoldsGosResults) {
  // Go's internal ABI returns sixteen integer results on arm64 (R0-R15) and
  // nine on amd64 (RAX, RBX, RCX, RDI, RSI, R8-R11), where a platform
  // convention returns four registers at most.  A record of five result
  // words had no members, so every call of a Go function returning five
  // results printed a placeholder beside a declaration that returned an
  // integer.
  const auto Members = [](size_t Words) {
    TypeRef Record = NdType::makeStruct(
        std::vector<TypeRef>(Words, NdType::makeInt(8, false)));
    EXPECT_NE(Record, nullptr);
    if (!Record)
      return size_t(0);
    Record->RegisterReturnRecord = true;
    return sourceAggregateMembers(Record).size();
  };
  for (const size_t Words : {size_t(2), size_t(5), size_t(9), size_t(16)})
    EXPECT_EQ(Members(Words), Words);
  EXPECT_EQ(Members(kSourceMaxRegisterReturnMembers + 1), 0u);
}

TEST(SourceAggregate, RecordEncodingSeparatesShapeFromPhysicalABI) {
  auto A = parseObjCMethodEncoding(
      "value:", "{Outer={One=dd}{Two=dd}}48@0:8{Other={A=dd}{B=dd}}16");
  ASSERT_TRUE(A);
  EXPECT_TRUE(equalSourceTypes(A->ReturnType, A->Parameters.back().Type));
  EXPECT_FALSE(A->HasExplicitABI);
  std::string Error;
  EXPECT_TRUE(assignDarwinObjCSourceABI(*A, Arch::AArch64, Error)) << Error;
  auto B = *A;
  EXPECT_FALSE(assignDarwinObjCSourceABI(B, Arch::X64, Error));
  auto Scalar = *A;
  EXPECT_FALSE(assignDarwinScalarSourceABI(Scalar, Arch::AArch64, Error));
  for (const auto *Encoding : {"{Opaque}", "{S=}", "{S=d", "{S=vd}", "{S=[2d]}",
                               "(U=dd)", "{S=b4d}"}) {
    size_t Offset = 0;
    EXPECT_FALSE(parseObjCSourceType(Encoding, Offset)) << Encoding;
  }
  auto Mixed = parseObjCMethodEncoding("value:", "v32@0:8{S=Qd}16");
  ASSERT_TRUE(Mixed);
  EXPECT_FALSE(assignDarwinObjCSourceABI(*Mixed, Arch::AArch64, Error));
}

TEST(SourceAggregate, RecordTagsKeepWordAndPointeeTypeIdentity) {
  const auto Word = NdType::makeInt(8, false);
  const auto Byte = NdType::makeInt(1, false);
  auto Boolean = NdType::makeInt(1, false);
  Boolean->SourceName = kSourceBooleanCType;
  auto Callback = [&](TypeRef Result) {
    auto Type = std::make_shared<NdType>();
    Type->Kind = NdTypeKind::Func;
    Type->RetType = Result;
    Type->ParamTypes = {Word};
    return NdType::makePtr(Type);
  };
  const std::vector<TypeRef> Leaves{Word,
                                    NdType::makeInt(8, true),
                                    NdType::makePtr(NdType::makeVoid()),
                                    NdType::makePtr(Word),
                                    NdType::makePtr(Byte),
                                    NdType::makePtr(Boolean),
                                    Callback(Byte),
                                    Callback(Boolean)};
  for (size_t I = 0; I != Leaves.size(); ++I) {
    const auto Record = NdType::makeStruct({Leaves[I], Word});
    ASSERT_FALSE(sourceAggregateMembers(Record).empty());
    const auto Tag = typeToC(Record);
    EXPECT_EQ(Tag, typeToC(NdType::makeStruct({Leaves[I], Word})));
    for (size_t J = 0; J != I; ++J)
      EXPECT_NE(Tag, typeToC(NdType::makeStruct({Leaves[J], Word})));
  }
}

TEST(SourceAggregate, AnUnknownDebugResultDoesNotChooseAWordSize) {
  auto Type = std::make_shared<NdType>();
  EXPECT_TRUE(hasCSpelling(Type));
  EXPECT_FALSE(hasCValueLayout(Type));
  EXPECT_TRUE(hasCValueLayout(NdType::makePtr(Type)));
  Type->Size = 8;
  EXPECT_TRUE(hasCValueLayout(Type));
  EXPECT_EQ(typeToC(Type), "uint64_t");
}

TEST(SourceAggregate, IndirectRecordSpellingDoesNotGrantDirectValueABI) {
  const auto Word = NdType::makeInt(sizeof(uint64_t), false);
  const auto Mixed = NdType::makeStruct(
      {Word, NdType::makeFloat(sizeof(double)), NdType::makePtr(Word)});
  const auto Nested = NdType::makeStruct({Mixed, Mixed});
  for (const auto &Record : {Mixed, Nested}) {
    ASSERT_TRUE(Record);
    EXPECT_TRUE(sourceAggregateMembers(Record).empty());
    EXPECT_TRUE(hasCSpelling(Record));
    EXPECT_FALSE(hasCValueLayout(Record));
    EXPECT_TRUE(hasCValueLayout(NdType::makePtr(Record)));
    auto Invalid = std::make_shared<NdType>(*Record);
    Invalid->FieldOffsets.back() = 0;
    EXPECT_FALSE(hasCSpelling(Invalid));
    EXPECT_FALSE(hasCValueLayout(NdType::makePtr(Invalid)));
  }
  EXPECT_NE(typeToC(Mixed), typeToC(Nested));
}

TEST(SourceAggregate, SourceNamesAreSpelledAsC) {
  // A debug record's C++ name is the identifier its unit declares it under,
  // which the C++ view names back, as is a Go name a package path qualifies,
  // where no record definitions map it; a record that shares a C library
  // function's name has no typedef beside it, so C spells its tag.
  auto Named = [](llvm::StringRef Name) {
    auto Type = std::make_shared<NdType>();
    Type->Kind = NdTypeKind::Struct;
    Type->SourceName = Name.str();
    return NdType::makePtr(Type);
  };
  EXPECT_EQ(typeToC(Named("std::__ndk1::__sp_mut")), "__sp_mut*");
  EXPECT_EQ(typeToC(Named("(anonymous namespace)::Node")), "Node*");
  EXPECT_EQ(typeToC(Named("__cxxabiv1::__cxa_eh_globals")),
            "__cxa_eh_globals*");
  EXPECT_EQ(typeToC(Named("internal/abi.Type")), "internal_abi_Type*");
  EXPECT_EQ(typeToC(Named("stat")), "struct stat*");
  EXPECT_EQ(typeToC(Named("sigaction")), "struct sigaction*");
  EXPECT_EQ(typeToC(Named("z_stream_s")), "z_stream_s*");
  auto Size = NdType::makeInt(4, false);
  Size->SourceName = "std::size_t";
  EXPECT_EQ(typeToC(Size), "size_t");
  Size->SourceName = "unsigned int";
  EXPECT_EQ(typeToC(Size), "unsigned int");
  auto HResult = NdType::makeInt(sizeof(int32_t), true);
  HResult->SourceName = "HRESULT";
  EXPECT_EQ(typeToC(HResult, /*SourceNames=*/true), "HRESULT");
  const auto PortableHResult = typeToC(HResult);
  EXPECT_NE(PortableHResult.find("sizeof(long)"), std::string::npos);
  EXPECT_NE(PortableHResult.find("int32_t"), std::string::npos);
  EXPECT_EQ(typeToC(NdType::makePtr(HResult)), PortableHResult + "*");
  auto Vector = NdType::makeInt(16, false);
  Vector->SourceName = "uint8_t __attribute__((vector_size(16)))";
  EXPECT_EQ(typeToC(Vector), Vector->SourceName);
}

TEST(SourceAggregate, FixedCEncodingRejectsUnknownCallbackPrototypes) {
  for (const char *Encoding :
       {"^?0", "^r?0", "v8^?0", "v8r^?0", "v8^r?0", "v8^^?0", "{Callback=^?}0",
        "v8{Callback=^?}0", "v8{Outer={Inner=^?}}0"})
    EXPECT_FALSE(parseObjCFunctionEncoding(Encoding)) << Encoding;
}

TEST(SourceAggregate, OpaqueMethodIMPPointersRetainOnlyTheirValueCarrier) {
  for (const char *Type : {"^?", "^r?", "r^?"}) {
    SCOPED_TRACE(Type);
    const auto Result = parseObjCMethodEncoding(
        "methodForSelector:", std::string(Type) + "24@0:8:16");
    ASSERT_TRUE(Result);
    ASSERT_EQ(Result->ReturnType->Kind, NdTypeKind::Ptr);
    ASSERT_TRUE(Result->ReturnType->Pointee);
    EXPECT_EQ(Result->ReturnType->Pointee->Kind, NdTypeKind::Void);
    const auto Parameter = parseObjCMethodEncoding(
        "setImplementation:", "v24@0:8" + std::string(Type) + "16");
    ASSERT_TRUE(Parameter);
    ASSERT_EQ(Parameter->Parameters.size(), 3U);
    EXPECT_TRUE(
        equalSourceTypes(Parameter->Parameters[2].Type, Result->ReturnType));
  }
  EXPECT_FALSE(parseObjCMethodEncoding("methodForSelector:", "^??24@0:8:16"));
}

TEST(SourceAggregate, FixedCOpaqueStorageDoesNotInterpretCallbackFields) {
  // Aggregate pointees and block objects have no inferred invocation ABI.
  // Callback types inside opaque storage are syntax, not passed value types.
  for (const char *Encoding : {"v8^{Context=^?}0", "v8^[2^?]0", "v8@?0"}) {
    SCOPED_TRACE(Encoding);
    const auto Hint = parseObjCFunctionEncoding(Encoding);
    ASSERT_TRUE(Hint);
    ASSERT_EQ(Hint->Parameters.size(), 1U);
    ASSERT_EQ(Hint->Parameters[0].Type->Kind, NdTypeKind::Ptr);
    ASSERT_TRUE(Hint->Parameters[0].Type->Pointee);
    EXPECT_EQ(Hint->Parameters[0].Type->Pointee->Kind, NdTypeKind::Void);
  }
}

TEST(SourceAggregate, FixedCRecordsAllocateOnlyExplicitParameters) {
  for (Arch A : {Arch::AArch64, Arch::X64}) {
    const auto &TRI = getTargetRegInfo(A);
    for (bool Floating : {false, true}) {
      if (Floating && A != Arch::AArch64)
        continue;
      const auto Scalar = Floating ? NdType::makeFloat(8) : NdType::makeInt(8);
      const auto Record = NdType::makeStruct({Scalar, Scalar});
      for (unsigned Count : {0U, 1U, 2U}) {
        SourceFunctionTypeHint H;
        H.Origin = SourceFunctionTypeHint::OriginKind::DarwinSDK;
        H.ReturnType = Record;
        H.Parameters.assign(Count, {"value", Record});
        if (Count)
          H.Parameters.push_back({"tail", Scalar});
        std::string Error;
        ASSERT_TRUE(assignDarwinFixedSourceABI(H, A, Error)) << Error;
        const auto Params = Floating ? TRI.FPParamRegs : TRI.IntParamRegs;
        const auto Returns = Floating ? TRI.FPParamRegs : TRI.IntReturnRegs;
        ASSERT_EQ(H.ReturnComponents.size(), 2U);
        for (unsigned I = 0; I < 2; ++I)
          EXPECT_EQ(H.ReturnComponents[I].RegisterOffset, Returns[I]);
        for (unsigned I = 0; I < Count; ++I) {
          ASSERT_EQ(H.Parameters[I].Components.size(), 2U);
          for (unsigned J = 0; J < 2; ++J)
            EXPECT_EQ(H.Parameters[I].Components[J].RegisterOffset,
                      Params[I * 2 + J]);
        }
        if (Count)
          EXPECT_EQ(H.Parameters.back().Location.RegisterOffset,
                    Params[Count * 2]);
        EXPECT_EQ(sourceABIParameters(H).size(), Count ? Count * 2 + 1 : 0);
        auto Restricted = H;
        EXPECT_FALSE(assignDarwinScalarSourceABI(Restricted, A, Error));
        Restricted = H;
        EXPECT_FALSE(assignDarwinObjCSourceABI(Restricted, A, Error));
        if (Count) {
          auto Method = declaration(Record);
          ASSERT_TRUE(assignDarwinObjCSourceABI(Method, A, Error));
          const auto Physical = sourceABIParameters(Method);
          Method.Origin = SourceFunctionTypeHint::OriginKind::DarwinSDK;
          ASSERT_TRUE(assignDarwinFixedSourceABI(Method, A, Error));
          const auto Explicit = sourceABIParameters(Method);
          ASSERT_EQ(Physical.size(), Explicit.size());
          for (size_t I = 0; I < Physical.size(); ++I) {
            EXPECT_EQ(Physical[I].Location.RegisterOffset,
                      Explicit[I].Location.RegisterOffset);
            EXPECT_EQ(Physical[I].Location.Kind, Explicit[I].Location.Kind);
          }
        }
      }
    }
    for (const auto &Record :
         {quad(),
          NdType::makeStruct({NdType::makeInt(8), NdType::makeFloat(8)})}) {
      auto H = declaration(Record);
      H.Origin = SourceFunctionTypeHint::OriginKind::DarwinSDK;
      std::string Error;
      EXPECT_EQ(assignDarwinFixedSourceABI(H, A, Error),
                A == Arch::AArch64 && Record->Size == 32);
    }
    auto Malformed = pair();
    Malformed->FieldOffsets[1] = 0;
    auto H = declaration(Malformed);
    std::string Error;
    EXPECT_FALSE(assignDarwinFixedSourceABI(H, A, Error));
  }
}

TEST(SourceAggregate, FloatingMembersUseIndependentContiguousRegisters) {
  const auto &TRI = getTargetRegInfo(Arch::AArch64);
  for (unsigned Bytes : {4U, 8U})
    for (unsigned Count : {1U, 2U, 3U, 4U}) {
      auto Record = NdType::makeStruct(
          std::vector<TypeRef>(Count, NdType::makeFloat(Bytes)));
      auto H = declaration(Record);
      H.Parameters.insert(H.Parameters.begin() + 2,
                          {"leading", NdType::makeFloat(8)});
      H.Parameters.push_back({"integer", NdType::makeInt(8)});
      H.Parameters.push_back({"trailing", NdType::makeFloat(8)});
      std::string Error;
      ASSERT_TRUE(assignDarwinObjCSourceABI(H, Arch::AArch64, Error)) << Error;
      ASSERT_EQ(H.ReturnComponents.size(), Count);
      ASSERT_EQ(H.Parameters[3].Components.size(), Count);
      for (unsigned I = 0; I < Count; ++I) {
        EXPECT_EQ(H.ReturnComponents[I].RegisterOffset, TRI.FPParamRegs[I]);
        EXPECT_EQ(H.Parameters[3].Components[I].RegisterOffset,
                  TRI.FPParamRegs[I + 1]);
        EXPECT_EQ(H.Parameters[3].Components[I].ValueBytes, Bytes);
      }
      EXPECT_EQ(H.Parameters[4].Location.RegisterOffset, TRI.IntParamRegs[2]);
      EXPECT_EQ(H.Parameters[5].Location.RegisterOffset,
                TRI.FPParamRegs[Count + 1]);
      const auto Physical = sourceABIParameters(H);
      ASSERT_EQ(Physical.size(), Count + 5);
      for (unsigned I = 0; I < Count; ++I) {
        EXPECT_EQ(Physical[I + 3].ParameterIndex, 3U);
        EXPECT_EQ(Physical[I + 3].ByteOffset, I * Bytes);
      }
    }
}

TEST(SourceAggregate, ExhaustedFloatingBankKeepsWholeRecordOnStack) {
  for (unsigned Bytes : {4U, 8U}) {
    auto H = declaration(pair(Bytes));
    H.Parameters.insert(H.Parameters.begin() + 2, 7,
                        {"leading", NdType::makeFloat(8)});
    H.Parameters.push_back({"tail", NdType::makeFloat(Bytes)});
    std::string Error;
    ASSERT_TRUE(assignDarwinObjCSourceABI(H, Arch::AArch64, Error)) << Error;
    const auto &Record = H.Parameters[9];
    ASSERT_EQ(Record.Components.size(), 2U);
    for (unsigned I = 0; I < 2; ++I) {
      EXPECT_EQ(Record.Components[I].Kind, SourceABICarrierKind::Stack);
      EXPECT_EQ(Record.Components[I].EntryStackOffset, I * Bytes);
    }
    EXPECT_EQ(H.Parameters[10].Location.Kind, SourceABICarrierKind::Stack);
    EXPECT_EQ(H.Parameters[10].Location.EntryStackOffset, 2 * Bytes);
  }
}

TEST(SourceAggregate, WordRecordsPreserveTypedMembersAndIntegerCarriers) {
  const auto Signed = NdType::makeInt(8, true);
  const auto Unsigned = NdType::makeInt(8, false);
  const auto Pointer = NdType::makePtr(Unsigned);
  for (Arch A : {Arch::AArch64, Arch::X64})
    for (auto First : {Signed, Unsigned, Pointer})
      for (auto Second : {Signed, Unsigned, Pointer})
        for (unsigned Count : {1U, 2U}) {
          const auto Record = NdType::makeStruct(
              Count == 1
                  ? std::vector<TypeRef>{First}
                  : std::vector<TypeRef>{NdType::makeStruct({First}), Second});
          auto H = declaration(Record);
          H.Parameters.insert(H.Parameters.begin() + 2,
                              {"float", NdType::makeFloat(8)});
          H.Parameters.push_back({"tail", Unsigned});
          std::string Error;
          ASSERT_TRUE(assignDarwinObjCSourceABI(H, A, Error)) << Error;
          const auto &TRI = getTargetRegInfo(A);
          ASSERT_EQ(H.ReturnComponents.size(), Count);
          ASSERT_EQ(H.Parameters[3].Components.size(), Count);
          const auto Physical = sourceABIParameters(H);
          ASSERT_EQ(Physical.size(), Count + 4);
          for (unsigned I = 0; I < Count; ++I) {
            EXPECT_EQ(H.ReturnComponents[I].Kind,
                      SourceABICarrierKind::IntegerRegister);
            EXPECT_EQ(H.ReturnComponents[I].RegisterOffset,
                      TRI.IntReturnRegs[I]);
            EXPECT_EQ(H.Parameters[3].Components[I].RegisterOffset,
                      TRI.IntParamRegs[I + 2]);
            EXPECT_EQ(Physical[I + 3].ParameterIndex, 3U);
            EXPECT_EQ(Physical[I + 3].ByteOffset, I * 8);
            EXPECT_TRUE(equalSourceTypes(Physical[I + 3].Type,
                                         I == 0 ? First : Second));
          }
          EXPECT_EQ(H.Parameters[2].Location.RegisterOffset,
                    TRI.FPParamRegs[0]);
          EXPECT_EQ(H.Parameters[4].Location.RegisterOffset,
                    TRI.IntParamRegs[Count + 2]);
        }
  for (auto Bad : {NdType::makeStruct({Unsigned, NdType::makeFloat(8)}),
                   NdType::makeStruct({NdType::makeInt(4), NdType::makeInt(4)}),
                   NdType::makeStruct({NdType::makeInt(1), Pointer})}) {
    EXPECT_TRUE(sourceAggregateMembers(Bad).empty());
    for (Arch A : {Arch::AArch64, Arch::X64}) {
      auto H = declaration(Bad);
      std::string Error;
      EXPECT_FALSE(assignDarwinObjCSourceABI(H, A, Error));
    }
  }
}

TEST(SourceAggregate, ThreeWordResultsUseOnlyTheDarwinArm64IndirectPointer) {
  auto Hint =
      parseObjCMethodEncoding("operatingSystemVersion", "{?=qqq}16@0:8");
  ASSERT_TRUE(Hint);
  std::string Error;
  ASSERT_TRUE(assignDarwinFixedSourceABI(*Hint, Arch::AArch64, Error)) << Error;
  const auto &TRI = getTargetRegInfo(Arch::AArch64);
  EXPECT_EQ(Hint->ReturnLocation.Kind,
            SourceABICarrierKind::IndirectResultPointer);
  EXPECT_EQ(Hint->ReturnLocation.RegisterOffset, TRI.indirectResultReg());
  EXPECT_EQ(Hint->ReturnLocation.ValueBytes, 8U);
  EXPECT_TRUE(Hint->ReturnComponents.empty());
  ASSERT_EQ(sourceABIParameters(*Hint).size(), 2U);
  EXPECT_EQ(Hint->Parameters[0].Location.RegisterOffset, TRI.IntParamRegs[0]);
  EXPECT_EQ(Hint->Parameters[1].Location.RegisterOffset, TRI.IntParamRegs[1]);
  EXPECT_EQ(sourceAggregateMembers(Hint->ReturnType).size(), 3U);
  const auto Signed = NdType::makeInt(8, true);
  auto Nested = *Hint;
  Nested.ReturnType =
      NdType::makeStruct({NdType::makeStruct({Signed, Signed}), Signed});
  ASSERT_TRUE(assignDarwinFixedSourceABI(Nested, Arch::AArch64, Error));
  const auto Members = sourceAggregateMembers(Nested.ReturnType);
  ASSERT_EQ(Members.size(), 3U);
  EXPECT_EQ(Members[2].ByteOffset, 16U);
  EXPECT_TRUE(equalSourceTypes(Members[2].Type, Signed));
  EXPECT_TRUE(Nested.ReturnComponents.empty());
  for (const auto &Other :
       {NdType::makeInt(8, false), NdType::makePtr(NdType::makeVoid())}) {
    for (const auto &Fields : {std::vector<TypeRef>{Other, Other, Other},
                               std::vector<TypeRef>{Signed, Other, Signed}}) {
      auto Indirect = *Hint;
      Indirect.ReturnType = NdType::makeStruct(Fields);
      EXPECT_TRUE(sourceAggregateMembers(Indirect.ReturnType).empty());
      ASSERT_TRUE(validateSourceABI(Indirect, Error)) << Error;
      ASSERT_TRUE(assignDarwinFixedSourceABI(Indirect, Arch::AArch64, Error))
          << Error;
      EXPECT_EQ(Indirect.ReturnLocation.Kind,
                SourceABICarrierKind::IndirectResultPointer);
      EXPECT_EQ(Indirect.ReturnLocation.RegisterOffset,
                TRI.indirectResultReg());
      EXPECT_TRUE(Indirect.ReturnComponents.empty());
    }
  }
  auto Unsupported = *Hint;
  EXPECT_FALSE(assignDarwinObjCSourceABI(Unsupported, Arch::AArch64, Error));
  Unsupported = *Hint;
  EXPECT_FALSE(assignDarwinObjCSourceABI(Unsupported, Arch::X64, Error));
  Unsupported = *Hint;
  EXPECT_FALSE(assignDarwinScalarSourceABI(Unsupported, Arch::AArch64, Error));
  Unsupported = *Hint;
  EXPECT_FALSE(assignDarwinSwiftSourceABI(Unsupported, Arch::AArch64, Error));
  auto WithInput = *Hint;
  WithInput.Parameters.push_back({{}, Hint->ReturnType});
  ASSERT_TRUE(assignDarwinFixedSourceABI(WithInput, Arch::AArch64, Error));
  EXPECT_TRUE(WithInput.Parameters.back().IndirectByValue);
  EXPECT_TRUE(validateSourceABI(WithInput, Error));
  for (unsigned Mutation = 0; Mutation != 9; ++Mutation) {
    SCOPED_TRACE(Mutation);
    auto Bad = *Hint;
    switch (Mutation) {
    case 0:
      Bad.ReturnLocation.RegisterOffset = TRI.IntReturnReg;
      break;
    case 1:
      Bad.ReturnLocation.ValueBytes = 24;
      break;
    case 2:
      Bad.ReturnLocation.EntryStackOffset = 8;
      break;
    case 3:
      Bad.ReturnLocation.ExtendTo32Bits = true;
      break;
    case 4:
      Bad.ReturnComponents.push_back(Bad.Parameters[0].Location);
      break;
    case 5:
      Bad.ReturnType = NdType::makeStruct(
          {NdType::makeFloat(8), NdType::makeFloat(8), NdType::makeFloat(8)});
      break;
    case 6:
      Bad.ReturnType = NdType::makeInt(8);
      break;
    case 7:
      Bad.Parameters[0].Location.RegisterOffset = TRI.indirectResultReg();
      break;
    case 8:
      Bad.Architecture = Arch::X64;
      break;
    }
    EXPECT_FALSE(validateSourceABI(Bad, Error));
  }
}

TEST(SourceAggregate, SixDoubleResultsUseDarwinArm64IndirectPointerOnly) {
  const auto Double = NdType::makeFloat(8);
  const auto Transform =
      NdType::makeStruct({Double, Double, Double, Double, Double, Double});
  ASSERT_EQ(Transform->Size, 48U);
  ASSERT_EQ(sourceAggregateMembers(Transform).size(), 6U);
  SourceFunctionTypeHint Hint;
  Hint.ReturnType = Transform;
  Hint.Parameters = {{"angle", Double}};
  std::string Error;
  ASSERT_TRUE(assignDarwinFixedSourceABI(Hint, Arch::AArch64, Error)) << Error;
  EXPECT_EQ(Hint.ReturnLocation.Kind,
            SourceABICarrierKind::IndirectResultPointer);
  EXPECT_EQ(Hint.ReturnLocation.RegisterOffset,
            getTargetRegInfo(Arch::AArch64).indirectResultReg());
  EXPECT_EQ(Hint.ReturnLocation.ValueBytes, 8U);
  EXPECT_TRUE(Hint.ReturnComponents.empty());
  ASSERT_EQ(sourceABIParameters(Hint).size(), 1U);
  EXPECT_EQ(Hint.Parameters[0].Location.Kind,
            SourceABICarrierKind::FloatingRegister);
  EXPECT_TRUE(validateSourceABI(Hint, Error)) << Error;

  auto Bad = Hint;
  Bad.ReturnLocation.RegisterOffset =
      getTargetRegInfo(Arch::AArch64).IntReturnReg;
  EXPECT_FALSE(validateSourceABI(Bad, Error));
  Bad = Hint;
  Bad.ReturnComponents.push_back({SourceABICarrierKind::FloatingRegister,
                                  getTargetRegInfo(Arch::AArch64).FPReturnReg,
                                  0, 8});
  EXPECT_FALSE(validateSourceABI(Bad, Error));
  Bad = Hint;
  Bad.Parameters.push_back({"transform", Transform});
  EXPECT_TRUE(assignDarwinFixedSourceABI(Bad, Arch::AArch64, Error));
  EXPECT_TRUE(Bad.Parameters.back().IndirectByValue);
  Bad = Hint;
  EXPECT_FALSE(assignDarwinFixedSourceABI(Bad, Arch::X64, Error));
  Bad = Hint;
  EXPECT_FALSE(assignDarwinScalarSourceABI(Bad, Arch::AArch64, Error));
  Bad = Hint;
  EXPECT_FALSE(assignDarwinSwiftSourceABI(Bad, Arch::AArch64, Error));

  const auto FiveDoubles =
      NdType::makeStruct({Double, Double, Double, Double, Double});
  EXPECT_TRUE(sourceAggregateMembers(FiveDoubles).empty());
  const auto Float = NdType::makeFloat(4);
  const auto SixFloats =
      NdType::makeStruct({Float, Float, Float, Float, Float, Float});
  EXPECT_TRUE(sourceAggregateMembers(SixFloats).empty());
  const auto Mixed = NdType::makeStruct(
      {Double, Double, Double, Double, Double, NdType::makeInt(8)});
  EXPECT_TRUE(sourceAggregateMembers(Mixed).empty());
}

TEST(SourceAggregate,
     IndirectTransformParameterKeepsLogicalRecordAndPhysicalPointer) {
  for (unsigned Count : {6U, 16U}) {
    auto Record =
        NdType::makeStruct(std::vector<TypeRef>(Count, NdType::makeFloat(8)));
    auto H = declaration(Record);
    H.ReturnType = NdType::makeVoid();
    std::string Error;
    ASSERT_TRUE(assignDarwinObjCSourceABI(H, Arch::AArch64, Error)) << Error;
    EXPECT_TRUE(equalSourceTypes(H.Parameters[2].Type, Record));
    EXPECT_TRUE(H.Parameters[2].IndirectByValue);
    EXPECT_TRUE(hasIndirectSourceParameters(H));
    EXPECT_TRUE(H.Parameters[2].Components.empty());
    const auto Physical = sourceABIParameters(H);
    ASSERT_EQ(Physical.size(), 3U);
    EXPECT_EQ(Physical[2].Type->Kind, NdTypeKind::Ptr);
    EXPECT_TRUE(equalSourceTypes(Physical[2].Type->Pointee, Record));
    EXPECT_EQ(Physical[2].Location.ValueBytes, 8U);
    EXPECT_EQ(Physical[2].Location.RegisterOffset,
              getTargetRegInfo(Arch::AArch64).IntParamRegs[2]);
  }
}

TEST(SourceAggregate, IndirectRecordsShareIntegerBankAndNaturalStackSlots) {
  const auto &TRI = getTargetRegInfo(Arch::AArch64);
  for (unsigned Count : {6U, 16U})
    for (unsigned Prefix : {0U, 7U, 8U}) {
      SCOPED_TRACE(std::to_string(Count) + ":" + std::to_string(Prefix));
      const auto Record =
          NdType::makeStruct(std::vector<TypeRef>(Count, NdType::makeFloat(8)));
      SourceFunctionTypeHint H;
      H.ReturnType = Record;
      for (unsigned I = 0; I < Prefix; ++I)
        H.Parameters.push_back(
            {"word" + std::to_string(I), NdType::makeInt(8)});
      H.Parameters.push_back({"before", NdType::makeFloat(8)});
      H.Parameters.push_back({"first", Record});
      H.Parameters.push_back({"byte", NdType::makeInt(1)});
      H.Parameters.push_back({"second", Record});
      H.Parameters.push_back({"after", NdType::makeFloat(8)});
      std::string Error;
      ASSERT_TRUE(assignDarwinFixedSourceABI(H, Arch::AArch64, Error)) << Error;
      const auto P = sourceABIParameters(H);
      ASSERT_EQ(P.size(), Prefix + 5U);
      EXPECT_EQ(P[Prefix].Location.RegisterOffset, TRI.FPParamRegs[0]);
      EXPECT_EQ(P.back().Location.RegisterOffset, TRI.FPParamRegs[1]);
      EXPECT_EQ(H.ReturnLocation.Kind,
                SourceABICarrierKind::IndirectResultPointer);
      EXPECT_EQ(H.ReturnLocation.RegisterOffset, TRI.indirectResultReg());
      const auto &First = P[Prefix + 1].Location;
      const auto &Byte = P[Prefix + 2].Location;
      const auto &Second = P[Prefix + 3].Location;
      if (Prefix < 8) {
        EXPECT_EQ(First.Kind, SourceABICarrierKind::IntegerRegister);
        EXPECT_EQ(First.RegisterOffset, TRI.IntParamRegs[Prefix]);
      } else {
        EXPECT_EQ(First.Kind, SourceABICarrierKind::Stack);
        EXPECT_EQ(First.EntryStackOffset, 0);
      }
      EXPECT_EQ(First.ValueBytes, 8U);
      EXPECT_EQ(Second.ValueBytes, 8U);
      if (!Prefix) {
        EXPECT_EQ(Byte.RegisterOffset, TRI.IntParamRegs[1]);
        EXPECT_TRUE(Byte.ExtendTo32Bits);
        EXPECT_EQ(Second.RegisterOffset, TRI.IntParamRegs[2]);
      } else {
        EXPECT_EQ(Byte.Kind, SourceABICarrierKind::Stack);
        EXPECT_EQ(Byte.EntryStackOffset, Prefix == 7 ? 0 : 8);
        EXPECT_EQ(Byte.ValueBytes, 1U);
        EXPECT_FALSE(Byte.ExtendTo32Bits);
        EXPECT_EQ(Second.Kind, SourceABICarrierKind::Stack);
        EXPECT_EQ(Second.EntryStackOffset, Prefix == 7 ? 8 : 16);
      }
      EXPECT_TRUE(validateSourceABI(H, Error)) << Error;
      EXPECT_EQ(P[Prefix + 1].ParameterIndex, Prefix + 1);
      EXPECT_EQ(P[Prefix + 1].ByteOffset, 0U);
    }
}

TEST(SourceAggregate, IndirectRecordsRejectPartialOrIncompatibleCarriers) {
  const auto &TRI = getTargetRegInfo(Arch::AArch64);
  for (unsigned Count : {6U, 16U}) {
    const auto Record =
        NdType::makeStruct(std::vector<TypeRef>(Count, NdType::makeFloat(8)));
    auto H = declaration(Record);
    H.ReturnType = NdType::makeVoid();
    std::string Error;
    ASSERT_TRUE(assignDarwinObjCSourceABI(H, Arch::AArch64, Error));
    for (unsigned Mutation = 0; Mutation != 23; ++Mutation) {
      SCOPED_TRACE(std::to_string(Count) + ":" + std::to_string(Mutation));
      auto Bad = H;
      auto &P = Bad.Parameters[2];
      switch (Mutation) {
      case 0:
        P.IndirectByValue = false;
        break;
      case 1:
        P.Type = NdType::makePtr(Record);
        break;
      case 2:
        P.Type = NdType::makeInt(8);
        break;
      case 3:
        P.Type = quad();
        break;
      case 4:
        P.Type =
            NdType::makeStruct(std::vector<TypeRef>(5, NdType::makeFloat(8)));
        break;
      case 5:
        P.Type =
            NdType::makeStruct(std::vector<TypeRef>(6, NdType::makeFloat(4)));
        break;
      case 6:
        P.Components.push_back(P.Location);
        break;
      case 7:
        P.Location.ValueBytes = 4;
        break;
      case 8:
        P.Location.ValueBytes = Record->Size;
        break;
      case 9:
        P.Location.RegisterOffset = TRI.IntParamRegs[0];
        break;
      case 10:
        P.Location.RegisterOffset = TRI.indirectResultReg();
        break;
      case 11:
        P.Location.RegisterOffset = 20 * 8;
        break;
      case 12:
        P.Location.Kind = SourceABICarrierKind::IndirectResultPointer;
        break;
      case 13:
        P.Location = {SourceABICarrierKind::FloatingRegister,
                      TRI.FPParamRegs[0], 0, 8};
        break;
      case 14:
        P.Location.ExtendTo32Bits = true;
        break;
      case 15:
        P.Location.EntryStackOffset = 8;
        break;
      case 16:
        P.Location = {SourceABICarrierKind::Stack, 0, 4, 8};
        break;
      case 17:
        P.Location = {SourceABICarrierKind::Stack, 0, -8, 8};
        break;
      case 18:
        P.Location = {SourceABICarrierKind::Stack, 0, 4096, 8};
        break;
      case 19:
        Bad.Architecture = Arch::X64;
        break;
      case 20:
        Bad.Convention = SourceFunctionTypeHint::ConventionKind::Swift;
        break;
      case 21:
        P.TheRole = SourceParameterTypeHint::Role::SwiftContext;
        break;
      case 22: {
        P.Type = NdType::makeStruct(
            std::vector<TypeRef>(Count, NdType::makeFloat(8)));
        P.Type->FieldOffsets.back() -= 8;
        break;
      }
      }
      if (Mutation == 4 || Mutation == 5) {
        // Natural non-HFA records use the same indirect pointer carrier.
        EXPECT_TRUE(validateSourceABI(Bad, Error)) << Error;
        EXPECT_FALSE(sourceABIParameters(Bad).empty());
      } else {
        EXPECT_FALSE(validateSourceABI(Bad, Error));
        EXPECT_FALSE(Error.empty());
        EXPECT_TRUE(sourceABIParameters(Bad).empty());
      }
      EXPECT_FALSE(equalSourceABIs(H, Bad));
    }
    auto Stack = H;
    Stack.Parameters[2].Location = {SourceABICarrierKind::Stack, 0, 0, 8};
    ASSERT_TRUE(validateSourceABI(Stack, Error));
    Stack.Parameters.push_back(Stack.Parameters[2]);
    EXPECT_FALSE(validateSourceABI(Stack, Error));
    EXPECT_TRUE(sourceABIParameters(Stack).empty());
    auto X64 = H, Swift = H, Scalar = H;
    EXPECT_FALSE(assignDarwinFixedSourceABI(X64, Arch::X64, Error));
    EXPECT_FALSE(assignDarwinSwiftSourceABI(Swift, Arch::AArch64, Error));
    EXPECT_FALSE(assignDarwinScalarSourceABI(Scalar, Arch::AArch64, Error));
  }
}

TEST(SourceAggregate, ReassigningDirectParametersClearsIndirectCopyMode) {
  for (auto Type :
       {quad(), NdType::makePtr(NdType::makeVoid()), NdType::makeInt(1)}) {
    auto H = declaration(Type);
    H.ReturnType = NdType::makeVoid();
    H.Parameters[2].IndirectByValue = true;
    std::string Error;
    ASSERT_TRUE(assignDarwinFixedSourceABI(H, Arch::AArch64, Error)) << Error;
    EXPECT_FALSE(hasIndirectSourceParameters(H));
    EXPECT_TRUE(validateSourceABI(H, Error));
  }
}

TEST(SourceAggregate,
     IndirectCopyABIAloneDoesNotBindSourceCallsOrFrameBorrows) {
  for (unsigned Count : {6U, 16U}) {
    const auto Record =
        NdType::makeStruct(std::vector<TypeRef>(Count, NdType::makeFloat(8)));
    auto H = declaration(Record);
    H.ReturnType = NdType::makeVoid();
    std::string Error;
    ASSERT_TRUE(assignDarwinFixedSourceABI(H, Arch::AArch64, Error));
    SourceFrameEffects Effect;
    Effect.ReadOnlyFrameParameters.emplace(2, Record->Size);
    EXPECT_FALSE(sourceFrameEffectsMatchABI(Effect, H));
    Effect.ReadOnlyFrameParameters.clear();
    Effect.WritableFrameParameters.emplace(2, Record->Size);
    EXPECT_FALSE(sourceFrameEffectsMatchABI(Effect, H));

    LowFunc Low;
    Low.Entry = 0x1000;
    LowBlock Block;
    Block.Id = 0;
    Block.StartAddr = 0x1000;
    Block.EndAddr = 0x1008;
    LowOp Call;
    Call.Opcode = NdOp::CALL;
    Call.Addr = 0x1000;
    Call.addInput(NdVar::cst(0x2000, 8));
    LowOp Return;
    Return.Opcode = NdOp::RETURN;
    Return.Addr = 0x1004;
    Block.Ops = {Call, Return};
    Low.Blocks = {Block};
    std::map<va_t, SourceFunctionTypeHint> Hints{{0x2000, H}};
    LowToMedConverter Converter;
    Converter.setSourceCallHintsEnabled(true);
    Converter.setSourceCalleeTypeHints(&Hints);
    auto Med = Converter.convert(Low, Arch::AArch64, BinaryFormat::MachO);
    size_t Calls = 0;
    for (const auto &B : Med.Blocks)
      for (const auto &Op : B.Ops)
        if (Op.Opcode == NdOp::CALL) {
          ++Calls;
          EXPECT_EQ(Op.Addr, Call.Addr);
          EXPECT_FALSE(Op.SourceCallHint);
          EXPECT_EQ(Op.NumInputs, 1U);
        }
    EXPECT_EQ(Calls, 1U);
    Med.SourceTypeHint = H;
    inferMedTypes(Med, Arch::AArch64);
    EXPECT_FALSE(Med.SourceTypeHint);
    EXPECT_FALSE(Med.SourceParametersBound);
  }
}

TEST(SourceAggregate, HighCRejectsUnprovedIndirectCopyEntriesAndCalls) {
  for (unsigned Count : {6U, 16U}) {
    auto H = declaration(
        NdType::makeStruct(std::vector<TypeRef>(Count, NdType::makeFloat(8))));
    H.ReturnType = NdType::makeVoid();
    std::string Error;
    ASSERT_TRUE(assignDarwinFixedSourceABI(H, Arch::AArch64, Error));
    HighFunc F;
    F.Entry = 0x1000;
    F.Name = "unproved_record_copy";
    F.ReturnType = NdType::makeVoid();
    HighStmt Return;
    Return.Kind = StmtKind::Return;
    F.Body = {Return};
    F.SourceTypeHint = H;
    for (const auto &P : H.Parameters)
      F.Params.push_back({P.Name, P.Type});
    CEmitterOptions Options;
    Options.TheArch = Arch::AArch64;
    std::string C;
    llvm::raw_string_ostream Out(C);
    EXPECT_THROW(HighCEmitter().emit({F}, Out, Options), std::invalid_argument);
    F.SourceTypeHint.reset();
    F.Params.clear();
    auto Call = HighExpr::makeCall("consume_transform", 0x2000,
                                   {HighExpr::makeConst(0, 8),
                                    HighExpr::makeConst(0, 8),
                                    HighExpr::makeConst(0x8000, 8)});
    auto Binding = std::make_shared<SourceCallTypeHint>();
    Binding->CallKind = SourceCallTypeHint::Kind::Native;
    Binding->Signature = H;
    Binding->TargetAddress = 0x2000;
    Binding->TargetName = "consume_transform";
    Call->Type = NdType::makeVoid();
    Call->SourceCallHint = Binding;
    HighStmt Invoke;
    Invoke.Kind = StmtKind::Call;
    Invoke.CallExpr = Call;
    F.Body.insert(F.Body.begin(), Invoke);
    EXPECT_THROW(HighCEmitter().emit({F}, Out, Options), std::invalid_argument);
  }
}

TEST(SourceAggregate, IndirectResultEntryRequiresASeparateStorageProof) {
  auto Hint =
      parseObjCMethodEncoding("operatingSystemVersion", "{?=qqq}16@0:8");
  ASSERT_TRUE(Hint);
  std::string Error;
  ASSERT_TRUE(assignDarwinFixedSourceABI(*Hint, Arch::AArch64, Error));
  MedFunc Function;
  Function.SourceTypeHint = *Hint;
  inferMedTypes(Function, Arch::AArch64);
  EXPECT_FALSE(Function.SourceTypeHint);
  EXPECT_FALSE(Function.SourceParametersBound);
}

TEST(SourceAggregate,
     NarrowLeadingWordRecordUsesDistinctIntegerReturnCarriers) {
  const auto Record = NdType::makeStruct(
      {NdType::makeInt(4, false), NdType::makeInt(8, false)});
  ASSERT_TRUE(Record);
  const auto Members = sourceAggregateMembers(Record);
  ASSERT_EQ(Members.size(), 2U);
  EXPECT_EQ(Members[0].ByteOffset, 0U);
  EXPECT_EQ(Members[0].Type->Size, 4U);
  EXPECT_EQ(Members[1].ByteOffset, 8U);
  EXPECT_EQ(Members[1].Type->Size, 8U);

  for (const auto Architecture : {Arch::AArch64, Arch::X64}) {
    auto Hint = parseObjCMethodEncoding("preferredPixelFormat:",
                                        "{SDImagePixelFormat=IQ}20@0:8B16");
    ASSERT_TRUE(Hint);
    std::string Error;
    ASSERT_TRUE(assignDarwinObjCSourceABI(*Hint, Architecture, Error)) << Error;
    ASSERT_EQ(Hint->ReturnComponents.size(), 2U);
    const auto &TRI = getTargetRegInfo(Architecture);
    EXPECT_EQ(Hint->ReturnComponents[0].RegisterOffset, TRI.IntReturnRegs[0]);
    EXPECT_EQ(Hint->ReturnComponents[0].ValueBytes, 4U);
    EXPECT_EQ(Hint->ReturnComponents[1].RegisterOffset, TRI.IntReturnRegs[1]);
    EXPECT_EQ(Hint->ReturnComponents[1].ValueBytes, 8U);
    EXPECT_TRUE(validateSourceABI(*Hint, Error)) << Error;

    auto Bad = *Hint;
    Bad.ReturnComponents[0].ValueBytes = 8;
    EXPECT_FALSE(validateSourceABI(Bad, Error));

    SourceFunctionTypeHint ParameterHint;
    ParameterHint.ReturnType = NdType::makeVoid();
    ParameterHint.Parameters = {{"value", Record}};
    ASSERT_TRUE(assignDarwinFixedSourceABI(ParameterHint, Architecture, Error))
        << Error;
    ASSERT_EQ(ParameterHint.Parameters[0].Components.size(), 2U);
    const auto Physical = sourceABIParameters(ParameterHint);
    ASSERT_EQ(Physical.size(), 2U);
    EXPECT_EQ(Physical[0].ByteOffset, 0U);
    EXPECT_EQ(Physical[0].Location.ValueBytes, 4U);
    EXPECT_EQ(Physical[1].ByteOffset, 8U);
    EXPECT_EQ(Physical[1].Location.ValueBytes, 8U);
  }
}

TEST(SourceAggregate,
     NarrowLeadingWordRecordCallExtractsFieldsAtNaturalOffsets) {
  for (const auto Architecture : {Arch::AArch64, Arch::X64}) {
    SourceFunctionTypeHint Hint;
    Hint.ReturnType = NdType::makeStruct(
        {NdType::makeInt(4, false), NdType::makeInt(8, false)});
    std::string Error;
    ASSERT_TRUE(assignDarwinFixedSourceABI(Hint, Architecture, Error)) << Error;

    LowFunc Low;
    Low.Entry = 0x1000;
    LowBlock Block;
    Block.Id = 0;
    Block.StartAddr = 0x1000;
    Block.EndAddr = 0x1008;
    LowOp Call;
    Call.Opcode = NdOp::CALL;
    Call.Addr = 0x1000;
    Call.addInput(NdVar::cst(0x2000, 8));
    LowOp Return;
    Return.Opcode = NdOp::RETURN;
    Return.Addr = 0x1004;
    Block.Ops = {Call, Return};
    Low.Blocks = {Block};
    std::map<va_t, SourceFunctionTypeHint> Hints{{0x2000, Hint}};
    LowToMedConverter Converter;
    Converter.setSourceCallHintsEnabled(true);
    Converter.setSourceCalleeTypeHints(&Hints);
    const auto Med = Converter.convert(Low, Architecture, BinaryFormat::MachO);
    ASSERT_GE(Med.Blocks[0].Ops.size(), 4U);
    const auto &BoundCall = Med.Blocks[0].Ops[0];
    ASSERT_TRUE(BoundCall.SourceCallHint);
    ASSERT_EQ(BoundCall.Output.Size, 16U);
    std::map<uint64_t, uint16_t> Extracts;
    for (const auto &Operation : Med.Blocks[0].Ops)
      if (Operation.Opcode == NdOp::SUBBYTES && Operation.NumInputs == 2 &&
          Operation.Inputs[0] == BoundCall.Output &&
          Operation.Inputs[1].isConst())
        Extracts.emplace(Operation.Inputs[1].ConstVal, Operation.Output.Size);
    EXPECT_EQ(Extracts, (std::map<uint64_t, uint16_t>{{0, 4}, {8, 8}}));
  }
}

TEST(SourceAggregate, SwiftFourWordCallPreservesEveryReturnCarrier) {
  const auto Word = NdType::makeInt(8, false);
  const auto Record = NdType::makeStruct({Word, Word, Word, Word});
  SourceFunctionTypeHint Hint;
  Hint.ReturnType = Record;
  std::string Error;
  ASSERT_TRUE(assignDarwinSwiftSourceABI(Hint, Arch::AArch64, Error)) << Error;

  LowFunc Low;
  Low.Entry = 0x1000;
  Low.Name = "swift_four_word_call";
  LowBlock Block;
  Block.Id = 0;
  Block.StartAddr = 0x1000;
  Block.EndAddr = 0x1008;
  LowOp Call;
  Call.Opcode = NdOp::CALL;
  Call.Addr = 0x1000;
  Call.addInput(NdVar::cst(0x2000, 8));
  LowOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = 0x1004;
  Block.Ops = {Call, Return};
  Low.Blocks = {Block};
  std::map<va_t, SourceFunctionTypeHint> Hints{{0x1000, Hint}, {0x2000, Hint}};
  LowToMedConverter Converter;
  Converter.setSourceCallHintsEnabled(true);
  Converter.setSourceCalleeTypeHints(&Hints);
  auto Med = Converter.convert(Low, Arch::AArch64, BinaryFormat::MachO);
  ASSERT_FALSE(Med.Blocks.empty());
  ASSERT_FALSE(Med.Blocks.front().Ops.empty());
  const auto &BoundCall = Med.Blocks.front().Ops.front();
  ASSERT_TRUE(BoundCall.SourceCallHint);
  EXPECT_EQ(BoundCall.Output.Size, 32U);
  std::map<uint64_t, uint16_t> Extracts;
  for (const auto &Operation : Med.Blocks.front().Ops)
    if (Operation.Opcode == NdOp::SUBBYTES && Operation.NumInputs == 2 &&
        Operation.Inputs[0] == BoundCall.Output &&
        Operation.Inputs[1].isConst())
      Extracts.emplace(Operation.Inputs[1].ConstVal, Operation.Output.Size);
  EXPECT_EQ(Extracts,
            (std::map<uint64_t, uint16_t>{{0, 8}, {8, 8}, {16, 8}, {24, 8}}));

  Med.SourceTypeHint = Hint;
  recoverCallAbi(Med, Arch::AArch64, {});
  inferMedTypes(Med, Arch::AArch64);
  const auto High = MedToHighConverter().convert(Med, Arch::AArch64);
  std::string C;
  llvm::raw_string_ostream OS(C);
  CEmitterOptions Options;
  Options.TheArch = Arch::AArch64;
  ASSERT_TRUE(HighCEmitter().emit({High}, OS, Options));
  OS.flush();
  EXPECT_NE(C.find("swiftcall"), std::string::npos) << C;
  EXPECT_NE(C.find("field_3"), std::string::npos) << C;
}

TypeRef swiftBooleanTuple() {
  const auto Boolean = NdType::makeInt(1, false);
  Boolean->SourceName = kSourceBooleanCType;
  return NdType::makeStruct({NdType::makeInt(8, false),
                             NdType::makePtr(NdType::makeVoid()), Boolean});
}

TEST(SourceAggregate, SwiftBooleanTupleKeepsOneBitAndExcludesPadding) {
  for (const auto A : {Arch::AArch64, Arch::X64}) {
    SourceFunctionTypeHint Hint;
    Hint.ReturnType = swiftBooleanTuple();
    std::string Error;
    ASSERT_TRUE(assignDarwinSwiftSourceABI(Hint, A, Error)) << Error;
    ASSERT_TRUE(validateSourceABI(Hint, Error)) << Error;
    const auto Members = sourceAggregateMembers(Hint.ReturnType);
    ASSERT_EQ(Members.size(), 3U);
    ASSERT_EQ(Hint.ReturnComponents.size(), 3U);
    EXPECT_EQ(Hint.ReturnType->Size, 24U);
    for (unsigned I = 0; I != 3; ++I) {
      EXPECT_EQ(Members[I].ByteOffset, I * 8);
      EXPECT_EQ(Hint.ReturnComponents[I].ValueBytes, I == 2 ? 1U : 8U);
      EXPECT_FALSE(Hint.ReturnComponents[I].ExtendTo32Bits);
    }
    EXPECT_EQ(Hint.ReturnComponents[2].Kind,
              SourceABICarrierKind::BooleanRegister);
    EXPECT_EQ(typeToC(Members[2].Type), "_Bool");
    EXPECT_FALSE(equalSourceTypes(Members[2].Type, NdType::makeInt(1, false)));
    EXPECT_NE(typeToC(Hint.ReturnType).find("b1"), std::string::npos);
    for (unsigned Mutation = 0; Mutation != 13; ++Mutation) {
      auto Bad = Hint;
      switch (Mutation) {
      case 0:
        Bad.ReturnComponents[2].Kind = SourceABICarrierKind::IntegerRegister;
        break;
      case 1:
        Bad.ReturnComponents[2].ValueBytes = 8;
        break;
      case 2:
        Bad.ReturnComponents[2].ExtendTo32Bits = true;
        break;
      case 3:
        Bad.ReturnComponents[2].RegisterOffset =
            Bad.ReturnComponents[1].RegisterOffset;
        break;
      case 4:
        Bad.ReturnComponents.pop_back();
        break;
      case 5:
        Bad.ReturnComponents[2].EntryStackOffset = 16;
        break;
      case 6:
        Bad.Convention = SourceFunctionTypeHint::ConventionKind::C;
        break;
      case 7:
        Bad.ReturnType = NdType::makeStruct(
            {Members[0].Type, Members[1].Type, NdType::makeInt(1, false)});
        break;
      case 8:
        Bad.ReturnType = NdType::makeStruct(
            {Members[0].Type, Members[1].Type, NdType::makeInt(8, false)});
        break;
      case 9:
        Bad.ReturnType = NdType::makeStruct(
            {NdType::makeStruct({Members[0].Type, Members[1].Type}),
             Members[2].Type});
        break;
      case 10:
        Bad.ReturnType = NdType::makeStruct({Members[0].Type,
                                             NdType::makePtr(Members[0].Type),
                                             Members[2].Type});
        break;
      case 11:
        Bad.ReturnLocation = Bad.ReturnComponents[0];
        break;
      case 12:
        Bad.ReturnComponents[0].ValueBytes = 4;
        break;
      }
      EXPECT_FALSE(validateSourceABI(Bad, Error)) << Mutation;
      if (Mutation >= 7 && Mutation <= 10)
        EXPECT_FALSE(assignDarwinSwiftSourceABI(Bad, A, Error)) << Mutation;
    }
    auto Bad = Hint;
    EXPECT_EQ(assignDarwinFixedSourceABI(Bad, A, Error), A == Arch::AArch64);
    if (A == Arch::AArch64) {
      EXPECT_EQ(Bad.ReturnLocation.Kind,
                SourceABICarrierKind::IndirectResultPointer);
      EXPECT_EQ(Bad.ReturnLocation.RegisterOffset,
                getTargetRegInfo(A).indirectResultReg());
      EXPECT_TRUE(Bad.ReturnComponents.empty());
    }
    EXPECT_FALSE(assignDarwinObjCSourceABI(Bad, A, Error));
    Bad.ReturnType = NdType::makeVoid();
    Bad.Parameters = {{"tuple", Hint.ReturnType}};
    EXPECT_FALSE(assignDarwinSwiftSourceABI(Bad, A, Error));
    Bad.Parameters = {{"bit", Members[2].Type}};
    EXPECT_FALSE(assignDarwinSwiftSourceABI(Bad, A, Error));
    EXPECT_FALSE(assignDarwinFixedSourceABI(Bad, A, Error));
    Bad.Parameters.clear();
    Bad.ReturnType = Members[2].Type;
    EXPECT_FALSE(assignDarwinSwiftSourceABI(Bad, A, Error));
  }
}

TEST(SourceAggregate, SwiftBooleanTupleCallRetainsUnknownPhysicalBits) {
  for (const auto A : {Arch::AArch64, Arch::X64}) {
    SourceFunctionTypeHint Hint;
    Hint.ReturnType = swiftBooleanTuple();
    std::string Error;
    ASSERT_TRUE(assignDarwinSwiftSourceABI(Hint, A, Error)) << Error;
    const auto BitRegister = Hint.ReturnComponents[2].RegisterOffset;
    LowFunc Low;
    Low.Entry = 0x1000;
    Low.Name = "swift_boolean_tuple";
    LowBlock Block;
    Block.Id = 0;
    Block.StartAddr = 0x1000;
    Block.EndAddr = 0x1008;
    LowOp Call;
    Call.Opcode = NdOp::CALL;
    Call.Addr = 0x1000;
    Call.addInput(NdVar::cst(0x2000, 8));
    LowOp Return;
    Return.Opcode = NdOp::RETURN;
    Return.Addr = 0x1004;
    Block.Ops = {Call, Return};
    Low.Blocks = {Block};
    std::map<va_t, SourceFunctionTypeHint> Hints{{0x1000, Hint},
                                                 {0x2000, Hint}};
    LowToMedConverter Converter;
    Converter.setSourceCallHintsEnabled(true);
    Converter.setSourceCalleeTypeHints(&Hints);
    auto Med = Converter.convert(Low, A, BinaryFormat::MachO);
    ASSERT_EQ(Med.Blocks.size(), 1U);
    const auto &Ops = Med.Blocks.front().Ops;
    const auto Bound = std::find_if(Ops.begin(), Ops.end(), [](const auto &Op) {
      return Op.Opcode == NdOp::CALL;
    });
    ASSERT_NE(Bound, Ops.end());
    ASSERT_TRUE(Bound->SourceCallHint);
    EXPECT_EQ(Bound->Output.Size, 24U);
    std::map<uint64_t, uint16_t> Extracts;
    bool UnknownUpperBits = false;
    for (const auto &Op : Ops) {
      if (Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
          Op.Inputs[0] == Bound->Output && Op.Inputs[1].isConst())
        Extracts.emplace(Op.Inputs[1].ConstVal, Op.Output.Size);
      if (Op.Opcode == NdOp::INT_AND && Op.NumInputs == 2 &&
          Op.Inputs[1].isConst() && Op.Inputs[1].ConstVal == ~uint64_t(1)) {
        EXPECT_EQ(Op.Inputs[0].RegOff, BitRegister);
        EXPECT_EQ(Op.Inputs[0].Size, 8U);
        UnknownUpperBits =
            std::any_of(Med.CallClobbers.begin(), Med.CallClobbers.end(),
                        [&](const auto &Clobber) {
                          return Clobber.Value == Op.Inputs[0] &&
                                 Clobber.CallSiteId == Bound->CallSiteId;
                        });
      }
    }
    EXPECT_EQ(Extracts,
              (std::map<uint64_t, uint16_t>{{0, 8}, {8, 8}, {16, 1}}));
    EXPECT_TRUE(UnknownUpperBits);
    Med.SourceTypeHint = Hint;
    recoverCallAbi(Med, A, {});
    inferMedTypes(Med, A);
    const auto High = MedToHighConverter().convert(Med, A);
    std::string C;
    llvm::raw_string_ostream OS(C);
    CEmitterOptions Options;
    Options.TheArch = A;
    ASSERT_TRUE(HighCEmitter().emit({High}, OS, Options));
    EXPECT_NE(C.find("_Bool field_2"), std::string::npos) << C;
    EXPECT_NE(C.find("swiftcall"), std::string::npos) << C;
  }
}

SourceFunctionTypeHint mixedSwiftDeclaration() {
  const auto Double = NdType::makeFloat(8);
  const auto Pointer = NdType::makePtr(NdType::makeVoid());
  SourceFunctionTypeHint Hint;
  Hint.ReturnType = NdType::makeStruct({Double, Double, Double, Pointer});
  Hint.Parameters = {{"first", Double},
                     {"second", Double},
                     {"third", Double},
                     {"code", Pointer},
                     {"context", Pointer}};
  return Hint;
}

TEST(SourceAggregate, SwiftMixedResultKeepsIndependentFloatingAndObjectBanks) {
  for (const auto A : {Arch::AArch64, Arch::X64}) {
    const auto &TRI = getTargetRegInfo(A);
    auto Hint = mixedSwiftDeclaration();
    std::string Error;
    ASSERT_TRUE(assignDarwinSwiftSourceABI(Hint, A, Error)) << Error;
    ASSERT_TRUE(validateSourceABI(Hint, Error)) << Error;
    ASSERT_EQ(Hint.ReturnComponents.size(), 4U);
    const auto Members = sourceAggregateMembers(Hint.ReturnType);
    ASSERT_EQ(Members.size(), 4U);
    for (size_t I = 0; I != 4; ++I) {
      const auto &Part = Hint.ReturnComponents[I];
      EXPECT_EQ(Part.Kind, I == 3 ? SourceABICarrierKind::IntegerRegister
                                  : SourceABICarrierKind::FloatingRegister);
      EXPECT_EQ(Part.RegisterOffset,
                I == 3 ? TRI.IntReturnReg : TRI.FPParamRegs[I]);
      EXPECT_EQ(Part.ValueBytes, 8U);
      EXPECT_EQ(Members[I].ByteOffset, I * 8);
    }
    const auto Parameters = sourceABIParameters(Hint);
    ASSERT_EQ(Parameters.size(), 5U);
    for (size_t I = 0; I != 5; ++I)
      EXPECT_EQ(Parameters[I].Location.RegisterOffset,
                I < 3 ? TRI.FPParamRegs[I] : TRI.IntParamRegs[I - 3]);
    for (unsigned Mutation = 0; Mutation != 15; ++Mutation) {
      auto Bad = Hint;
      switch (Mutation) {
      case 0:
        Bad.ReturnComponents.pop_back();
        break;
      case 1:
        Bad.ReturnComponents[1] = Bad.ReturnComponents[0];
        break;
      case 2:
        Bad.ReturnComponents[3] = Bad.ReturnComponents[2];
        break;
      case 3:
        Bad.ReturnComponents[3].RegisterOffset = TRI.IntParamRegs[1];
        break;
      case 4:
        Bad.ReturnComponents[1].ValueBytes = 4;
        break;
      case 5:
        Bad.ReturnComponents[2].EntryStackOffset = 8;
        break;
      case 6:
        Bad.ReturnComponents[3].ExtendTo32Bits = true;
        break;
      case 7:
        Bad.ReturnComponents[0].Kind = SourceABICarrierKind::Stack;
        break;
      case 8:
        Bad.ReturnLocation = Bad.ReturnComponents[3];
        break;
      case 9:
        Bad.Convention = SourceFunctionTypeHint::ConventionKind::C;
        break;
      case 10:
        Bad.Parameters[0].Location.ValueBytes = 4;
        break;
      case 11:
        Bad.Parameters[4].Location = Bad.Parameters[3].Location;
        break;
      case 12:
        Bad.Architecture = A == Arch::AArch64 ? Arch::X64 : Arch::AArch64;
        break;
      case 13:
        Bad.ReturnType = NdType::makePtr(NdType::makeVoid());
        break;
      case 14:
        Bad.ReturnLocation = {SourceABICarrierKind::IndirectResultPointer,
                              TRI.indirectResultReg(), 0, 8};
        break;
      }
      EXPECT_FALSE(validateSourceABI(Bad, Error)) << Mutation;
      EXPECT_TRUE(sourceABIParameters(Bad).empty()) << Mutation;
    }
    auto Ordinary = mixedSwiftDeclaration();
    EXPECT_EQ(assignDarwinFixedSourceABI(Ordinary, A, Error),
              A == Arch::AArch64);
    if (A == Arch::AArch64) {
      EXPECT_EQ(Ordinary.ReturnLocation.Kind,
                SourceABICarrierKind::IndirectResultPointer);
      EXPECT_EQ(Ordinary.ReturnLocation.RegisterOffset,
                TRI.indirectResultReg());
      EXPECT_TRUE(Ordinary.ReturnComponents.empty());
    }
    Ordinary = mixedSwiftDeclaration();
    EXPECT_FALSE(assignDarwinObjCSourceABI(Ordinary, A, Error));
    auto Parameter = mixedSwiftDeclaration();
    Parameter.Parameters.push_back({"record", Parameter.ReturnType});
    EXPECT_FALSE(assignDarwinSwiftSourceABI(Parameter, A, Error));
    EXPECT_EQ(assignDarwinFixedSourceABI(Parameter, A, Error),
              A == Arch::AArch64);
    if (A == Arch::AArch64) {
      EXPECT_EQ(Parameter.ReturnLocation.Kind,
                SourceABICarrierKind::IndirectResultPointer);
      EXPECT_TRUE(Parameter.Parameters.back().IndirectByValue);
    }
  }
}

TEST(SourceAggregate, SwiftMixedResultRejectsUnprovedRecordShapes) {
  for (const auto A : {Arch::AArch64, Arch::X64}) {
    for (unsigned Mutation = 0; Mutation != 11; ++Mutation) {
      auto Hint = mixedSwiftDeclaration();
      auto Fields = Hint.ReturnType->Fields;
      switch (Mutation) {
      case 0:
        Fields[0] = NdType::makeFloat(4);
        break;
      case 1:
        Fields[1] = NdType::makeInt(8);
        break;
      case 2:
        std::swap(Fields[0], Fields[3]);
        break;
      case 3:
        Fields.pop_back();
        break;
      case 4:
        Fields.push_back(NdType::makeFloat(8));
        break;
      case 5:
        Fields[3] = NdType::makeInt(8);
        break;
      case 6:
        Fields[3] = NdType::makePtr(NdType::makeInt(8));
        break;
      case 7:
        Fields = {NdType::makeStruct(Fields)};
        break;
      default:
        break;
      }
      Hint.ReturnType = NdType::makeStruct(Fields);
      if (Mutation == 8)
        Hint.ReturnType->FieldOffsets[2] = 8;
      if (Mutation == 9)
        Hint.ReturnType->Size = 40;
      if (Mutation == 10)
        Hint.ReturnType->Alignment = 4;
      std::string Error;
      EXPECT_FALSE(assignDarwinSwiftSourceABI(Hint, A, Error)) << Mutation;
    }
  }
}

TEST(SourceAggregate, SwiftMixedCallAndReturnPreserveAllFourTypedFields) {
  for (const auto A : {Arch::AArch64, Arch::X64})
    for (bool ObserveFullCarriers : {false, true}) {
      SCOPED_TRACE(static_cast<unsigned>(A));
      SCOPED_TRACE(ObserveFullCarriers);
      const auto &TRI = getTargetRegInfo(A);
      auto Hint = mixedSwiftDeclaration();
      std::string Error;
      ASSERT_TRUE(assignDarwinSwiftSourceABI(Hint, A, Error)) << Error;
      LowFunc Low;
      Low.Entry = 0x1000;
      Low.Name = "mixed_swift_forward";
      LowBlock Block;
      Block.Id = 0;
      Block.StartAddr = 0x1000;
      Block.EndAddr = 0x1008;
      LowOp Call;
      Call.Opcode = NdOp::CALL;
      Call.Addr = 0x1000;
      Call.addInput(NdVar::cst(0x2000, 8));
      LowOp Return;
      Return.Opcode = NdOp::RETURN;
      Return.Addr = 0x1004;
      Block.Ops.push_back(Call);
      if (ObserveFullCarriers)
        for (size_t I = 0; I != Hint.ReturnComponents.size(); ++I) {
          const auto &Location = Hint.ReturnComponents[I];
          if (Location.Kind != SourceABICarrierKind::FloatingRegister)
            continue;
          LowOp Store;
          Store.Opcode = NdOp::STORE;
          Store.Addr = Return.Addr;
          Store.addInput(NdVar::cst(
              kSwiftMixedCarrierSink + I * TRI.FPABIRegWidth, TRI.PointerSize));
          Store.addInput(
              NdVar::reg(Location.RegisterOffset, TRI.FPABIRegWidth));
          Block.Ops.push_back(Store);
        }
      Block.Ops.push_back(Return);
      Low.Blocks = {Block};
      std::map<va_t, SourceFunctionTypeHint> Hints{{0x1000, Hint},
                                                   {0x2000, Hint}};
      LowToMedConverter Converter;
      Converter.setSourceCallHintsEnabled(true);
      Converter.setSourceCalleeTypeHints(&Hints);
      auto Med = Converter.convert(Low, A, BinaryFormat::MachO);
      ASSERT_FALSE(Med.Blocks.empty());
      const auto CallIt = std::find_if(
          Med.Blocks.front().Ops.begin(), Med.Blocks.front().Ops.end(),
          [](const auto &Op) { return Op.Opcode == NdOp::CALL; });
      ASSERT_NE(CallIt, Med.Blocks.front().Ops.end());
      const auto &BoundCall = *CallIt;
      ASSERT_TRUE(BoundCall.SourceCallHint);
      EXPECT_EQ(BoundCall.NumInputs, 6U);
      EXPECT_EQ(BoundCall.Output.Size, 32U);
      std::map<uint64_t, MedVar> Extracts;
      for (const auto &Op : Med.Blocks.front().Ops)
        if (Op.Opcode == NdOp::SUBBYTES && Op.NumInputs == 2 &&
            Op.Inputs[0] == BoundCall.Output && Op.Inputs[1].isConst()) {
          EXPECT_EQ(Op.Output.Size, 8U);
          Extracts.emplace(Op.Inputs[1].ConstVal, Op.Output);
        }
      ASSERT_EQ(Extracts.size(), 4U);
      const auto &BoundReturn = Med.Blocks.front().Ops.back();
      ASSERT_EQ(BoundReturn.Opcode, NdOp::RETURN);
      ASSERT_EQ(BoundReturn.NumInputs, Hint.ReturnComponents.size());
      for (size_t I = 0; I != 4; ++I) {
        const auto &Value = Extracts.at(I * 8);
        EXPECT_EQ(BoundReturn.Inputs[I], Value);
        const auto &Location = Hint.ReturnComponents[I];
        if (Location.Kind == SourceABICarrierKind::IntegerRegister) {
          EXPECT_EQ(Value.Kind, MedVar::Reg);
          EXPECT_EQ(Value.RegOff, Location.RegisterOffset);
          continue;
        }
        EXPECT_EQ(Value.Kind, MedVar::Temp);
        unsigned Merges = 0;
        for (const auto &Op : Med.Blocks.front().Ops)
          if (Op.Opcode == NdOp::CONCAT && Op.NumInputs == 2 &&
              Op.Inputs[1] == Value) {
            EXPECT_EQ(Op.Output.Kind, MedVar::Reg);
            EXPECT_EQ(Op.Output.RegOff, Location.RegisterOffset);
            EXPECT_EQ(Op.Output.Size, 16U);
            EXPECT_EQ(Op.Inputs[0].Size, 8U);
            if (ObserveFullCarriers) {
              const auto Upper = std::find_if(
                  Med.Blocks.front().Ops.begin(), Med.Blocks.front().Ops.end(),
                  [&](const auto &Candidate) {
                    return Candidate.Output == Op.Inputs[0];
                  });
              ASSERT_NE(Upper, Med.Blocks.front().Ops.end());
              EXPECT_EQ(Upper->Opcode, NdOp::SUBBYTES);
              ASSERT_EQ(Upper->NumInputs, 2U);
              EXPECT_TRUE(Upper->Inputs[1].isConst());
              EXPECT_EQ(Upper->Inputs[1].ConstVal, Value.Size);
              EXPECT_TRUE(std::any_of(
                  Med.CallClobbers.begin(), Med.CallClobbers.end(),
                  [&](const auto &Clobber) {
                    return Clobber.Value == Upper->Inputs[0] &&
                           Clobber.CallSiteId == BoundCall.CallSiteId;
                  }));
              EXPECT_TRUE(std::any_of(Med.Blocks.front().Ops.begin(),
                                      Med.Blocks.front().Ops.end(),
                                      [&](const auto &Store) {
                                        return Store.Opcode == NdOp::STORE &&
                                               Store.NumInputs == 2 &&
                                               Store.Inputs[1] == Op.Output;
                                      }));
            }
            ++Merges;
          }
        // Scalar return reads may fold through CONCAT. A full-register consumer
        // must still receive the call's unknown upper lane, never zero padding.
        if (ObserveFullCarriers)
          EXPECT_EQ(Merges, 1U);
        else
          EXPECT_LE(Merges, 1U);
      }
      if (ObserveFullCarriers)
        continue;
      Med.SourceTypeHint = Hint;
      recoverCallAbi(Med, A, {});
      inferMedTypes(Med, A);
      ASSERT_TRUE(Med.SourceParametersBound);
      const auto High = MedToHighConverter().convert(Med, A);
      EXPECT_TRUE(equalSourceTypes(High.ReturnType, Hint.ReturnType));
      std::string C;
      llvm::raw_string_ostream OS(C);
      CEmitterOptions Options;
      Options.TheArch = A;
      ASSERT_TRUE(HighCEmitter().emit({High}, OS, Options));
      OS.flush();
      EXPECT_NE(C.find("swiftcall"), std::string::npos) << C;
      for (unsigned I = 0; I != 4; ++I)
        EXPECT_NE(C.find("field_" + std::to_string(I)), std::string::npos) << C;
      EXPECT_EQ(C.find("__asm__"), std::string::npos) << C;
    }
}

TEST(SourceAggregate, WordRecordSpillsKeepArchitectureSpecificBankState) {
  const auto Word = NdType::makeInt(8, false);
  for (Arch A : {Arch::AArch64, Arch::X64})
    for (unsigned Available : {0U, 1U, 2U}) {
      const auto &TRI = getTargetRegInfo(A);
      const size_t Prefix = TRI.IntParamRegs.size() - Available;
      auto H = declaration(NdType::makeStruct({Word, Word}));
      H.Parameters.insert(H.Parameters.begin() + 2, Prefix - 2,
                          {"leading", Word});
      H.Parameters.push_back({"single", NdType::makeStruct({Word})});
      H.Parameters.push_back({"tail", Word});
      H.Parameters.push_back({"floating", NdType::makeFloat(8)});
      std::string Error;
      ASSERT_TRUE(assignDarwinObjCSourceABI(H, A, Error)) << Error;
      const auto &Record = H.Parameters[Prefix];
      const bool Stack = Available < 2;
      const int64_t StackBase = A == Arch::X64 ? 8 : 0;
      ASSERT_EQ(Record.Components.size(), 2U);
      for (unsigned I = 0; I < 2; ++I) {
        EXPECT_EQ(Record.Components[I].Kind,
                  Stack ? SourceABICarrierKind::Stack
                        : SourceABICarrierKind::IntegerRegister);
        if (Stack)
          EXPECT_EQ(Record.Components[I].EntryStackOffset, StackBase + I * 8);
        else
          EXPECT_EQ(Record.Components[I].RegisterOffset,
                    TRI.IntParamRegs[Prefix + I]);
      }
      const auto &Single = H.Parameters[Prefix + 1].Components.front();
      if (A == Arch::X64 && Available == 1) {
        EXPECT_EQ(Single.Kind, SourceABICarrierKind::IntegerRegister);
        EXPECT_EQ(Single.RegisterOffset, TRI.IntParamRegs.back());
      } else {
        EXPECT_EQ(Single.Kind, SourceABICarrierKind::Stack);
        EXPECT_EQ(Single.EntryStackOffset, StackBase + (Stack ? 16 : 0));
      }
      EXPECT_EQ(H.Parameters[Prefix + 2].Location.Kind,
                SourceABICarrierKind::Stack);
      EXPECT_EQ(H.Parameters[Prefix + 2].Location.EntryStackOffset,
                Single.Kind == SourceABICarrierKind::Stack
                    ? Single.EntryStackOffset + 8
                    : StackBase + 16);
      EXPECT_EQ(H.Parameters.back().Location.RegisterOffset,
                TRI.FPParamRegs.front());
    }
}

TEST(SourceAggregate, WordRecordValidationRejectsIncompleteAndWrongBanks) {
  for (Arch A : {Arch::AArch64, Arch::X64}) {
    const auto &TRI = getTargetRegInfo(A);
    auto H = declaration(NdType::makeStruct(
        {NdType::makeInt(8), NdType::makePtr(NdType::makeVoid())}));
    std::string Error;
    ASSERT_TRUE(assignDarwinObjCSourceABI(H, A, Error));
    for (unsigned I = 0; I < 8; ++I) {
      auto Bad = H;
      switch (I) {
      case 0:
        Bad.ReturnComponents.pop_back();
        break;
      case 1:
        Bad.ReturnComponents[1] = Bad.ReturnComponents[0];
        break;
      case 2:
        Bad.ReturnComponents[0].RegisterOffset = TRI.IntParamRegs.back();
        break;
      case 3:
        Bad.ReturnComponents[1].Kind = SourceABICarrierKind::FloatingRegister;
        Bad.ReturnComponents[1].RegisterOffset = TRI.FPParamRegs[1];
        break;
      case 4:
        Bad.Parameters[2].Components[1].ValueBytes = 4;
        break;
      case 5:
        Bad.Parameters[2].Components[1] = {SourceABICarrierKind::Stack, 0, 8,
                                           8};
        break;
      case 6:
        Bad.Parameters[2].Components[0].ExtendTo32Bits = true;
        break;
      case 7:
        Bad.Parameters[2].Components[1] = Bad.Parameters[2].Components[0];
        break;
      }
      EXPECT_FALSE(validateSourceABI(Bad, Error)) << I;
      EXPECT_TRUE(sourceABIParameters(Bad).empty()) << I;
    }
  }
}

TEST(SourceAggregate, ValidationRejectsIncompleteAliasedAndStaleCarriers) {
  auto H = declaration(quad());
  std::string Error;
  ASSERT_TRUE(assignDarwinObjCSourceABI(H, Arch::AArch64, Error));
  for (unsigned I = 0; I < 10; ++I) {
    auto Bad = H;
    switch (I) {
    case 0:
      Bad.Parameters[2].Components.pop_back();
      break;
    case 1:
      Bad.Parameters[2].Components[1] = Bad.Parameters[2].Components[0];
      break;
    case 2:
      Bad.Parameters[2].Components[0].ValueBytes = 4;
      break;
    case 3:
      Bad.Parameters[2].Location = Bad.Parameters[2].Components[0];
      break;
    case 4:
      Bad.ReturnComponents[3].RegisterOffset =
          Bad.ReturnComponents[2].RegisterOffset;
      break;
    case 5:
      Bad.ReturnComponents[1].ExtendTo32Bits = true;
      break;
    case 6:
      Bad.Architecture = Arch::X64;
      break;
    case 7:
      Bad.ReturnType = NdType::makeInt(32);
      break;
    case 8:
      Bad.Parameters[2].Type = pair();
      break;
    case 9:
      Bad.Parameters[2].Components[1].EntryStackOffset = 8;
      break;
    }
    EXPECT_FALSE(validateSourceABI(Bad, Error)) << I;
    EXPECT_TRUE(sourceABIParameters(Bad).empty()) << I;
  }
  H.Parameters.insert(H.Parameters.end(), 16, H.Parameters.back());
  EXPECT_FALSE(assignDarwinObjCSourceABI(H, Arch::AArch64, Error));
}

MedFunc convertRecord(bool Call) {
  auto H = declaration(quad());
  std::string Error;
  EXPECT_TRUE(assignDarwinObjCSourceABI(H, Arch::AArch64, Error));
  LowFunc L;
  L.Entry = 0x1000;
  L.Name = Call ? "record_call" : "record_entry";
  LowBlock B;
  B.Id = 0;
  B.StartAddr = 0x1000;
  B.EndAddr = 0x1008;
  if (Call) {
    LowOp Op;
    Op.Opcode = NdOp::CALL;
    Op.Addr = 0x1000;
    Op.addInput(NdVar::cst(0x2000, 8));
    B.Ops.push_back(Op);
  }
  LowOp Ret;
  Ret.Opcode = NdOp::RETURN;
  Ret.Addr = 0x1004;
  B.Ops.push_back(Ret);
  L.Blocks.push_back(B);
  std::map<va_t, SourceFunctionTypeHint> Hints{{0x1000, H}, {0x2000, H}};
  LowToMedConverter Converter;
  Converter.setSourceCallHintsEnabled(true);
  Converter.setSourceCalleeTypeHints(&Hints);
  auto Med = Converter.convert(L, Arch::AArch64, BinaryFormat::MachO);
  Med.SourceTypeHint = H;
  recoverCallAbi(Med, Arch::AArch64, {});
  inferMedTypes(Med, Arch::AArch64);
  return Med;
}
TEST(SourceAggregate, EntryReturnsKeepEveryDeclaredFloatingDependency) {
  auto M = convertRecord(false);
  ASSERT_TRUE(M.SourceParametersBound);
  ASSERT_EQ(M.Params.size(), 6U);
  auto H = MedToHighConverter().convert(M, Arch::AArch64);
  ASSERT_EQ(H.Params.size(), 3U);
  ASSERT_TRUE(equalSourceTypes(H.Params[2].Type, quad()));
  ASSERT_FALSE(H.Body.empty());
  ASSERT_TRUE(H.Body.back().RetVal);
  EXPECT_EQ(H.Body.back().RetVal->Kind, ExprKind::Record);
  std::string C;
  llvm::raw_string_ostream OS(C);
  CEmitterOptions Options;
  Options.TheArch = Arch::AArch64;
  ASSERT_TRUE(HighCEmitter().emit({H}, OS, Options));
  OS.flush();
  EXPECT_EQ(C.find("uint256_t"), std::string::npos) << C;
  EXPECT_NE(C.find(".field_1"), std::string::npos) << C;
  EXPECT_NE(C.find("#ifndef NEVERD_SOURCE_"), std::string::npos) << C;

  C.clear();
  Options.EmitRecordGuards = false;
  ASSERT_TRUE(HighCEmitter().emit({H}, OS, Options));
  OS.flush();
  EXPECT_EQ(C.find("#ifndef NEVERD_SOURCE_"), std::string::npos) << C;
  EXPECT_NE(C.find("struct nd_record_"), std::string::npos) << C;
  EXPECT_NE(C.find("_Static_assert(sizeof("), std::string::npos) << C;
}
TEST(SourceAggregate, CallsReconstructLogicalRecordsFromPhysicalOperands) {
  auto M = convertRecord(true);
  ASSERT_TRUE(M.SourceParametersBound);
  auto H = MedToHighConverter().convert(M, Arch::AArch64);
  const HighExpr *Call = nullptr;
  walkStmts(H.Body, [&](const HighStmt &S) {
    if (S.Val && S.Val->Kind == ExprKind::Call)
      Call = S.Val.get();
  });
  ASSERT_NE(Call, nullptr);
  ASSERT_EQ(Call->Operands.size(), 3U);
  EXPECT_EQ(Call->Operands[2]->Kind, ExprKind::Record);
  EXPECT_TRUE(equalSourceTypes(Call->Type, quad()));
}
TEST(SourceAggregate, FieldIdentityIncludesPositionAndCompleteRecordShape) {
  MedVar P;
  P.Kind = MedVar::Param;
  P.Id = 0;
  P.Size = 16;
  auto V = HighExpr::makeVar(P, pair());
  auto A = HighExpr::makeRecordField(V, 0, 8);
  auto B = HighExpr::makeRecordField(V, 8, 8);
  EXPECT_FALSE(A->structuralEq(*B));
  EXPECT_EQ(HighExpr::makeRecordField(V, 4, 8)->Kind, ExprKind::Undef);
  EXPECT_EQ(HighExpr::makeRecordField(V, 0, 4)->Kind, ExprKind::Undef);
  EXPECT_EQ(HighExpr::makeRecordField(V, 16, 8)->Kind, ExprKind::Undef);
  std::vector<ExprPtr> Leaves{A, B};
  auto R = HighExpr::makeRecord(pair(), Leaves);
  EXPECT_TRUE(HighExpr::makeRecordField(R, 0, 8)->structuralEq(*A));
  EXPECT_TRUE(HighExpr::makeRecordField(R, 8, 8)->structuralEq(*B));
  R->Operands[0].reset();
  EXPECT_EQ(HighExpr::makeRecordField(R, 0, 8)->Kind, ExprKind::Undef);
  R->Operands[0] = R;
  EXPECT_EQ(HighExpr::makeRecordField(R, 0, 8)->Kind, ExprKind::Undef);
  R->Operands[0].reset();
}
} // namespace
