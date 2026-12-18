//===- COFFStackProbe.cpp - Checked PE stack probes ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/COFF/COFFStackProbe.h"

#include "COFFRegistrationEHDetail.h"

#include "neverd/loader/ReadOnlyBytes.h"

#include "llvm/ADT/ArrayRef.h"

#include <algorithm>

namespace neverd::coff_loader {

std::optional<X86AllocatingStackProbeCall>
getCheckedX86AllocatingStackProbeCall(const BinaryImage &Image, va_t CallVA) {
  if (Image.Arch != Arch::X86 || Image.Bits != Bitness::Bits32 ||
      Image.Format != BinaryFormat::COFF || CallVA < 5 ||
      CallVA > UINT32_MAX - 4)
    return std::nullopt;
  const auto Caller = readImmutablePE32CodeBytes(Image, CallVA - 5, 10, {});
  if (!Caller || (*Caller)[0] != 0xb8 || (*Caller)[5] != 0xe8)
    return std::nullopt;
  const uint32_t Allocation = readLE<uint32_t>(Caller->data() + 1);
  if (Allocation > limits::kMaxSourceCallBorrowedBytes)
    return std::nullopt;
  const auto Target = registration_detail::addSignedOffset(
      CallVA + 5, readLE<int32_t>(Caller->data() + 6));
  // Save ECX, clamp the target on subtraction underflow, touch descending
  // pages, restore ECX, exchange ESP and move the original return PC. The
  // conditional edge and backedge are part of this exact physical protocol.
  static constexpr uint8_t Bytes[] = {
      0x51, 0x8d, 0x4c, 0x24, 0x04, 0x2b, 0xc8, 0x1b, 0xc0, 0xf7, 0xd0,
      0x23, 0xc8, 0x8b, 0xc4, 0x25, 0x00, 0xf0, 0xff, 0xff, 0x3b, 0xc8,
      0x72, 0x0a, 0x8b, 0xc1, 0x59, 0x94, 0x8b, 0x00, 0x89, 0x04, 0x24,
      0xc3, 0x2d, 0x00, 0x10, 0x00, 0x00, 0x85, 0x00, 0xeb, 0xe9};
  if (!Target || *Target > UINT32_MAX - (sizeof(Bytes) - 1))
    return std::nullopt;
  const ExceptionAddressRange Helper{*Target, *Target + sizeof(Bytes)};
  const ExceptionAddressRange Prefix{CallVA - 5, CallVA + 5};
  const auto Code =
      readImmutablePE32CodeBytes(Image, *Target, sizeof(Bytes), {});
  if (Helper.overlaps(Prefix) || !Code ||
      !std::equal(std::begin(Bytes), std::end(Bytes), Code->begin()))
    return std::nullopt;
  return X86AllocatingStackProbeCall{Prefix, Helper, CallVA, Allocation};
}

std::optional<ExceptionAddressRange>
getCheckedX64StackProbeHelper(const BinaryImage &Image, va_t Helper) {
  if (Image.Arch != Arch::X64 || Image.Bits != Bitness::Bits64 ||
      Image.Format != BinaryFormat::COFF)
    return std::nullopt;
  // Save RCX/RAX, walk down by 4096 while unsigned RAX exceeds one page,
  // touch the final partial page, and restore both registers. Authenticate
  // both branches, both memory touches and the only return, not a prefix or
  // a symbol spelling. In particular a signed comparison gives no bound.
  static constexpr uint8_t Bytes[] = {
      0x51, 0x50, 0x48, 0x3d, 0x00, 0x10, 0x00, 0x00, 0x48, 0x8d,
      0x4c, 0x24, 0x18, 0x72, 0x19, 0x48, 0x81, 0xe9, 0x00, 0x10,
      0x00, 0x00, 0x48, 0x83, 0x09, 0x00, 0x48, 0x2d, 0x00, 0x10,
      0x00, 0x00, 0x48, 0x3d, 0x00, 0x10, 0x00, 0x00, 0x77, 0xe7,
      0x48, 0x29, 0xc1, 0x48, 0x83, 0x09, 0x00, 0x58, 0x59, 0xc3};
  // The MSVC runtime's probe: save R10/R11 in a frame of its own, take the
  // new top as the caller's stack pointer less RAX, or zero when that
  // subtraction borrows, and leave at once when the top is not below the
  // thread's committed stack limit (the TEB's StackLimit at GS:0x10, the
  // lowest committed address of a running thread's stack, never zero).
  // Otherwise touch every page from that limit down to the top's page, then
  // restore both registers. A borrowed top makes the walk touch page zero,
  // which Windows never maps, so a normal return still bounds RAX by the
  // caller's stack pointer.
  static constexpr uint8_t RuntimeBytes[] = {
      0x48, 0x83, 0xec, 0x10, 0x4c, 0x89, 0x14, 0x24, 0x4c, 0x89, 0x5c, 0x24,
      0x08, 0x4d, 0x33, 0xdb, 0x4c, 0x8d, 0x54, 0x24, 0x18, 0x4c, 0x2b, 0xd0,
      0x4d, 0x0f, 0x42, 0xd3, 0x65, 0x4c, 0x8b, 0x1c, 0x25, 0x10, 0x00, 0x00,
      0x00, 0x4d, 0x3b, 0xd3, 0x73, 0x16, 0x66, 0x41, 0x81, 0xe2, 0x00, 0xf0,
      0x4d, 0x8d, 0x9b, 0x00, 0xf0, 0xff, 0xff, 0x41, 0xc6, 0x03, 0x00, 0x4d,
      0x3b, 0xd3, 0x75, 0xf0, 0x4c, 0x8b, 0x14, 0x24, 0x4c, 0x8b, 0x5c, 0x24,
      0x08, 0x48, 0x83, 0xc4, 0x10, 0xc3};
  // The same probe as a runtime built with MPX branch hints has it: a `bnd`
  // prefix on both branches and the return, which a processor without MPX,
  // or with MPX off, ignores.
  static constexpr uint8_t BoundedRuntimeBytes[] = {
      0x48, 0x83, 0xec, 0x10, 0x4c, 0x89, 0x14, 0x24, 0x4c, 0x89, 0x5c, 0x24,
      0x08, 0x4d, 0x33, 0xdb, 0x4c, 0x8d, 0x54, 0x24, 0x18, 0x4c, 0x2b, 0xd0,
      0x4d, 0x0f, 0x42, 0xd3, 0x65, 0x4c, 0x8b, 0x1c, 0x25, 0x10, 0x00, 0x00,
      0x00, 0x4d, 0x3b, 0xd3, 0xf2, 0x73, 0x17, 0x66, 0x41, 0x81, 0xe2, 0x00,
      0xf0, 0x4d, 0x8d, 0x9b, 0x00, 0xf0, 0xff, 0xff, 0x41, 0xc6, 0x03, 0x00,
      0x4d, 0x3b, 0xd3, 0xf2, 0x75, 0xef, 0x4c, 0x8b, 0x14, 0x24, 0x4c, 0x8b,
      0x5c, 0x24, 0x08, 0x48, 0x83, 0xc4, 0x10, 0xf2, 0xc3};
  // Most helpers a call reaches differ at once. Read the immutable image,
  // with its fixup checks, only for a candidate that begins like a probe.
  constexpr size_t Head = 4;
  const uint8_t *First = Image.readVA(Helper, Head);
  if (!First || (!std::equal(Bytes, Bytes + Head, First) &&
                 !std::equal(RuntimeBytes, RuntimeBytes + Head, First)))
    return std::nullopt;
  const auto Matches = [&](llvm::ArrayRef<uint8_t> Expected)
      -> std::optional<ExceptionAddressRange> {
    if (Helper > InvalidVA - Expected.size())
      return std::nullopt;
    const auto Code = readImmutableCodeBytes(Image, Helper, Expected.size());
    if (!Code || !std::equal(Expected.begin(), Expected.end(), Code->begin()))
      return std::nullopt;
    return ExceptionAddressRange{Helper, Helper + Expected.size()};
  };
  if (auto Range = Matches(Bytes))
    return Range;
  if (auto Range = Matches(RuntimeBytes))
    return Range;
  return Matches(BoundedRuntimeBytes);
}

std::optional<X64StackProbeCall>
getCheckedX64StackProbeCall(const BinaryImage &Image, va_t CallVA) {
  if (Image.Arch != Arch::X64 || Image.Bits != Bitness::Bits64 ||
      Image.Format != BinaryFormat::COFF || CallVA > InvalidVA - 5)
    return std::nullopt;
  const auto Caller = readImmutableCodeBytes(Image, CallVA, 5);
  if (!Caller || (*Caller)[0] != 0xe8)
    return std::nullopt;
  const auto Target = registration_detail::addSignedOffset(
      CallVA + 5, readLE<int32_t>(Caller->data() + 1));
  if (!Target)
    return std::nullopt;
  const auto Helper = getCheckedX64StackProbeHelper(Image, *Target);
  if (!Helper || Helper->overlaps({CallVA, CallVA + 5}))
    return std::nullopt;
  return X64StackProbeCall{*Helper};
}

} // namespace neverd::coff_loader
