//===- MedCachedCallTargetTests.cpp - Captured call proofs ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Exact cached-target and Win64 call-interface regression cases.
///
//===----------------------------------------------------------------------===//

#include "SourceCallExecution.h"
#include "gtest/gtest.h"

#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/med/LowToMed.h"
#include "neverd/ir/med/MedBoundCallStackArguments.h"
#include "neverd/ir/med/MedCallConvention.h"
#include "neverd/ir/med/MedCallLeftovers.h"
#include "neverd/ir/med/MedCallTarget.h"
#include "neverd/lift/AArch64/AArch64Regs.h"
#include "neverd/lift/ARM/ARMRegs.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/raw_ostream.h"

#include <tuple>

namespace {
using namespace neverd;

#define CACHED_CALL_STRING(Name, Value) constexpr const char *Name = Value;
#define CACHED_CALL_INTEGER(Name, Value) constexpr uint64_t Name = Value;
#include "MedCachedCallTargetFixtures.def"

MedVar value(int Id, uint16_t Bytes = 8) {
  MedVar V;
  V.Kind = MedVar::Temp;
  V.Id = Id;
  V.Size = Bytes;
  V.TheArch = Arch::X64;
  return V;
}

MedVar reg(int Id, uint64_t Offset, uint16_t Bytes = 8) {
  auto V = value(Id, Bytes);
  V.Kind = MedVar::Reg;
  V.RegOff = Offset;
  return V;
}

MedOp op(NdOp Opcode, MedVar Output, std::initializer_list<MedVar> Inputs) {
  MedOp O;
  O.Opcode = Opcode;
  O.Output = Output;
  for (const auto &V : Inputs)
    O.addInput(V);
  return O;
}

template <typename Check>
unsigned checkCallAt(const HighFunc &F, va_t Site, const Check &Verify) {
  unsigned Matches = 0;
  walkStmts(F.Body, [&](const HighStmt &S) {
    forEachRhsExpr(S, [&](const ExprPtr &Root) {
      const auto Find = [&](auto &&Self, const ExprPtr &E) -> void {
        if (!E)
          return;
        if (E->Kind == ExprKind::Call && E->CallSiteAddr == Site) {
          ++Matches;
          Verify(*E);
        }
        E->forEachChildExpr([&](const ExprPtr &Child) { Self(Self, Child); });
      };
      Find(Find, Root);
    });
  });
  return Matches;
}

MedBlock cached(bool Import = true) {
  const auto SP = reg(1, x86reg::RSP);
  MedBlock B;
  B.Ops = {op(NdOp::INT_SUB, value(2), {SP, MedVar::makeConst(64, 8)}),
           op(NdOp::LOAD, value(3), {MedVar::makeConst(0x3000, 8)}),
           op(NdOp::STORE, {},
              {value(2), Import ? value(3) : MedVar::makeConst(0x1000, 8)}),
           op(NdOp::INT_ADD, SP, {value(2), MedVar::makeConst(16, 8)}),
           op(NdOp::INT_SUB, value(4), {SP, MedVar::makeConst(16, 8)}),
           op(NdOp::LOAD, value(5), {value(4)})};
  return B;
}

TEST(MedCachedCallTarget, ProvesMovingStackWithoutChangingRuntimeOperands) {
  for (bool Import : {false, true}) {
    auto B = cached(Import);
    const auto Original = B.Ops.back().Inputs[0];
    const auto Target = resolvePreSSAMedCallTarget(B, value(5), Arch::X64);
    ASSERT_TRUE(Target);
    EXPECT_EQ(Target->ThroughSlot, Import);
    EXPECT_EQ(Target->Address, Import ? 0x3000u : 0x1000u);
    if (Import)
      EXPECT_EQ(Target->LoadIndex, 1u);
    EXPECT_EQ(B.Ops.back().Opcode, NdOp::LOAD);
    EXPECT_EQ(B.Ops.back().Inputs[0], Original);
  }
}

TEST(MedCachedCallTarget, N32RecoversOnlyACompleteSignExtendedPointerLoad) {
  const auto Slot = MedVar::makeConst(0xffffffff80001000ULL, 8,
                                      ConstantAddressProvenance::Address);
  for (Arch A : {Arch::MIPS64N32, Arch::MIPS64N32EL, Arch::MIPS64O32,
                 Arch::MIPS64O32EL, Arch::MIPS64, Arch::MIPS64EL})
    for (uint16_t Width : {2, 4}) {
      MedBlock B;
      B.Ops = {op(NdOp::LOAD, value(1, Width), {Slot}),
               op(NdOp::INT_SEXT, value(2), {value(1, Width)})};
      auto Recovered = resolveMedCallTarget(B, 2, value(2), nullptr, A);
      const auto Early = resolvePreSSAMedCallTarget(B, value(2), A);
      if ((isMIPSN32(A) || isMIPS64O32(A)) && Width == 4) {
        ASSERT_TRUE(Recovered);
        EXPECT_TRUE(Recovered->ThroughSlot);
        EXPECT_EQ(Recovered->LoadIndex, 0u);
        EXPECT_EQ(Recovered->Address, 0x80001000u);
        ASSERT_TRUE(Early);
        EXPECT_TRUE(Early->ThroughSlot);
        EXPECT_EQ(Early->LoadIndex, Recovered->LoadIndex);
        EXPECT_EQ(Early->Address, Recovered->Address);
      } else {
        EXPECT_FALSE(Recovered);
        EXPECT_FALSE(Early);
      }
    }
}

TEST(MedCachedCallTarget, WideRegisterAloneDoesNotProveAnELF32Pointer) {
  const auto Slot = MedVar::makeConst(0xffffffff80001000ULL, 8,
                                      ConstantAddressProvenance::DataAddress);
  for (Arch A : {Arch::MIPS64N32, Arch::MIPS64N32EL, Arch::MIPS64O32,
                 Arch::MIPS64O32EL}) {
    MedBlock B;
    B.Ops = {op(NdOp::LOAD, value(1), {Slot})};
    EXPECT_FALSE(resolveMedCallTarget(B, 1, value(1), nullptr, A));
    EXPECT_FALSE(resolvePreSSAMedCallTarget(B, value(1), A));
    B.Ops = {op(NdOp::COPY, value(1), {Slot})};
    EXPECT_FALSE(resolvePreSSAMedCallTarget(B, value(1), A));
    B.Ops = {op(NdOp::LOAD, value(1, 4), {Slot}),
             op(NdOp::INT_ZEXT, value(2), {value(1, 4)})};
    EXPECT_FALSE(resolvePreSSAMedCallTarget(B, value(2), A));
    B.Ops[1].Opcode = NdOp::INT_SEXT;
    B.Ops[0].MemoryOrdering = NdMemoryOrdering::Acquire;
    EXPECT_FALSE(resolvePreSSAMedCallTarget(B, value(2), A));
    B.Ops[0].MemoryOrdering = NdMemoryOrdering::None;
    B.Ops[0].Inputs[0].ConstVal = 0x180001000ULL;
    EXPECT_FALSE(resolveMedCallTarget(B, 2, value(2), nullptr, A));
    EXPECT_FALSE(resolvePreSSAMedCallTarget(B, value(2), A));
  }
}

TEST(MedCachedCallTarget, N32ExtendsTheLinkedSlotBeforeApplyingItsOffset) {
  for (Arch A :
       {Arch::MIPS64N32, Arch::MIPS64N32EL, Arch::MIPS64, Arch::MIPS64EL})
    for (auto Provenance : {ConstantAddressProvenance::DataAddress,
                            ConstantAddressProvenance::AddressFragment}) {
      MedBlock B;
      B.Ops = {
          op(NdOp::INT_SEXT, value(1),
             {MedVar::makeConst(0x80001000, 4, Provenance)}),
          op(NdOp::INT_ADD, value(2), {value(1), MedVar::makeConst(12, 8)}),
          op(NdOp::LOAD, value(3, 4), {value(2)}),
          op(NdOp::INT_SEXT, value(4), {value(3, 4)})};
      auto Slot = resolveMedCallTarget(B, B.Ops.size(), value(4), nullptr, A);
      if (isMIPSN32(A) &&
          Provenance == ConstantAddressProvenance::DataAddress) {
        ASSERT_TRUE(Slot);
        EXPECT_TRUE(Slot->ThroughSlot);
        EXPECT_EQ(Slot->Address, 0x8000100cu);
        EXPECT_EQ(Slot->LoadIndex, 2u);
      } else {
        EXPECT_FALSE(Slot);
      }
    }
}

TEST(MedCachedCallTarget, ImmutableReferencesRetainTheRuntimeImportLoad) {
  for (const Arch Architecture :
       {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (unsigned Variant = 0; Variant != 11; ++Variant) {
      SCOPED_TRACE(static_cast<unsigned>(Architecture));
      SCOPED_TRACE(Variant);
      const uint16_t Width = getTargetRegInfo(Architecture).PointerSize;
      BinaryImage Image;
      Image.Arch = Architecture;
      Image.Bits = Width == 8 ? Bitness::Bits64 : Bitness::Bits32;
      Image.Format = BinaryFormat::COFF;
      Segment Reference;
      Reference.VA = 0x2000;
      Reference.Size = Reference.FileSz = 0x20;
      Reference.Flags = SegmentFlags::Readable;
      Reference.Data.resize(0x20);
      if (Width == 8)
        writeLE<uint64_t>(Reference.Data.data(), 0x3000);
      else
        writeLE<uint32_t>(Reference.Data.data(), 0x3000);
      Image.Segments.push_back(std::move(Reference));
      Segment IAT;
      IAT.VA = 0x3000;
      IAT.Size = IAT.FileSz = Width;
      IAT.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
      IAT.Data.resize(Width, 0xa5); // Runtime target is not an image address.
      Image.Segments.push_back(std::move(IAT));
      for (const auto &Segment : Image.Segments) {
        Section Storage;
        Storage.VA = Segment.VA;
        Storage.Size = Storage.FileSz = Segment.Size;
        Storage.Flags = Segment.Flags;
        Image.Sections.push_back(std::move(Storage));
      }
      Image.DataPtrRelocSlots.insert(0x2000);
      Image.DataPtrRelocTargetOwners.emplace(0x2000, 0x3000);
      Image.BaseRelocations.push_back(
          {0x2000, uint8_t(Width == 8 ? llvm::COFF::IMAGE_REL_BASED_DIR64
                                      : llvm::COFF::IMAGE_REL_BASED_HIGHLOW)});
      auto Address = value(1, Width), Callable = value(2, Width);
      Address.TheArch = Callable.TheArch = Architecture;
      MedBlock Block;
      Block.Ops = {op(NdOp::LOAD, Address, {MedVar::makeConst(0x2000, Width)}),
                   op(NdOp::LOAD, Callable, {Address})};
      switch (Variant) {
      case 1:
        Image.Segments.front().Flags =
            SegmentFlags::Readable | SegmentFlags::Writable;
        break;
      case 2:
        Block.Ops.front().MemoryOrdering = NdMemoryOrdering::Acquire;
        break;
      case 3:
        Block.Ops.front().Output.Size = Width / 2;
        break;
      case 4:
        Image.BaseRelocations.push_back(Image.BaseRelocations.front());
        break;
      case 5:
        Image.DataPtrRelocTargetOwners[0x2000] = 0x4000;
        break;
      case 6:
        Block.Ops.insert(Block.Ops.begin() + 1,
                         op(NdOp::COPY, Address, {value(99, Width)}));
        break;
      case 7: // No image evidence.
        break;
      case 8:
        Image.DataPtrRelocSlots.clear();
        Image.CodePtrRelocSlots.insert(0x2000);
        break;
      case 9:
        Block.Ops.back().MemoryOrdering = NdMemoryOrdering::Acquire;
        break;
      case 10:
        Block.Ops.front().MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
        break;
      }
      const auto Original = Block.Ops.back().Inputs[0];
      const auto Target =
          resolvePreSSAMedCallTarget(Block, Callable, Architecture, nullptr,
                                     Variant == 7 ? nullptr : &Image);
      ASSERT_EQ(Target.has_value(), Variant == 0);
      if (Target) {
        EXPECT_TRUE(Target->ThroughSlot);
        EXPECT_EQ(Target->Address, 0x3000u);
        EXPECT_EQ(Target->LoadIndex, 1u);
        EXPECT_EQ(Block.Ops.back().Inputs[0], Original);
        size_t Work = 0;
        EXPECT_FALSE(resolvePreSSAMedCallTarget(Block, Callable, Architecture,
                                                &Work, &Image));
      }
    }
}

TEST(MedCachedCallTarget, RejectsInterveningCallsAndMayAliasWrites) {
  for (bool Call : {false, true}) {
    auto B = cached();
    B.Ops.insert(
        B.Ops.begin() + 3,
        Call ? op(NdOp::CALL, reg(6, x86reg::RAX),
                  {MedVar::makeConst(0x2000, 8)})
             : op(NdOp::STORE, {}, {value(99), MedVar::makeConst(0, 8)}));
    EXPECT_FALSE(resolvePreSSAMedCallTarget(B, value(5), Arch::X64));
  }
}

TEST(MedCachedCallTarget, ACallKeepsTheRegistersTheConventionHasItKeep) {
  // `lea f(%rip), %rbx; call *%rbx; ...; call *%rbx`: the second call reaches
  // f where the image's convention has the first keep the register.
  struct Case {
    Arch Architecture;
    BinaryFormat Format;
    uint64_t Register;
    bool Kept;
  };
  for (const Case &C : {
           Case{Arch::X64, BinaryFormat::ELF, x86reg::RBX, true},
           Case{Arch::X64, BinaryFormat::ELF, x86reg::R11, false},
           Case{Arch::X64, BinaryFormat::ELF, x86reg::RSI, false},
           Case{Arch::X64, BinaryFormat::COFF, x86reg::RSI, true},
           Case{Arch::X64, BinaryFormat::COFF, x86reg::R10, false},
           Case{Arch::X86, BinaryFormat::ELF, x86reg::RSI, true},
           Case{Arch::X86, BinaryFormat::ELF, x86reg::RDX, false},
           Case{Arch::AArch64, BinaryFormat::ELF, a64reg::X19, true},
           Case{Arch::AArch64, BinaryFormat::ELF, a64reg::X9, false},
           Case{Arch::AArch64, BinaryFormat::ELF, a64reg::X30, false},
           Case{Arch::ARM, BinaryFormat::ELF, armreg::R4, true},
           Case{Arch::ARM, BinaryFormat::ELF, armreg::R12, false},
       }) {
    SCOPED_TRACE(testing::Message()
                 << getArchName(C.Architecture) << " register " << C.Register);
    const TargetRegInfo &TRI = getTargetRegInfo(C.Architecture);
    const uint16_t Bytes = TRI.PointerSize;
    BinaryImage Image;
    Image.Arch = C.Architecture;
    Image.Format = C.Format;
    const MedVar Kept = reg(1, C.Register, Bytes);
    MedBlock B;
    B.Ops = {op(NdOp::COPY, Kept, {MedVar::makeConst(0x1234, Bytes)}),
             op(NdOp::INDIR_CALL, {}, {Kept})};
    const auto Target =
        resolvePreSSAMedCallTarget(B, Kept, C.Architecture, nullptr, &Image);
    ASSERT_EQ(Target.has_value(), C.Kept);
    if (Target) {
      // SSA renaming keeps no less, so both name the same value.
      EXPECT_FALSE(
          callClobbersRegister(B.Ops.back(), C.Register, Bytes, TRI, C.Format));
      EXPECT_FALSE(Target->ThroughSlot);
      EXPECT_EQ(Target->Address, 0x1234u);
    }
    // Nothing says so without an image, nor does Go's own convention.
    EXPECT_FALSE(resolvePreSSAMedCallTarget(B, Kept, C.Architecture));
    Image.ExceptionMetadata.GoModule.emplace();
    EXPECT_FALSE(
        resolvePreSSAMedCallTarget(B, Kept, C.Architecture, nullptr, &Image));
    // A write of a part of it between the calls leaves another value.
    Image.ExceptionMetadata.GoModule.reset();
    B.Ops.push_back(
        op(NdOp::COPY, reg(2, C.Register, 2), {MedVar::makeConst(0x5678, 2)}));
    EXPECT_FALSE(
        resolvePreSSAMedCallTarget(B, Kept, C.Architecture, nullptr, &Image));
  }
}

TEST(MedCachedCallTarget, RejectsPartialAndOrderedOverwrites) {
  for (unsigned Variant = 0; Variant < 3; ++Variant) {
    auto B = cached();
    if (Variant == 0)
      B.Ops.insert(B.Ops.begin() + 3,
                   op(NdOp::STORE, {}, {value(2), MedVar::makeConst(0, 4)}));
    else if (Variant == 1)
      B.Ops.back().MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
    else
      B.Ops[2].MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
    EXPECT_FALSE(resolvePreSSAMedCallTarget(B, value(5), Arch::X64));
  }
}

TEST(MedCachedCallTarget, DoesNotReuseAnOverwrittenRegisterAddress) {
  auto B = cached();
  B.Ops.insert(B.Ops.begin() + 4, op(NdOp::COPY, reg(1, x86reg::RSP, 4),
                                     {MedVar::makeConst(0x9000, 4)}));
  EXPECT_FALSE(resolvePreSSAMedCallTarget(B, value(5), Arch::X64));
}

TEST(MedCachedCallTarget, AuxiliaryOutputsInvalidatePreviousTemporaryValues) {
  MedBlock B;
  B.Ops = {op(NdOp::COPY, value(2), {MedVar::makeConst(0x1000, 8)})};
  auto Effect = op(NdOp::INTRINSIC, {}, {});
  Effect.IntrinsicOutputs = {value(2)};
  B.Ops.push_back(Effect);
  EXPECT_FALSE(resolvePreSSAMedCallTarget(B, value(2), Arch::X64));
}

TEST(MedCachedCallTarget, ExhaustionPublishesNoPartialTarget) {
  auto B = cached();
  for (size_t Budget : {size_t(0), size_t(1)})
    EXPECT_FALSE(resolvePreSSAMedCallTarget(B, value(5), Arch::X64, &Budget));
  size_t Budget = 10000;
  ASSERT_TRUE(resolvePreSSAMedCallTarget(B, value(5), Arch::X64, &Budget));
  EXPECT_LT(Budget, 10000u);
}

TEST(MedCachedCallTarget, IncrementalQueriesMatchWholePrefixProofs) {
  // A second captured callable follows the first call. The call retires the
  // registers and ends the earlier frame cell's chain; a new store starts one.
  const auto SP = reg(1, x86reg::RSP);
  auto Full = cached();
  Full.Ops.push_back(op(NdOp::INDIR_CALL, reg(6, x86reg::RAX), {value(5)}));
  Full.Ops.push_back(
      op(NdOp::INT_SUB, value(7), {SP, MedVar::makeConst(32, 8)}));
  Full.Ops.push_back(
      op(NdOp::STORE, {}, {value(7), MedVar::makeConst(0x1000, 8)}));
  Full.Ops.push_back(op(NdOp::LOAD, value(8), {value(7)}));
  Full.Ops.push_back(op(NdOp::LOAD, value(9), {value(4)}));
  PreSSAMedCallTargets Incremental(Arch::X64);
  size_t Work = 100000;
  MedBlock Growing;
  for (const auto &Op : Full.Ops) {
    Growing.Ops.push_back(Op);
    for (int Id : {5, 8, 9}) {
      const auto Whole =
          resolvePreSSAMedCallTarget(Growing, value(Id), Arch::X64);
      const auto Shared = Incremental.resolve(Growing, value(Id), &Work);
      ASSERT_EQ(Whole.has_value(), Shared.has_value())
          << Growing.Ops.size() << " " << Id;
      if (Whole) {
        EXPECT_EQ(Whole->Address, Shared->Address);
        EXPECT_EQ(Whole->ThroughSlot, Shared->ThroughSlot);
      }
    }
  }
  EXPECT_FALSE(resolvePreSSAMedCallTarget(Growing, value(9), Arch::X64));
  const auto Second = resolvePreSSAMedCallTarget(Growing, value(8), Arch::X64);
  ASSERT_TRUE(Second);
  EXPECT_EQ(Second->Address, 0x1000u);
  EXPECT_FALSE(Second->ThroughSlot);
  // The incremental proof versions each operation once, where whole-prefix
  // queries version the prefix again for every call.
  size_t WholeWork = 100000;
  MedBlock Prefix;
  for (const auto &Op : Full.Ops) {
    Prefix.Ops.push_back(Op);
    for (int Id : {5, 8, 9})
      resolvePreSSAMedCallTarget(Prefix, value(Id), Arch::X64, &WholeWork);
  }
  EXPECT_GT(Work, WholeWork);
}

TEST(MedCachedCallTarget, Win64ConventionOwnsWdkOperandsAndSingleResults) {
  const auto *Win64 = callArgumentConvention(Arch::X64, BinaryFormat::COFF);
  const auto *SysV = callArgumentConvention(Arch::X64, BinaryFormat::ELF);
  ASSERT_TRUE(Win64 && SysV && Win64->PrototypeIntegerArguments);
  EXPECT_TRUE(Win64->SingleRegisterReturns);
  EXPECT_FALSE(SysV->SingleRegisterReturns);
  EXPECT_FALSE(SysV->PrototypeIntegerArguments);
  const auto Arguments = Win64->PrototypeIntegerArguments("IoCreateDevice");
  ASSERT_TRUE(Arguments);
  ASSERT_EQ(Arguments->Parameters.size(), 7u);
  for (size_t I = 0; I < 7; ++I)
    EXPECT_EQ(Arguments->Parameters[I].Kind,
              I < 4 ? SourceABICarrierKind::IntegerRegister
                    : SourceABICarrierKind::Stack)
        << I;
  EXPECT_EQ(Arguments->Parameters[4].Bytes, 4u);
  EXPECT_EQ(Arguments->Parameters[5].Bytes, 1u);
  EXPECT_EQ(Arguments->Parameters[6].Bytes, 8u);
  EXPECT_FALSE(Win64->PrototypeIntegerArguments("NotAKernelRoutine"));
}

// The contract binds a stack argument as a load of its outgoing slot at the
// call. Where the block stored that slot last, the call passes the stored
// value; anything that may change the slot in between keeps the load.
TEST(MedBoundCallStackArguments, CallsPassTheValueTheirBlockStoredLast) {
  const auto *Win64 = callArgumentConvention(Arch::X64, BinaryFormat::COFF);
  ASSERT_TRUE(Win64 && Win64->PrototypeIntegerArguments);
  const auto Signature = Win64->PrototypeIntegerArguments("KeBugCheckEx");
  ASSERT_TRUE(Signature);
  ASSERT_EQ(Signature->Parameters.size(), 5u);
  ASSERT_EQ(Signature->Parameters[4].Kind, SourceABICarrierKind::Stack);
  const auto Bound =
      std::make_shared<const FixedIntegerCallArguments>(*Signature);
  const auto SP = reg(1, x86reg::RSP);
  const auto Constant = [](uint64_t Value, uint16_t Bytes = 8) {
    return MedVar::makeConst(Value, Bytes);
  };
  const auto IntrinsicOp = [&](Intrinsic Id) {
    return op(NdOp::INTRINSIC, {},
              {Constant(static_cast<uint64_t>(Id), 4), value(20)});
  };
  enum class Between {
    Nothing,
    ContextExport,
    DisjointStore,
    OtherIntrinsic,
    Call,
    OverlappingStore,
    OtherBase,
  };
  for (Between Kind :
       {Between::Nothing, Between::ContextExport, Between::DisjointStore,
        Between::OtherIntrinsic, Between::Call, Between::OverlappingStore,
        Between::OtherBase}) {
    SCOPED_TRACE(static_cast<int>(Kind));
    MedFunc F;
    F.Entry = 0x1000;
    F.Name = "bound_stack_argument";
    MedBlock B;
    B.Id = 0;
    B.StartAddr = F.Entry;
    B.Ops = {op(NdOp::INT_ADD, value(2), {SP, Constant(0x20)}),
             op(NdOp::STORE, {}, {value(2), Constant(0)})};
    switch (Kind) {
    case Between::Nothing:
      break;
    case Between::ContextExport:
      B.Ops.push_back(IntrinsicOp(Intrinsic::X87ContextExport));
      break;
    case Between::DisjointStore:
      B.Ops.push_back(op(NdOp::INT_ADD, value(3), {SP, Constant(0x28)}));
      B.Ops.push_back(op(NdOp::STORE, {}, {value(3), Constant(7)}));
      break;
    case Between::OtherIntrinsic:
      B.Ops.push_back(IntrinsicOp(Intrinsic::X87ContextBegin));
      break;
    case Between::Call:
      B.Ops.push_back(op(NdOp::CALL, value(3), {Constant(0x2000)}));
      break;
    case Between::OverlappingStore:
      B.Ops.push_back(op(NdOp::INT_ADD, value(3), {SP, Constant(0x24)}));
      B.Ops.push_back(op(NdOp::STORE, {}, {value(3), Constant(7, 4)}));
      break;
    case Between::OtherBase:
      B.Ops.push_back(
          op(NdOp::INT_ADD, value(3), {reg(4, x86reg::RBX), Constant(0x40)}));
      B.Ops.push_back(op(NdOp::STORE, {}, {value(3), Constant(7)}));
      break;
    }
    B.Ops.push_back(op(NdOp::INT_ADD, value(5), {SP, Constant(0x20)}));
    B.Ops.push_back(op(NdOp::LOAD, value(6), {value(5)}));
    MedOp Call = op(
        NdOp::CALL, {},
        {Constant(0x3000), value(7), value(8), value(9), value(10), value(6)});
    Call.IntegerCallSignature = Bound;
    B.Ops.push_back(Call);
    B.Ops.push_back(op(NdOp::RETURN, {}, {}));
    for (size_t I = 0; I < B.Ops.size(); ++I)
      B.Ops[I].Addr = F.Entry + I;
    F.Blocks = {B};
    const bool Forwards = Kind == Between::Nothing ||
                          Kind == Between::ContextExport ||
                          Kind == Between::DisjointStore;
    EXPECT_EQ(forwardBoundCallStackArguments(F), Forwards);
    const MedOp &Result = F.Blocks[0].Ops[F.Blocks[0].Ops.size() - 2];
    ASSERT_EQ(Result.Opcode, NdOp::CALL);
    EXPECT_EQ(Result.Inputs[5], Forwards ? Constant(0) : value(6));
    // Register arguments are no slot loads and stay as bound.
    EXPECT_EQ(Result.Inputs[1], value(7));
  }
}

TEST(MedBoundCallStackArguments, AStoreMayWidenTheWholeStackAddress) {
  // Effective addresses can use a wide memory operand, while the
  // contract reads its stack arguments using the native address width.
  auto Bound = std::make_shared<FixedIntegerCallArguments>();
  Bound->Parameters.push_back({SourceABICarrierKind::Stack, 0, 0, 4});
  const auto Word = [](uint64_t V) { return MedVar::makeConst(V, 4); };
  enum Case {
    AtSP,
    Displaced,
    Overlap,
    Narrow,
    LowView,
    OtherReg,
    Signed,
    Unknown
  };
  for (Case Kind :
       {AtSP, Displaced, Overlap, Narrow, LowView, OtherReg, Signed, Unknown}) {
    SCOPED_TRACE(Kind);
    MedFunc F;
    auto &Ops = F.Blocks.emplace_back().Ops;
    const uint16_t Width = Kind == LowView ? 8 : 4;
    auto SP = reg(1, Kind == OtherReg ? x86reg::RAX : x86reg::RSP, Width);
    SP.TheArch = Kind == Narrow || Kind == LowView ? Arch::X64
                 : Kind == Unknown                 ? Arch::Unknown
                                                   : Arch::X86;
    const auto Slot = value(2, Width);
    const auto Wide = value(3);
    const auto Loaded = value(4, 4);
    const auto Offset = MedVar::makeConst(Kind == AtSP ? 0 : 8, Width);
    Ops.push_back(op(NdOp::INT_ADD, Slot, {SP, Offset}));
    // On a 64-bit target the low view has the same SSA key as Slot,
    // but it lost half the address before the widening.
    Ops.push_back(op(Kind == Signed ? NdOp::INT_SEXT : NdOp::INT_ZEXT, Wide,
                     {Kind == AtSP ? SP : value(2, 4)}));
    Ops.push_back(op(NdOp::STORE, {}, {Wide, Word(7)}));
    if (Kind == Overlap) {
      Ops.push_back(op(NdOp::INT_ADD, value(5, 4), {SP, Word(11)}));
      Ops.push_back(op(NdOp::STORE, {}, {value(5, 4), Word(0)}));
    }
    Ops.push_back(op(NdOp::LOAD, Loaded, {Slot}));
    Ops.push_back(op(NdOp::CALL, {}, {Word(0x1000), Loaded}));
    Ops.back().IntegerCallSignature = Bound;
    const bool Forward = Kind == AtSP || Kind == Displaced;
    EXPECT_EQ(forwardBoundCallStackArguments(F), Forward);
    EXPECT_EQ(Ops.back().Inputs[1], Forward ? Word(7) : Loaded);
  }
}

TEST(MedBoundCallStackArguments, AnAdjustedSPCanArriveInATemporary) {
  // The pop following a get-PC call can leave the adjusted SP in an SSA
  // temporary which a successor uses for both stores and bound loads.
  auto Bound = std::make_shared<FixedIntegerCallArguments>();
  Bound->Parameters.push_back({SourceABICarrierKind::Stack, 0, 0, 4});
  Bound->Parameters.push_back({SourceABICarrierKind::Stack, 0, 4, 4});
  const auto Word = [](uint64_t V) { return MedVar::makeConst(V, 4); };
  const auto Temp = [](int Id, uint16_t Size = 4) {
    auto V = value(Id, Size);
    V.TheArch = Arch::X86;
    return V;
  };
  enum Case { Popped, OtherBase, OtherVersion, Ambiguous, NarrowView, NoSSA };
  for (Case Kind :
       {Popped, OtherBase, OtherVersion, Ambiguous, NarrowView, NoSSA}) {
    SCOPED_TRACE(Kind);
    MedFunc F;
    F.SkippedSSA = Kind == NoSSA;
    F.Blocks.resize(2);
    auto &Entry = F.Blocks.front();
    auto &Next = F.Blocks.back();
    Entry.Id = 0;
    Next.Id = 1;
    Entry.Succs = {1};
    Next.Preds = {0};
    auto SP = reg(1, Kind == OtherBase ? x86reg::RAX : x86reg::RSP, 4);
    SP.TheArch = Arch::X86;
    auto Pop = Temp(2);
    Pop.SSAVer = 1;
    auto Def = Pop;
    if (Kind == NarrowView)
      Def.Size = SP.Size = 8;
    Entry.Ops.push_back(op(NdOp::INT_ADD, Def, {SP, Word(4)}));
    if (Kind == Ambiguous)
      Entry.Ops.push_back(op(NdOp::COPY, Def, {Word(0)}));
    auto Read = Pop;
    if (Kind == OtherVersion)
      ++Read.SSAVer;
    Next.Ops = {op(NdOp::INT_ZEXT, Temp(3, 8), {Pop}),
                op(NdOp::STORE, {}, {Temp(3, 8), Word(7)}),
                op(NdOp::INT_ADD, Temp(4), {Pop, Word(4)}),
                op(NdOp::INT_ZEXT, Temp(5, 8), {Temp(4)}),
                op(NdOp::STORE, {}, {Temp(5, 8), Word(9)}),
                op(NdOp::INT_ADD, Temp(6), {Read, Word(0)}),
                op(NdOp::LOAD, Temp(7), {Temp(6)}),
                op(NdOp::INT_ADD, Temp(8), {Read, Word(4)}),
                op(NdOp::LOAD, Temp(9), {Temp(8)}),
                op(NdOp::CALL, {}, {Word(0x2000), Temp(7), Temp(9)})};
    Next.Ops.back().IntegerCallSignature = Bound;
    EXPECT_EQ(forwardBoundCallStackArguments(F), Kind == Popped);
    const auto &Operands = Next.Ops.back().Inputs;
    EXPECT_EQ(Operands[1], Kind == Popped ? Word(7) : Temp(7));
    EXPECT_EQ(Operands[2], Kind == Popped ? Word(9) : Temp(9));
  }
}

TEST(MedBoundCallStackArguments, ASpilledCountSurvivesOnlyDisjointWrites) {
  // Spill the first copy's byte count and reload it for a second copy.
  // Only the source argument can be simplified, not the physical load.
  enum Case {
    Separate,
    Touching,
    Overlap,
    PartialStore,
    UnknownTarget,
    DynamicCount,
    Unbound,
    Inconsistent,
    NarrowDestination,
    NarrowLength,
    UnknownBase,
    UserPrototype,
    NoSSA,
    Handler,
    DifferentWidth,
    BelowCallSP
  };
  for (const auto Format :
       {BinaryFormat::ELF, BinaryFormat::MachO, BinaryFormat::COFF})
    for (Case Kind : {Separate, Touching, Overlap, PartialStore, UnknownTarget,
                      DynamicCount, Unbound, Inconsistent, NarrowDestination,
                      NarrowLength, UnknownBase, UserPrototype, NoSSA, Handler,
                      DifferentWidth, BelowCallSP}) {
      SCOPED_TRACE(static_cast<int>(Format));
      SCOPED_TRACE(Kind);
      BinaryImage Image;
      Image.Arch = Arch::AArch64;
      Image.Format = Format;
      Image.Bits = Bitness::Bits64;
      Image.Imports.push_back({"", "memcpy", 0, 0x2000});
      const auto &TRI = getTargetRegInfo(Image.Arch);
      const auto Temp = [](int Id) {
        auto V = value(Id);
        V.TheArch = Arch::AArch64;
        V.SSAVer = 1;
        return V;
      };
      const auto Word = [](uint64_t V) { return MedVar::makeConst(V, 8); };
      MedFunc F;
      F.Entry = 0x1000;
      F.SkippedSSA = Kind == NoSSA;
      F.FrameSize = 64;
      auto &B = F.Blocks.emplace_back();
      B.Id = 0;
      B.StartAddr = F.Entry;
      auto SP = reg(1, TRI.StackPointer);
      SP.TheArch = Image.Arch;
      auto Base = SP;
      Base.SSAVer = 1;
      const auto Saved = Temp(2), Destination = Temp(3), Read = Temp(4);
      const auto Count = Temp(5);
      auto Arg = Temp(6);
      Arg.Kind = MedVar::Param;
      Arg.SSAVer = 0;
      Arg.RegOff = kNoParamReg;
      F.Params = {Arg};
      const auto First = Word(Kind == UnknownTarget ? 0x3000 : 0x2000);
      const auto V = Kind == DynamicCount ? Arg : Word(8);
      const auto At = Kind == Overlap ? 9 : Kind == Touching ? 8 : 32;
      B.Ops = {op(NdOp::COPY, SP, {SP}),
               op(NdOp::INT_SUB, Base, {SP, Word(48)}),
               op(Kind == BelowCallSP ? NdOp::INT_SUB : NdOp::INT_ADD, Saved,
                  {Base, Word(Kind == BelowCallSP ? 8 : 16)}),
               op(NdOp::INT_ADD, Destination, {Base, Word(At)}),
               op(NdOp::STORE, {},
                  {Saved,
                   Kind == DifferentWidth ? MedVar::makeConst(8, 4) : Word(8)}),
               op(NdOp::CALL, {}, {First}),
               op(NdOp::LOAD, Read, {Saved}),
               op(NdOp::COPY, Count, {Read}),
               op(NdOp::CALL, {}, {Word(0x2000)}),
               op(NdOp::RETURN, {}, {})};
      if (Kind == PartialStore)
        B.Ops.insert(B.Ops.begin() + 6,
                     op(NdOp::STORE, {}, {Saved, MedVar::makeConst(0, 1)}));
      if (Kind == Handler)
        B.ExceptionalSuccs.emplace_back(1, 0x3000);
      auto Bound = std::make_shared<FixedIntegerCallArguments>();
      for (unsigned I = 0; I < 3; ++I)
        Bound->Parameters.push_back(
            {SourceABICarrierKind::IntegerRegister, TRI.IntParamRegs[I], 0, 8});
      for (const int I : {5, static_cast<int>(B.Ops.size()) - 2}) {
        auto &C = F.CallInfos.emplace_back();
        C.BlockId = B.Id;
        C.OpIdx = I;
        C.TargetAddr = B.Ops[I].Inputs[0].ConstVal;
        C.ArgumentsFromPrototype = true;
        C.IntegerRegisterArgCount = 3;
        C.Args = {Kind == UnknownBase ? Arg : Destination, Arg,
                  I == 5 ? V : Count};
        if (Kind == Unbound && I != 5)
          continue;
        B.Ops[I].IntegerCallSignature = Bound;
        // A wider carrier is not proof that the called routine observes
        // the whole address or count.
        if (I == 5 && (Kind == NarrowDestination || Kind == NarrowLength)) {
          auto Partial = std::make_shared<FixedIntegerCallArguments>(*Bound);
          Partial->Parameters[Kind == NarrowDestination ? 0 : 2].Bytes = 4;
          B.Ops[I].IntegerCallSignature = Partial;
        }
        for (auto &A : C.Args)
          B.Ops[I].addInput(A);
        if (Kind == Inconsistent && I != 5)
          B.Ops[I].Inputs[3] = Arg;
      }
      std::set<va_t> Overrides;
      if (Kind == UserPrototype)
        Overrides.insert(0x2000);
      recoverSpilledTransferCounts(F, Image, Overrides);
      EXPECT_EQ(F.CallInfos.back().Args.back(),
                Kind == Separate || Kind == Touching ? Word(8) : Count);
      const auto &Last = B.Ops[B.Ops.size() - 2];
      if (Kind != Unbound)
        EXPECT_EQ(Last.Inputs[3],
                  Kind == Inconsistent ? Arg : F.CallInfos.back().Args.back());
      EXPECT_EQ(B.Ops[B.Ops.size() - 4].Opcode, NdOp::LOAD);
      EXPECT_FALSE(B.Ops[B.Ops.size() - 4].Dead);
    }
}

TEST(MedBoundCallStackArguments, ConsecutivePushesHaveDifferentSPVersions) {
  for (const unsigned Bytes : {4u, 8u}) {
    auto Bound = std::make_shared<FixedIntegerCallArguments>();
    const auto Word = [&](uint64_t V) { return MedVar::makeConst(V, Bytes); };
    const auto SP = [&](unsigned I) {
      auto R = reg(1, x86reg::RSP, Bytes);
      R.SSAVer = I;
      return R;
    };
    for (int I = 0; I < 3; ++I)
      Bound->Parameters.push_back({SourceABICarrierKind::Stack, 0,
                                   static_cast<int64_t>(I * Bytes),
                                   static_cast<uint16_t>(Bytes)});
    for (const unsigned Step : {Bytes, Bytes / 2}) {
      MedFunc F;
      auto &Ops = F.Blocks.emplace_back().Ops;
      Ops = {op(NdOp::STORE, {}, {SP(1), Word(7)}),
             op(NdOp::INT_SUB, SP(2), {SP(1), Word(Bytes)}),
             op(NdOp::STORE, {}, {SP(2), Word(5)}),
             op(NdOp::INT_SUB, SP(3), {SP(2), Word(Step)}),
             op(NdOp::STORE, {}, {SP(3), Word(3)}),
             op(NdOp::LOAD, value(2, Bytes), {SP(3)}),
             op(NdOp::INT_ADD, value(3, Bytes), {SP(3), Word(Bytes)}),
             op(NdOp::LOAD, value(4, Bytes), {value(3, Bytes)}),
             op(NdOp::INT_ADD, value(5, Bytes), {SP(3), Word(2 * Bytes)}),
             op(NdOp::LOAD, value(6, Bytes), {value(5, Bytes)}),
             op(NdOp::INDIR_CALL, {},
                {value(7, Bytes), value(2, Bytes), value(4, Bytes),
                 value(6, Bytes)})};
      Ops.back().IntegerCallSignature = Bound;
      // Kept to the call's own stack pointer value, only the last push is
      // the stored word. The earlier ones stay loads for a later binder.
      MedFunc Kept = F;
      ASSERT_TRUE(forwardBoundCallStackArguments(
          Kept, BoundStackStores::SameStackPointer));
      const auto &Loads = Kept.Blocks.front().Ops.back().Inputs;
      EXPECT_EQ(Loads[1], Word(3));
      EXPECT_EQ(Loads[2], value(4, Bytes));
      EXPECT_EQ(Loads[3], value(6, Bytes));
      ASSERT_TRUE(forwardBoundCallStackArguments(F));
      const auto &Operands = Ops.back().Inputs;
      EXPECT_EQ(Operands[1], Word(3));
      // A half-step overlaps two carriers. Neither later read can be
      // replaced by one word, even though the argument count is fixed.
      EXPECT_EQ(Operands[2], Step == Bytes ? Word(5) : value(4, Bytes));
      EXPECT_EQ(Operands[3], Step == Bytes ? Word(7) : value(6, Bytes));
    }
  }
}

TEST(MedCachedCallTarget, RetainsTheOriginalMutableImportObservation) {
  auto B = cached();
  // Updating the IAT does not change the already captured callable. This
  // observation must neither turn the call into a new load nor mutate IR.
  B.Ops.insert(B.Ops.begin() + 2, op(NdOp::STORE, {},
                                     {MedVar::makeConst(0x3000, 8),
                                      MedVar::makeConst(0x4000, 8)}));
  const auto Target = resolvePreSSAMedCallTarget(B, value(5), Arch::X64);
  ASSERT_TRUE(Target);
  EXPECT_EQ(Target->Address, 0x3000u);
  EXPECT_TRUE(Target->ThroughSlot);
  EXPECT_EQ(B.Ops.size(), 7u);
}

TEST(MedCachedCallTarget, WindowsVolatileTransportIsNotAnAggregateResult) {
  for (BinaryFormat Format : {BinaryFormat::COFF, BinaryFormat::ELF}) {
    LowFunc F;
    F.Name = "transport_after_call";
    F.Entry = 0x1000;
    LowBlock B;
    B.Id = 0;
    B.StartAddr = F.Entry;
    const auto Add = [&](NdOp Opcode, NdVar Out,
                         std::initializer_list<NdVar> Inputs) {
      LowOp O;
      O.Opcode = Opcode;
      O.Addr = F.Entry + B.Ops.size();
      O.Output = Out;
      for (const auto &V : Inputs)
        O.Inputs[O.NumInputs++] = V;
      B.Ops.push_back(O);
    };
    Add(NdOp::CALL, NdVar::reg(x86reg::RAX, 8), {NdVar::cst(0x2000, 8)});
    Add(NdOp::STORE, {}, {NdVar::cst(0x4000, 8), NdVar::reg(x86reg::RAX, 8)});
    Add(NdOp::STORE, {}, {NdVar::cst(0x4008, 8), NdVar::reg(x86reg::RDX, 8)});
    Add(NdOp::RETURN, {}, {NdVar::reg(x86reg::RAX, 8)});
    F.Blocks.push_back(B);
    LowToMedConverter Converter;
    const auto M = Converter.convert(F, Arch::X64, Format);
    bool Found = false;
    for (const auto &Block : M.Blocks)
      for (const auto &O : Block.Ops)
        if (O.Opcode == NdOp::CALL) {
          Found = true;
          EXPECT_EQ(O.Output.Size, Format == BinaryFormat::COFF ? 8 : 16);
        }
    EXPECT_TRUE(Found);
  }
}

TEST(MedCachedCallTarget, HighIRCallsTheCapturedValueAfterTheSlotChanges) {
  for (bool Spilled : {false, true}) {
    SCOPED_TRACE(Spilled);
    MedFunc F;
    F.Entry = 0x1000;
    F.Name = "captured_call";
    F.FrameSize = 64;
    MedBlock B;
    B.Id = 0;
    B.StartAddr = F.Entry;
    const auto SP = reg(1, x86reg::RSP);
    B.Ops = {op(NdOp::INT_SUB, value(2), {SP, MedVar::makeConst(16, 8)}),
             op(NdOp::LOAD, value(3), {MedVar::makeConst(0x3000, 8)}),
             op(NdOp::STORE, {},
                {MedVar::makeConst(0x3000, 8), MedVar::makeConst(0x4000, 8)}),
             op(NdOp::STORE, {}, {value(2), value(3)}),
             op(NdOp::LOAD, value(5), {value(2)}),
             op(NdOp::INDIR_CALL, value(6), {Spilled ? value(5) : value(3)}),
             op(NdOp::RETURN, {}, {value(6)})};
    for (size_t I = 0; I < B.Ops.size(); ++I)
      B.Ops[I].Addr = F.Entry + I;
    F.Blocks = {B};
    const std::map<va_t, std::string> Names{{0x3000, "observed_import"}};
    MedToHighConverter Converter;
    Converter.setFuncNames(&Names);
    auto High = Converter.convert(F, Arch::X64);
    bool Found = false;
    walkStmts(High.Body, [&](const HighStmt &S) {
      forEachRhsExpr(S, [&](const ExprPtr &Root) {
        const auto Find = [&](auto &&Self, const ExprPtr &E) -> void {
          if (!E)
            return;
          if (E->Kind == ExprKind::Call) {
            Found = true;
            EXPECT_TRUE(E->IsIndirectCall);
            EXPECT_TRUE(E->IndirectTarget);
            EXPECT_EQ(E->CallAddr, 0x3000u);
          }
          E->forEachChildExpr([&](const ExprPtr &Child) { Self(Self, Child); });
        };
        Find(Find, Root);
      });
    });
    EXPECT_TRUE(Found);
  }
}

TEST(MedCachedCallTarget,
     LiveImportLoadsThroughConstantAddressCopiesKeepNames) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64})
    for (unsigned Boundary = 0; Boundary < 3; ++Boundary) {
      SCOPED_TRACE(static_cast<unsigned>(Architecture));
      SCOPED_TRACE(Boundary);
      MedFunc F;
      F.Entry = 0x1000;
      F.Name = "live_import";
      MedBlock B;
      B.Id = 0;
      B.StartAddr = F.Entry;
      B.Ops = {op(NdOp::COPY, value(2), {MedVar::makeConst(0x3000, 8)}),
               op(NdOp::LOAD, value(3), {value(2)})};
      if (Boundary == 1)
        B.Ops.push_back(
            op(NdOp::STORE, {},
               {MedVar::makeConst(0x3000, 8), MedVar::makeConst(0x4000, 8)}));
      else if (Boundary == 2)
        B.Ops.push_back(
            op(NdOp::CALL, value(4), {MedVar::makeConst(0x2000, 8)}));
      B.Ops.push_back(op(NdOp::INDIR_CALL, value(6), {value(3)}));
      B.Ops.push_back(op(NdOp::RETURN, {}, {value(6)}));
      for (size_t I = 0; I < B.Ops.size(); ++I) {
        B.Ops[I].Addr = F.Entry + I;
        B.Ops[I].Output.TheArch = Architecture;
        for (unsigned K = 0; K < B.Ops[I].NumInputs; ++K)
          B.Ops[I].Inputs[K].TheArch = Architecture;
      }
      F.Blocks = {B};
      const std::map<va_t, std::string> Names{{0x3000, "observed_import"}};
      MedToHighConverter Converter;
      Converter.setFuncNames(&Names);
      const auto High = Converter.convert(F, Architecture);
      bool Found = false;
      walkStmts(High.Body, [&](const HighStmt &S) {
        forEachRhsExpr(S, [&](const ExprPtr &Root) {
          const auto Find = [&](auto &&Self, const ExprPtr &E) -> void {
            if (!E)
              return;
            if (E->Kind == ExprKind::Call && E->CallAddr == 0x3000) {
              Found = true;
              EXPECT_EQ(E->IsIndirectCall, Boundary != 0);
              EXPECT_EQ(bool(E->IndirectTarget), Boundary != 0);
              if (!Boundary)
                EXPECT_EQ(E->CallTarget, "observed_import");
            }
            E->forEachChildExpr(
                [&](const ExprPtr &Child) { Self(Self, Child); });
          };
          Find(Find, Root);
        });
      });
      EXPECT_TRUE(Found);
    }
}

TEST(MedCachedCallTarget, HighIRNamesOnlyImportsWhoseReadStillReachesTheCall) {
  enum class Transport { Direct, Copy, Spill, PredecessorFrame, CheckedStore };
  for (Arch Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64,
                            Arch::MIPS32EL, Arch::MIPS64})
    for (Transport Via : {Transport::Direct, Transport::Copy, Transport::Spill,
                          Transport::PredecessorFrame, Transport::CheckedStore})
      for (bool SlotChanges : {false, true}) {
        SCOPED_TRACE(static_cast<int>(Architecture));
        SCOPED_TRACE(static_cast<int>(Via));
        SCOPED_TRACE(SlotChanges);
        const auto &Registers = getTargetRegInfo(Architecture);
        const auto PointerBytes = Registers.PointerSize;
        int Next = 0;
        const auto Temp = [&] {
          auto V = value(Next++, PointerBytes);
          V.TheArch = Architecture;
          V.SSAVer = 1;
          return V;
        };
        auto SP = Temp();
        SP.Kind = MedVar::Reg;
        SP.RegOff = Registers.StackPointer;
        SP.SSAVer = 0;
        const auto Address = Temp();
        const auto Observed = Temp();
        const auto Result = Temp();
        MedBlock B;
        B.Id = 0;
        B.StartAddr = kObservationEntry;
        B.Ops = {op(NdOp::INT_ADD, Address,
                    {MedVar::makeConst(kObservationSlotBase, PointerBytes),
                     MedVar::makeConst(kObservationSlotOffset, PointerBytes)}),
                 op(NdOp::LOAD, Observed, {Address})};
        const auto ObservationIndex = B.Ops.size() - 1;
        MedBlock Entry;
        if (Via == Transport::PredecessorFrame ||
            Via == Transport::CheckedStore) {
          // The address is a private spill, even when the frame pointer was
          // set before this block. Checking alignment is not a memory write.
          const auto Frame = Temp();
          auto Adjust = op(
              NdOp::INT_SUB, Frame,
              {SP, MedVar::makeConst(kObservationSpillOffset, PointerBytes)});
          if (Via == Transport::PredecessorFrame) {
            Entry.Id = 0;
            Entry.StartAddr = kObservationEntry - 1;
            Entry.Succs = {1};
            Adjust.Addr = Entry.StartAddr;
            Entry.Ops.push_back(Adjust);
            B.Id = 1;
            B.Preds = {0};
          } else {
            B.Ops.push_back(Adjust);
            auto Checked = Frame;
            if (PointerBytes < 8) {
              Checked = Temp();
              Checked.Size = 8;
              B.Ops.push_back(op(NdOp::INT_ZEXT, Checked, {Frame}));
            }
            B.Ops.push_back(
                op(NdOp::INTRINSIC, {},
                   {MedVar::makeConst(uint64_t(Intrinsic::RequireAligned), 2),
                    Checked, MedVar::makeConst(PointerBytes, 8)}));
          }
          B.Ops.push_back(
              op(NdOp::STORE, {}, {Frame, MedVar::makeConst(8, PointerBytes)}));
        }
        if (SlotChanges)
          B.Ops.push_back(op(NdOp::STORE, {},
                             {Address, MedVar::makeConst(kReplacementCallable,
                                                         PointerBytes)}));
        MedVar Target = Observed;
        if (Via == Transport::Copy) {
          Target = Temp();
          B.Ops.push_back(op(NdOp::COPY, Target, {Observed}));
        } else if (Via == Transport::Spill) {
          const auto Frame = Temp();
          Target = Temp();
          B.Ops.push_back(op(
              NdOp::INT_SUB, Frame,
              {SP, MedVar::makeConst(kObservationSpillOffset, PointerBytes)}));
          B.Ops.push_back(op(NdOp::STORE, {}, {Frame, Observed}));
          B.Ops.push_back(op(NdOp::LOAD, Target, {Frame}));
        }
        const auto CallIndex = B.Ops.size();
        const auto CallSite = kObservationEntry + CallIndex;
        const auto Observation = resolveMedCallTarget(B, CallIndex, Target);
        ASSERT_TRUE(Observation);
        EXPECT_TRUE(Observation->ThroughSlot);
        EXPECT_EQ(Observation->LoadIndex, ObservationIndex);
        const auto PreSSA = resolvePreSSAMedCallTarget(B, Target, Architecture);
        ASSERT_TRUE(PreSSA);
        EXPECT_EQ(PreSSA->LoadIndex, ObservationIndex);
        B.Ops.push_back(op(NdOp::INDIR_CALL, Result, {Target}));
        B.Ops.push_back(op(NdOp::RETURN, {}, {Result}));
        for (size_t I = 0; I < B.Ops.size(); ++I)
          B.Ops[I].Addr = kObservationEntry + I;
        MedFunc F;
        F.Entry = kObservationEntry;
        F.Name = kObservationFunction;
        F.FrameSize = kObservationFrameBytes;
        F.Blocks = {B};
        if (!Entry.Ops.empty()) {
          F.Entry = Entry.StartAddr;
          F.Blocks.insert(F.Blocks.begin(), std::move(Entry));
        }
        const auto Slot = kObservationSlotBase + kObservationSlotOffset;
        const std::map<va_t, std::string> Names{{Slot, kObservedImport}};
        MedToHighConverter Converter;
        Converter.setFuncNames(&Names);
        const auto High = Converter.convert(F, Architecture);
        const unsigned Calls =
            checkCallAt(High, CallSite, [&](const HighExpr &E) {
              EXPECT_EQ(E.CallAddr, Slot);
              EXPECT_EQ(E.IsIndirectCall, SlotChanges);
              if (SlotChanges)
                EXPECT_TRUE(E.IndirectTarget);
              else
                EXPECT_EQ(E.CallTarget, kObservedImport);
            });
        EXPECT_EQ(Calls, 1u);
      }
}

TEST(MedCachedCallTarget,
     CrossBlockObservationsKeepTheSignatureAndCapturedValue) {
  enum class Barrier { None, Store, Call, OrderedRead, Join };
  for (Arch Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (Barrier Between : {Barrier::None, Barrier::Store, Barrier::Call,
                            Barrier::OrderedRead, Barrier::Join}) {
      SCOPED_TRACE(static_cast<int>(Architecture));
      SCOPED_TRACE(static_cast<int>(Between));
      const auto PointerBytes = getTargetRegInfo(Architecture).PointerSize;
      auto Observed = value(0, PointerBytes);
      Observed.TheArch = Architecture;
      Observed.SSAVer = 1;
      auto Result = value(1, PointerBytes);
      Result.TheArch = Architecture;
      Result.SSAVer = 1;
      auto Auxiliary = value(2, PointerBytes);
      Auxiliary.TheArch = Architecture;
      Auxiliary.SSAVer = 1;
      const auto Slot = kObservationSlotBase + kObservationSlotOffset;
      MedBlock Read;
      Read.Id = 0;
      Read.StartAddr = kObservationEntry;
      Read.Succs = {1};
      Read.Ops = {
          op(NdOp::LOAD, Observed, {MedVar::makeConst(Slot, PointerBytes)}),
          op(NdOp::BRANCH, {},
             {MedVar::makeConst(kObservationSuccessor, PointerBytes)})};
      MedBlock Call;
      Call.Id = 1;
      Call.StartAddr = kObservationSuccessor;
      Call.Preds = {0};
      if (Between == Barrier::Store)
        Call.Ops.push_back(
            op(NdOp::STORE, {},
               {MedVar::makeConst(Slot, PointerBytes),
                MedVar::makeConst(kReplacementCallable, PointerBytes)}));
      else if (Between == Barrier::Call)
        Call.Ops.push_back(
            op(NdOp::CALL, Auxiliary,
               {MedVar::makeConst(kReplacementCallable, PointerBytes)}));
      else if (Between == Barrier::OrderedRead) {
        auto Ordered =
            op(NdOp::LOAD, Auxiliary, {MedVar::makeConst(Slot, PointerBytes)});
        Ordered.MemoryOrdering = NdMemoryOrdering::Acquire;
        Call.Ops.push_back(Ordered);
      }
      const auto CallSite = Call.StartAddr + Call.Ops.size();
      Call.Ops.push_back(op(NdOp::INDIR_CALL, Result, {Observed}));
      Call.Ops.push_back(op(NdOp::RETURN, {}, {Result}));
      MedFunc F;
      F.Entry = kObservationEntry;
      F.Name = kObservationFunction;
      F.Blocks = {Read, Call};
      if (Between == Barrier::Join) {
        auto &Entry = F.Blocks.front();
        Entry.Succs = {1, 2};
        const auto OtherEntry = kObservationSuccessor + kObservationBlockStride;
        Entry.Ops.back() =
            op(NdOp::COND_BR, {},
               {MedVar::makeConst(OtherEntry, PointerBytes), Observed});
        MedBlock Other;
        Other.Id = 2;
        Other.StartAddr = OtherEntry;
        Other.Preds = {0};
        Other.Succs = {1};
        Other.Ops = {
            op(NdOp::BRANCH, {},
               {MedVar::makeConst(kObservationSuccessor, PointerBytes)})};
        F.Blocks[1].Preds.push_back(Other.Id);
        F.Blocks.push_back(Other);
      }
      for (auto &B : F.Blocks) {
        for (size_t I = 0; I < B.Ops.size(); ++I)
          B.Ops[I].Addr = B.StartAddr + I;
        B.EndAddr = B.StartAddr + B.Ops.size();
      }
      const std::map<va_t, std::string> Names{{Slot, kObservedImport}};
      MedToHighConverter Converter;
      Converter.setFuncNames(&Names);
      const auto High = Converter.convert(F, Architecture);
      const unsigned Calls =
          checkCallAt(High, CallSite, [&](const HighExpr &E) {
            EXPECT_EQ(E.CallAddr, Slot);
            EXPECT_EQ(E.IsIndirectCall, Between != Barrier::None);
            if (Between == Barrier::None)
              EXPECT_EQ(E.CallTarget, kObservedImport);
            else {
              ASSERT_TRUE(E.IndirectTarget);
              ASSERT_EQ(E.IndirectTarget->Kind, ExprKind::Var);
              EXPECT_EQ(E.IndirectTarget->Var, Observed);
            }
          });
      EXPECT_EQ(Calls, 1u);
    }
}

TEST(MedCachedCallTarget,
     MIPSImportsRequireTheSameLiveReadOnEveryIncomingEdge) {
  enum class Path {
    Single,
    Same,
    Different,
    SameCopy,
    DifferentCopy,
    StoreBeforeJoin,
    StoreAfterJoin,
    Ordered,
    Wide,
    ZeroExtended
  };
  for (Arch A :
       {Arch::MIPS64, Arch::MIPS64EL, Arch::MIPS64N32, Arch::MIPS64N32EL})
    for (Path P :
         {Path::Single, Path::Same, Path::Different, Path::SameCopy,
          Path::DifferentCopy, Path::StoreBeforeJoin, Path::StoreAfterJoin,
          Path::Ordered, Path::Wide, Path::ZeroExtended}) {
      const bool N32 = isMIPSN32(A);
      if (!N32 && (P == Path::Wide || P == Path::ZeroExtended))
        continue;
      SCOPED_TRACE(int(A));
      SCOPED_TRACE(int(P));
      const va_t Slot = N32 ? 0x80001000 : 0x180001000;
      const auto Address = [&](va_t Key) {
        return MedVar::makeConst(N32 ? uint64_t(llvm::SignExtend64<32>(Key))
                                     : Key,
                                 8, ConstantAddressProvenance::DataAddress);
      };
      int Next = 0;
      const auto Temp = [&](unsigned Bytes) {
        auto V = value(Next++, Bytes);
        V.TheArch = A;
        V.SSAVer = 1;
        return V;
      };
      const bool Join = P != Path::Single;
      MedFunc F;
      F.Entry = kObservationEntry;
      F.Name = kObservationFunction;
      F.Blocks.resize(Join ? 4 : 2);
      for (auto [I, B] : llvm::enumerate(F.Blocks)) {
        B.Id = I;
        B.StartAddr = F.Entry + I * kObservationBlockStride;
      }
      auto &Call = F.Blocks.back();
      const auto Replace =
          op(NdOp::STORE, {},
             {Address(Slot),
              MedVar::makeConst(kReplacementCallable, N32 ? 4 : 8)});
      const auto Read = [&](MedBlock &B, va_t Key) {
        const auto V = Temp(N32 && P != Path::Wide ? 4 : 8);
        B.Ops.push_back(op(NdOp::LOAD, V, {Address(Key)}));
        if (P == Path::Ordered && B.Id == 2)
          B.Ops.back().MemoryOrdering = NdMemoryOrdering::Acquire;
        auto Target = V;
        if (V.Size == 4) {
          Target = Temp(8);
          B.Ops.push_back(
              op(P == Path::ZeroExtended ? NdOp::INT_ZEXT : NdOp::INT_SEXT,
                 Target, {V}));
        }
        if (P == Path::StoreBeforeJoin && B.Id == 1)
          B.Ops.push_back(Replace);
        B.Ops.push_back(
            op(NdOp::BRANCH, {}, {MedVar::makeConst(Call.StartAddr, 8)}));
        B.Succs.push_back(Call.Id);
        Call.Preds.push_back(B.Id);
        return Target;
      };
      MedVar Target;
      if (Join) {
        auto &Entry = F.Blocks.front();
        Entry.Succs = {1, 2};
        auto Condition = reg(Next++,
                             getTargetRegInfo(A)
                                 .sourceIntegerArgumentLayout(BinaryFormat::ELF)
                                 .Registers.front(),
                             8);
        Condition.TheArch = A;
        Entry.Ops.push_back(
            op(NdOp::COND_BR, {},
               {MedVar::makeConst(F.Blocks[2].StartAddr, 8), Condition}));
        F.Blocks[1].Preds = {0};
        F.Blocks[2].Preds = {0};
        auto Left = Read(F.Blocks[1], Slot);
        const bool Different = P == Path::Different || P == Path::DifferentCopy;
        auto Right = Read(F.Blocks[2], Different ? Slot + 8 : Slot);
        Target = Temp(8);
        Call.Phis.push_back({Target, {{2, Right}, {1, Left}}, std::nullopt});
        if (P == Path::SameCopy || P == Path::DifferentCopy) {
          const auto Captured = Temp(8);
          Call.Ops.push_back(op(NdOp::COPY, Captured, {Target}));
          Target = Captured;
        }
      } else {
        Target = Read(F.Blocks[0], Slot);
      }
      if (P == Path::StoreAfterJoin)
        Call.Ops.push_back(Replace);
      const auto CallSite = Call.StartAddr + Call.Ops.size();
      auto Result = Temp(8);
      Call.Ops.push_back(op(NdOp::INDIR_CALL, Result, {Target}));
      Call.Ops.push_back(op(NdOp::RETURN, {}, {Result}));
      for (auto &B : F.Blocks) {
        for (auto [I, Op] : llvm::enumerate(B.Ops))
          Op.Addr = B.StartAddr + I;
        B.EndAddr = B.StartAddr + B.Ops.size();
      }
      const std::map<va_t, std::string> Names{{Slot, kObservedImport},
                                              {Slot + 8, "other"}};
      MedToHighConverter Converter;
      Converter.setFuncNames(&Names);
      auto High = Converter.convert(F, A);
      const bool Live =
          P == Path::Single || P == Path::Same || P == Path::SameCopy;
      const auto Count = checkCallAt(High, CallSite, [&](const HighExpr &E) {
        EXPECT_EQ(E.IsIndirectCall, !Live);
        if (Live) {
          EXPECT_EQ(E.CallAddr, Slot);
          EXPECT_EQ(E.CallTarget, kObservedImport);
        } else {
          EXPECT_TRUE(E.IndirectTarget);
          if (P == Path::StoreBeforeJoin || P == Path::StoreAfterJoin)
            EXPECT_EQ(E.CallAddr, Slot);
          else
            EXPECT_NE(E.CallAddr, Slot);
        }
      });
      EXPECT_EQ(Count, 1u);
    }
}

TEST(MedCachedCallTarget, MachineSummaryAdapterKeepsTheOriginalCallOperand) {
  for (bool Import : {false, true}) {
    const auto M = cached(Import);
    LowBlock B;
    const auto Convert = [](const MedVar &V) {
      return V.isConst()             ? NdVar::cst(V.ConstVal, V.Size)
             : V.Kind == MedVar::Reg ? NdVar::reg(V.RegOff, V.Size)
                                     : NdVar::tmp(V.Id, V.Size);
    };
    for (const auto &Op : M.Ops) {
      LowOp O;
      O.Opcode = Op.Opcode;
      O.Output = Convert(Op.Output);
      for (unsigned I = 0; I < Op.NumInputs; ++I)
        O.addInput(Convert(Op.Inputs[I]));
      B.Ops.push_back(O);
    }
    LowOp Call;
    Call.Opcode = NdOp::INDIR_CALL;
    Call.addInput(NdVar::tmp(5, 8));
    B.Ops.push_back(Call);
    const auto Targets = resolveLowBlockCallTargets(B, Arch::X64);
    ASSERT_EQ(Targets.size(), 1u);
    EXPECT_EQ(Targets.begin()->first, B.Ops.size() - 1);
    EXPECT_EQ(Targets.begin()->second.Address, Import ? 0x3000u : 0x1000u);
    EXPECT_EQ(Targets.begin()->second.ThroughSlot, Import);
    EXPECT_EQ(B.Ops.back(), Call);
    size_t Work = 1;
    EXPECT_TRUE(resolveLowBlockCallTargets(B, Arch::X64, &Work).empty());
    LowOp Clobber;
    Clobber.Opcode = NdOp::STORE;
    Clobber.addInput(NdVar::tmp(2, 8));
    Clobber.addInput(NdVar::cst(0, 4));
    B.Ops.insert(B.Ops.begin() + 3, Clobber);
    EXPECT_TRUE(resolveLowBlockCallTargets(B, Arch::X64).empty());
  }
}

TEST(MedCachedCallTarget, ASlotPrototypeTypesTheCaptureEvenWithoutAnSDK) {
  // A captured value may no longer equal the slot. Typing the call must
  // neither read the slot again nor turn the call into a direct one.
  for (auto [Module, Name, Count, Known] :
       {std::tuple{"ntdll.dll", "RtlMoveMemory", 3u, true},
        {"ntoskrnl.exe", "RtlZeroMemory", 2u, true},
        {"other.dll", "RtlMoveMemory", 3u, false},
        {"ntdll.dll", "RtlMoveMemory", 2u, false},
        {"ntdll.dll", "RtlCopyMemory", 3u, false}}) {
    SCOPED_TRACE(Module);
    SCOPED_TRACE(Name);
    SCOPED_TRACE(Count);
    BinaryImage Image;
    Image.Arch = Arch::ARM;
    Image.Bits = Bitness::Bits32;
    Image.Format = BinaryFormat::COFF;
    Import Imported;
    Imported.Module = Module;
    Imported.Name = Name;
    Imported.IATAddr = 0x3000;
    Image.Imports.push_back(Imported);
    const auto Word = NdType::makeInt(4, false);
    HighFunc F;
    F.Entry = 0x1000;
    F.Name = "captured";
    F.ReturnType = NdType::makeVoid();
    F.Params = {{"target", Word}, {"address", Word}};
    auto Parameter = [&](int Index) {
      auto P = value(Index, 4);
      P.Kind = MedVar::Param;
      P.TheArch = Image.Arch;
      return HighExpr::makeVar(P, Word);
    };
    std::vector<ExprPtr> Args(Count - 1, Parameter(1));
    Args.push_back(HighExpr::makeConst(4, 4));
    HighStmt S;
    S.Kind = StmtKind::Call;
    S.CallExpr =
        HighExpr::makeCall("indirect", Imported.IATAddr, std::move(Args));
    S.CallExpr->IsIndirectCall = true;
    S.CallExpr->IndirectTarget = Parameter(0);
    S.CallExpr->Type = NdType::makeVoid();
    F.Body.push_back(S);
    CEmitterOptions Options;
    Options.TheArch = Image.Arch;
    Options.Format = Image.Format;
    Options.Image = &Image;
    std::string Source;
    llvm::raw_string_ostream Output(Source);
    ASSERT_TRUE(HighCEmitter().emit({F}, Output, Options));
    EXPECT_EQ(Source.find(Name), std::string::npos) << Source;
    EXPECT_EQ(Source.find("void (*)(void *") != std::string::npos, Known)
        << Source;
    if (Known)
      source_call_execution_test::checkSyntax(
          Source,
          {"--target=thumbv7-pc-windows-msvc", "-ffreestanding", "-std=c2x"});
  }
}

TEST(MedCachedCallTarget, CapturedScalarImportsKeepTheirDeclaredPointerType) {
  class Header : public NullDebugContext {
  public:
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      if (Address != 0x3000 && Address != 0x2000)
        return std::nullopt;
      FunctionSym F;
      F.Addr = Address;
      F.Name = Address == 0x3000 ? "Observed" : "replace_pointer";
      F.ReturnType =
          Address == 0x3000 ? NdType::makeInt(4) : NdType::makeVoid();
      if (Address == 0x3000)
        F.Params = {{"code", NdType::makeInt(4, false)}};
      F.PlatformConvention = true;
      F.PrototypeFromHeader = true;
      F.CallConv = DebugCallConv::Cdecl;
      return F;
    }
  } Debug;
  for (Arch Architecture : {Arch::X64, Arch::AArch64})
    for (bool Replace : {false, true}) {
      SCOPED_TRACE(static_cast<unsigned>(Architecture));
      SCOPED_TRACE(Replace);
      BinaryImage Image;
      Image.Arch = Architecture;
      Image.Bits = Bitness::Bits64;
      Image.Format = BinaryFormat::COFF;
      Segment Data;
      Data.VA = 0x3000;
      Data.Size = Data.FileSz = 8;
      Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
      Data.Data.resize(8);
      Image.Segments.push_back(std::move(Data));
      Import Imported;
      Imported.Name = "Observed";
      Imported.IATAddr = 0x3000;
      Image.Imports.push_back(std::move(Imported));
      ASSERT_TRUE(Image.recordImportStorageSlot(
          0x3000, "Observed", 0, ImportStorageEvidence::LoaderBind));
      const auto Word = NdType::makeInt(8, false);
      const auto Code = NdType::makeInt(4, false);
      HighFunc F;
      F.Entry = 0x1000;
      F.Name = "captured_scalar";
      F.ReturnType = NdType::makeInt(4);
      F.Params = {{"code", Code}};
      auto Target = HighExpr::makeLoad(HighExpr::makeConst(0x3000, 8), Word);
      if (Replace) {
        auto Saved = value(17);
        Saved.TheArch = Architecture;
        HighStmt Capture;
        Capture.Kind = StmtKind::Assign;
        Capture.Dst = HighExpr::makeVar(Saved, Word);
        Capture.Val = Target;
        F.Body.push_back(Capture);
        Target = Capture.Dst;
        HighStmt Change;
        Change.Kind = StmtKind::Call;
        Change.CallExpr = HighExpr::makeCall("replace_pointer", 0x2000, {});
        Change.CallExpr->Type = NdType::makeVoid();
        F.Body.push_back(Change);
      }
      auto Parameter = value(0, 4);
      Parameter.Kind = MedVar::Param;
      Parameter.TheArch = Architecture;
      auto Call = HighExpr::makeCall("indirect", 0x3000,
                                     {HighExpr::makeVar(Parameter, Code)});
      Call->IsIndirectCall = true;
      Call->IndirectTarget = Target;
      Call->Type = F.ReturnType;
      HighStmt Return;
      Return.Kind = StmtKind::Return;
      Return.RetVal = Call;
      F.Body.push_back(Return);
      CEmitterOptions Options;
      Options.TheArch = Architecture;
      Options.Format = BinaryFormat::COFF;
      Options.Image = &Image;
      Options.EmitIncludes = false;
      std::string Source;
      llvm::raw_string_ostream Output(Source);
      ASSERT_TRUE(HighCEmitter().emit({F}, Output, Options, &Debug));
      Source = "#include <stdint.h>\n" + Source;
      EXPECT_NE(Source.find("(*__imp_Observed)(uint32_t)"), std::string::npos)
          << Source;
      source_call_execution_test::checkSyntax(
          Source,
          {Architecture == Arch::X64 ? "--target=x86_64-pc-windows-msvc"
                                     : "--target=aarch64-pc-windows-msvc",
           "-ffreestanding"});
      const std::string Oracle = R"c(
static int old_calls, new_calls;
static int32_t original(uint32_t code) {
  ++old_calls;
  return code == UINT32_MAX ? -37 : -41;
}
static int32_t replacement(uint32_t code) { ++new_calls; return 53; }
int32_t (*__imp_Observed)(uint32_t) = original;
void replace_pointer(void) { __imp_Observed = replacement; }
int main(void) {
  return captured_scalar(UINT32_MAX) != -37 || old_calls != 1 || new_calls;
}
)c";
      for (llvm::StringRef Level : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            Source + Oracle,
            {Level, "-fsanitize=undefined", "-fsanitize-trap=all"});
    }
}

TEST(MedCachedCallTarget, AffineCodeValuesKeepTheirAddressRole) {
  for (uint16_t Width : {uint16_t(4), uint16_t(8)})
    for (NdOp Opcode : {NdOp::INT_ADD, NdOp::INT_SUB}) {
      MedBlock B;
      auto Result = value(1, Width);
      const uint64_t Base = Width == 4 ? UINT32_MAX : UINT64_MAX;
      B.Ops = {
          op(Opcode, Result,
             {MedVar::makeConst(Base, Width), MedVar::makeConst(17, Width)})};
      const auto Target = resolvePreSSAMedCallTarget(
          B, Result, Width == 4 ? Arch::X86 : Arch::X64);
      ASSERT_TRUE(Target);
      EXPECT_FALSE(Target->ThroughSlot);
      EXPECT_EQ(Target->Address, Opcode == NdOp::INT_ADD ? 16u : Base - 17);
      B.Ops.push_back(op(NdOp::LOAD, value(2, Width), {Result}));
      const auto Slot = resolvePreSSAMedCallTarget(
          B, value(2, Width), Width == 4 ? Arch::X86 : Arch::X64);
      ASSERT_TRUE(Slot);
      EXPECT_TRUE(Slot->ThroughSlot);
      EXPECT_EQ(Slot->Address, Target->Address);
    }
}

TEST(MedCachedCallTarget, AffineCodeProofRejectsUnknownOrFutureInputs) {
  MedBlock B;
  B.Ops = {op(NdOp::INT_ADD, value(1), {value(2), MedVar::makeConst(17, 8)})};
  EXPECT_FALSE(resolvePreSSAMedCallTarget(B, value(1), Arch::X64));
  // A later definition cannot become evidence for a value at this call.
  B.Ops.push_back(op(NdOp::COPY, value(2), {MedVar::makeConst(0x1000, 8)}));
  EXPECT_FALSE(resolveMedCallTarget(B, 1, value(1)));
  B.Ops.front().Inputs[0] = MedVar::makeConst(0x1000, 4);
  EXPECT_FALSE(resolvePreSSAMedCallTarget(B, value(1), Arch::X64));
  B.Ops.front().Inputs[0] = MedVar::makeConst(0x1000, 8);
  B.Ops.front().MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
  EXPECT_FALSE(resolvePreSSAMedCallTarget(B, value(1), Arch::X64));
  B.Ops.front().MemoryOrdering = NdMemoryOrdering::None;
  size_t Work = 0;
  EXPECT_FALSE(resolvePreSSAMedCallTarget(B, value(1), Arch::X64, &Work));
}
TEST(MedCachedCallTarget, RelocatableObjectsNameOnlyAddressConstants) {
  // A relocatable object numbers its sections from zero: a null function
  // pointer equals the address of the routine that starts the first section,
  // and names nothing. Only a constant formed as a complete address does.
  using Provenance = ConstantAddressProvenance;
  for (Provenance P : {Provenance::Unknown, Provenance::Scalar,
                       Provenance::AddressFragment, Provenance::Address,
                       Provenance::DataAddress, Provenance::CodeAddress}) {
    SCOPED_TRACE(static_cast<unsigned>(P));
    MedBlock B;
    B.Ops = {op(NdOp::COPY, value(1), {MedVar::makeConst(0, 8, P)})};
    const auto Target = resolvePreSSAMedCallTarget(B, value(1), Arch::X64);
    ASSERT_TRUE(Target);
    EXPECT_FALSE(Target->ThroughSlot);
    EXPECT_EQ(Target->Provenance, P);
    EXPECT_TRUE(Target->addressesImage(/*Relocatable=*/false));
    EXPECT_EQ(Target->addressesImage(/*Relocatable=*/true),
              P == Provenance::Address || P == Provenance::DataAddress ||
                  P == Provenance::CodeAddress);
  }
  // `adrp; add` completes a page fragment into an address and `lea`
  // displaces one; a scalar plus a displacement stays a scalar.
  for (Provenance Base : {Provenance::Scalar, Provenance::AddressFragment,
                          Provenance::Address, Provenance::CodeAddress}) {
    SCOPED_TRACE(static_cast<unsigned>(Base));
    MedBlock B;
    B.Ops = {
        op(NdOp::INT_ADD, value(1),
           {MedVar::makeConst(0x1000, 8, Base), MedVar::makeConst(0xC8, 8)})};
    const auto Target = resolvePreSSAMedCallTarget(B, value(1), Arch::X64);
    ASSERT_TRUE(Target);
    EXPECT_EQ(Target->Address, 0x10C8u);
    EXPECT_EQ(Target->Provenance,
              Base == Provenance::AddressFragment ? Provenance::Address : Base);
    EXPECT_EQ(Target->addressesImage(true), Base != Provenance::Scalar);
    // The slot a load through that address reads is addressed the same way.
    B.Ops.push_back(op(NdOp::LOAD, value(2), {value(1)}));
    const auto Slot = resolvePreSSAMedCallTarget(B, value(2), Arch::X64);
    ASSERT_TRUE(Slot);
    EXPECT_TRUE(Slot->ThroughSlot);
    EXPECT_EQ(Slot->addressesImage(true), Base != Provenance::Scalar);
  }
}

TEST(MedCachedCallTarget,
     RelocatableObjectCallsItsOwnRoutineThroughItsAddress) {
  // `mov [rsp-8], <pointer>; mov rax, [rsp-8]; call rax` in an image whose
  // first routine starts at address zero. A linked image's call is one to
  // that routine either way. A relocatable object's is one where the pointer
  // is the routine's address, and stays a call through the pointer where it
  // is a scalar that only equals it: a null function pointer.
  for (bool Address : {false, true})
    for (bool Relocatable : {false, true}) {
      SCOPED_TRACE(Address);
      SCOPED_TRACE(Relocatable);
      BinaryImage Image;
      Image.Arch = Arch::X64;
      Image.Bits = Bitness::Bits64;
      Image.Format = BinaryFormat::ELF;
      Image.IsRelocatable = Relocatable;
      Segment Text;
      Text.VA = 0;
      Text.Size = Text.FileSz = 0x100;
      Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
      Text.Data.resize(0x100);
      Image.Segments.push_back(std::move(Text));
      Symbol Routine;
      Routine.Name = "routine";
      Routine.Addr = 0;
      Routine.Size = 0x10;
      Routine.IsFunc = true;
      Image.Symbols.push_back(std::move(Routine));

      LowFunc F;
      F.Name = "caller";
      F.Entry = 0x40;
      LowBlock B;
      B.Id = 0;
      B.StartAddr = F.Entry;
      const auto Add = [&](NdOp Opcode, NdVar Out,
                           std::initializer_list<NdVar> Inputs) {
        LowOp O;
        O.Opcode = Opcode;
        O.Addr = F.Entry + B.Ops.size();
        O.Output = Out;
        for (const auto &V : Inputs)
          O.Inputs[O.NumInputs++] = V;
        B.Ops.push_back(O);
      };
      const NdVar Slot = NdVar::tmp(0x10000, 8);
      const NdVar Pointer = NdVar::tmp(0x10008, 8);
      Add(NdOp::INT_SUB, Slot,
          {NdVar::reg(x86reg::RSP, 8), NdVar::scalar(8, 8)});
      Add(NdOp::STORE, {},
          {Slot, Address ? NdVar::codeAddress(0, 8) : NdVar::scalar(0, 8)});
      Add(NdOp::LOAD, Pointer, {Slot});
      Add(NdOp::INDIR_CALL, NdVar::reg(x86reg::RAX, 8), {Pointer});
      Add(NdOp::RETURN, {}, {NdVar::reg(x86reg::RAX, 8)});
      F.Blocks.push_back(B);

      LowToMedConverter Converter;
      Converter.setBinaryImage(&Image);
      const auto M = Converter.convert(F, Arch::X64, BinaryFormat::ELF);
      bool Direct = false, Indirect = false;
      for (const auto &Block : M.Blocks)
        for (const auto &O : Block.Ops) {
          Direct |= O.Opcode == NdOp::CALL && O.NumInputs &&
                    O.Inputs[0].isConst() && O.Inputs[0].ConstVal == 0;
          Indirect |= O.Opcode == NdOp::INDIR_CALL;
        }
      EXPECT_EQ(Direct, Address || !Relocatable);
      EXPECT_EQ(Indirect, !Direct);
    }
}

TEST(MedCachedCallTarget, MachineSummaryAdapterKeepsAddressProvenance) {
  // The call-register summary projects the same calls lifting makes direct
  // (summarizeRecoveredCallRegisters): its adapter has to carry what the
  // pointer's constant is.
  for (bool Address : {false, true}) {
    LowBlock B;
    LowOp Copy;
    Copy.Opcode = NdOp::COPY;
    Copy.Output = NdVar::tmp(1, 8);
    Copy.addInput(Address ? NdVar::codeAddress(0x1000, 8)
                          : NdVar::scalar(0x1000, 8));
    B.Ops.push_back(Copy);
    LowOp Call;
    Call.Opcode = NdOp::INDIR_CALL;
    Call.addInput(NdVar::tmp(1, 8));
    B.Ops.push_back(Call);
    const auto Targets = resolveLowBlockCallTargets(B, Arch::X64);
    ASSERT_EQ(Targets.size(), 1u);
    EXPECT_EQ(Targets.begin()->second.Address, 0x1000u);
    EXPECT_TRUE(Targets.begin()->second.addressesImage(false));
    EXPECT_EQ(Targets.begin()->second.addressesImage(true), Address);
  }
}

} // namespace
