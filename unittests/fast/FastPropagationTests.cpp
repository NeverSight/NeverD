//===- FastPropagationTests.cpp - Changes to call facts
//--------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Check propagation order and the work needed for a long call chain.
///
//===----------------------------------------------------------------------===//

#include "../../lib/fast/FastPropagation.h"
#include "FastTestImage.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;

namespace {

// The change order matters for shared integer and floating positions. A
// sparse scan must visit a later reader in this round and an earlier one
// in the next round. A step can depend on itself or on several functions.
TEST(FastPropagation, ChangedStepsStayInScanOrder) {
  constexpr size_t Count = 4;
  fast::IndexLists Inputs;
  Inputs.add(1);
  Inputs.close();
  Inputs.add(2);
  Inputs.add(3);
  Inputs.close();
  Inputs.add(0);
  Inputs.close();
  Inputs.add(3);
  Inputs.close();
  const auto Run = [&](bool Sparse) {
    unsigned Values[Count] = {};
    std::vector<size_t> Changes;
    const auto Update = [&](size_t I) {
      unsigned Next = I == 3 ? (Values[I] << 1) | 1u : 0;
      for (size_t Source : Inputs[I])
        Next |= Values[Source];
      if (Next > 7 || Values[I] == Next)
        return fast::IndexLists::None;
      Values[I] = Next;
      Changes.push_back(I);
      return I;
    };
    if (Sparse) {
      fast::propagateChanges(Count, Inputs, Update);
    } else {
      for (bool Changed = true; Changed;) {
        Changed = false;
        for (size_t I = 0; I < Count; ++I)
          Changed |= Update(I) != fast::IndexLists::None;
      }
    }
    for (unsigned Value : Values)
      EXPECT_EQ(Value, 7u);
    return Changes;
  };
  EXPECT_EQ(Run(true), Run(false));
}

// A single seed at the far end used to require one complete scan per
// wrapper. Count updates instead of depending on the speed of the host.
TEST(FastPropagation, AnUpdateRevisitsOnlyReaders) {
  constexpr size_t Count = 16384;
  fast::IndexLists Inputs;
  for (size_t I = 0; I < Count; ++I) {
    if (I + 1 < Count)
      Inputs.add(I + 1);
    Inputs.close();
  }
  size_t Visits = 0;
  std::vector<unsigned> Values(Count);
  fast::propagateChanges(Count, Inputs, [&](size_t I) {
    ++Visits;
    if (I + 1 < Count && !Values[I + 1])
      return fast::IndexLists::None;
    ++Values[I];
    return I;
  });
  EXPECT_EQ(Visits, 2 * Count - 1);
  EXPECT_EQ(Values, std::vector<unsigned>(Count, 1));
}

// Wrappers in increasing address order tail-call the next one. The last
// adds its first argument to a word read through the second. Both the
// argument count and the types must propagate back to the first jump.
TEST(FastPropagation, ATailChainKeepsTheFinalArguments) {
  constexpr va_t Base = 0x401000;
  constexpr size_t Steps = 32;
  for (const auto Format : {BinaryFormat::ELF, BinaryFormat::COFF}) {
    SCOPED_TRACE(static_cast<int>(Format));
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Bits = Bitness::Bits64;
    Image.Base = Base - 0x1000;
    std::vector<uint8_t> Code;
    std::vector<std::pair<va_t, std::string>> Entries;
    for (size_t I = 0; I < Steps; ++I) {
      Entries.emplace_back(Base + Code.size(), "hop" + std::to_string(I));
      Code.insert(Code.end(), {0xe9, 11, 0, 0, 0});
      Code.insert(Code.end(), 11, 0xcc);
    }
    Entries.emplace_back(Base + Code.size(), "last");
    const bool Windows = Format == BinaryFormat::COFF;
    if (Windows)
      Code.insert(Code.end(), {0x8b, 0x02, 0x01, 0xc8, 0xc3});
    else
      Code.insert(Code.end(), {0x8b, 0x06, 0x01, 0xf8, 0xc3});
    fasttest::mapBytes(Image, ".text", Base,
                       SegmentFlags::Readable | SegmentFlags::Executable,
                       Code.data(), Code.data() + Code.size());
    fasttest::setFormat(Image, Format);
    const auto Text = fasttest::decompile(Image, Entries);
    for (const auto &[Address, Name] : Entries) {
      SCOPED_TRACE(Address);
      const auto Function = fasttest::functionText(Text, Name);
      const char *Params = Windows ? "(uint32_t rcx, uint32_t *rdx)"
                                   : "(uint32_t rdi, uint32_t *rsi)";
      EXPECT_NE(Function.find(Name + Params), std::string::npos) << Function;
    }
  }
}

} // namespace
