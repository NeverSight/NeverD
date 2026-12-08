//===- InstructionRelocationsTests.cpp - Field selection boundaries -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Compare occurrence selection with independent linear range membership.
/// These tests inspect metadata and do not execute instructions.
//===----------------------------------------------------------------------===//

#include "gtest/gtest.h"

#include "neverd/decode/Decoder.h"
#include "neverd/decode/InstructionRelocations.h"
#include "neverd/loader/BinaryImage.h"

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace neverd {
namespace {

BinaryImage relocationImage(Arch A, BinaryFormat Format) {
  BinaryImage Image;
  Image.Arch = A;
  Image.Format = Format;
  Image.Bits =
      A == Arch::X86 || A == Arch::ARM ? Bitness::Bits32 : Bitness::Bits64;
  for (va_t VA : {0x8000u, 0x9000u}) {
    Segment S;
    S.VA = VA;
    S.Size = S.FileSz = 64;
    S.Data.resize(64);
    S.Flags = SegmentFlags::Readable;
    if (VA == 0x9000)
      S.Flags = S.Flags | SegmentFlags::Executable;
    Image.Segments.push_back(std::move(S));
  }
  for (va_t VA : {0x1000u, 0x1008u, 0x1020u})
    Image.DataAddressRelocOperands[VA] = {0x8010, 0x8010, 8, 0x8000};
  for (va_t VA : {0x1004u, 0x1020u})
    Image.CodeAddressRelocOperands[VA] = {0x9010, 0x9010, 4, 0x9000};
  return Image;
}

void expectLinearSelection(const BinaryImage &Image, va_t Start,
                           uint16_t Size) {
  // Independently visit every record. Only its start must lie inside the
  // instruction; architecture consumers still authenticate the whole field.
  const va_t End = Start + Size;
  std::vector<RelocatedAddressOperand> Expected;
  for (bool Code : {false, true}) {
    const auto &Fields =
        Code ? Image.CodeAddressRelocOperands : Image.DataAddressRelocOperands;
    for (const auto &[VA, Field] : Fields)
      if (VA >= Start && VA < End)
        Expected.push_back({VA, Field.EncodedValue, Field.TargetVA, Field.Width,
                            Code ? ConstantAddressProvenance::CodeAddress
                                 : ConstantAddressProvenance::DataAddress,
                            Field.TargetOwnerVA, false});
  }
  const auto Actual =
      instructionRelocations(Image, DecodedInsn{Start, Size, 0, nullptr});
  ASSERT_TRUE(Actual.Scalars.empty());
  ASSERT_EQ(Actual.Addresses.size(), Expected.size());
  for (size_t I = 0; I != Expected.size(); ++I) {
    const auto &A = Actual.Addresses[I];
    const auto &E = Expected[I];
    EXPECT_EQ(A.FieldVA, E.FieldVA);
    EXPECT_EQ(A.EncodedValue, E.EncodedValue);
    EXPECT_EQ(A.TargetVA, E.TargetVA);
    EXPECT_EQ(A.Width, E.Width);
    EXPECT_EQ(A.Provenance, E.Provenance);
    EXPECT_EQ(A.TargetOwnerVA, E.TargetOwnerVA);
    EXPECT_EQ(A.PCRelativeFromInstructionEnd, E.PCRelativeFromInstructionEnd);
  }
}

TEST(InstructionRelocations, AFixedImagesDisplacementIntoPageZeroIsANumber) {
  // Mach-O's __PAGEZERO maps nothing below the image. In an image that loads
  // at its link address a displacement there, as the offset of a field in
  // the structure a register points to, is a number; one into __DATA is the
  // address of the data there.
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::MachO;
  Image.Bits = Bitness::Bits64;
  Image.LoadsAtLinkAddress = true;
  auto addSegment = [&](const char *Name, va_t VA, uint64_t Size,
                        SegmentFlags Flags, std::vector<uint8_t> Bytes) {
    Segment S;
    S.Name = Name;
    S.VA = VA;
    S.Size = Size;
    S.FileSz = Bytes.size();
    S.Data = std::move(Bytes);
    S.Flags = Flags;
    Image.Segments.push_back(std::move(S));
  };
  addSegment("__PAGEZERO", 0, 0x1000000, SegmentFlags::None, {});
  // cmp qword ptr [r11 + 0x2558], r12
  // mov rax, qword ptr [rcx + 0x1001010]
  std::vector<uint8_t> Text = {0x4d, 0x39, 0xa3, 0x58, 0x25, 0x00, 0x00,
                               0x48, 0x8b, 0x81, 0x10, 0x10, 0x00, 0x01};
  Text.resize(0x40, 0xcc);
  addSegment("__TEXT", 0x1000000, 0x40,
             SegmentFlags::Readable | SegmentFlags::Executable,
             std::move(Text));
  addSegment("__DATA", 0x1001000, 0x40,
             SegmentFlags::Readable | SegmentFlags::Writable,
             std::vector<uint8_t>(0x40));

  Decoder Dec;
  ASSERT_TRUE(Dec.init(Image));
  auto decodeAt = [&](va_t Address) {
    const Segment &Text = Image.Segments[1];
    const size_t Offset = static_cast<size_t>(Address - Text.VA);
    DecodedInsn Insn{};
    EXPECT_TRUE(Dec.decodeOne(Text.Data.data() + Offset,
                              Text.Data.size() - Offset, Address, Insn));
    return Insn;
  };
  EXPECT_TRUE(
      instructionRelocations(Image, decodeAt(0x1000000)).Addresses.empty());
  const auto Data = instructionRelocations(Image, decodeAt(0x1000007));
  ASSERT_EQ(Data.Addresses.size(), 1u);
  EXPECT_EQ(Data.Addresses.front().TargetVA, 0x1001010u);
  EXPECT_EQ(Data.Addresses.front().Provenance,
            ConstantAddressProvenance::DataAddress);
}

TEST(InstructionRelocations, AllArchitecturesKeepHalfOpenFieldSelection) {
  for (Arch A : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      SCOPED_TRACE(int(A));
      SCOPED_TRACE(int(Format));
      const auto Image = relocationImage(A, Format);
      for (va_t Start : {uint64_t(0), uint64_t(0xff8), uint64_t(0xfff),
                         uint64_t(0x1000), uint64_t(0x1001), uint64_t(0x1004),
                         uint64_t(0x1008), uint64_t(0x101f), uint64_t(0x1020),
                         uint64_t(0x1021), UINT64_MAX - 2, UINT64_MAX})
        for (uint16_t Size : {0, 1, 2, 4, 8, 16}) {
          SCOPED_TRACE(Start);
          SCOPED_TRACE(Size);
          expectLinearSelection(Image, Start, Size);
        }
    }
}

TEST(InstructionRelocations, ExtremaTrackMutationWithoutCaching) {
  auto Image = relocationImage(Arch::X64, BinaryFormat::COFF);
  Image.DataAddressRelocOperands.clear();
  Image.CodeAddressRelocOperands.clear();
  expectLinearSelection(Image, 0xfff, 2);
  Image.DataAddressRelocOperands[0x1000] = {0x8010, 0x8010, 8, 0x8000};
  expectLinearSelection(Image, 0xfff, 2);
  expectLinearSelection(Image, 0x1000, 1);
  expectLinearSelection(Image, 0x1001, 1);
  Image.DataAddressRelocOperands[0xff0] = {0x8010, 0x8010, 8, 0x8000};
  Image.DataAddressRelocOperands[0x1030] = {0x8010, 0x8010, 8, 0x8000};
  expectLinearSelection(Image, 0xfef, 2);
  expectLinearSelection(Image, 0x1030, 1);
  Image.DataAddressRelocOperands.erase(0xff0);
  Image.DataAddressRelocOperands.erase(0x1030);
  expectLinearSelection(Image, 0xfef, 2);
  expectLinearSelection(Image, 0x1030, 1);
}

TEST(InstructionRelocations, InRangeFieldsKeepOwnerAndPCRelativeChecks) {
  auto Image = relocationImage(Arch::X64, BinaryFormat::ELF);
  Image.DataAddressRelocOperands.clear();
  Image.CodeAddressRelocOperands.clear();
  // PC-relative target is recomputed from instruction end before ownership.
  Image.DataAddressRelocOperands[0x800d] = {0xf8, 0xdead, 1, 0x8000, true};
  Image.DataAddressRelocOperands[0x800e] = {0x8010, 0x8010, 8, InvalidVA};
  Image.DataAddressRelocOperands[0x800f] = {0, 0x8010, 0, 0x8000, true};
  const auto Selected =
      instructionRelocations(Image, DecodedInsn{0x800c, 4, 0, nullptr});
  ASSERT_EQ(Selected.Addresses.size(), 1u);
  EXPECT_EQ(Selected.Addresses[0].FieldVA, 0x800du);
  EXPECT_EQ(Selected.Addresses[0].EncodedValue, 0xf8u);
  EXPECT_EQ(Selected.Addresses[0].TargetVA, 0x8008u);
  EXPECT_EQ(Selected.Addresses[0].TargetOwnerVA, 0x8000u);
  EXPECT_TRUE(Selected.Addresses[0].PCRelativeFromInstructionEnd);
}

} // namespace
} // namespace neverd
