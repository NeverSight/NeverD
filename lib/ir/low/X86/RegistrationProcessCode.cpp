//===- RegistrationProcessCode.cpp - Immutable PE32 instructions ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Bind each instruction and its absolute operands to immutable image bytes.
//===----------------------------------------------------------------------===//

#include "RegistrationProcessCode.h"

#include "RegistrationABIPrivate.h"

#include "neverd/Limits.h"
#include "neverd/support/ISAEncoding.h"

namespace neverd::registration_state {
RegistrationProcessCode::RegistrationProcessCode(const BinaryImage &Image,
                                                 size_t &Work)
    : Image(Image), Work(Work),
      Bytes(Image, Work, limits::kMaxRegistrationEHStateWork) {}

bool RegistrationProcessCode::init() {
  if (Image.Arch != Arch::X86 || Image.Bits != Bitness::Bits32 ||
      Image.Format != BinaryFormat::COFF || Image.IsRelocatable ||
      !Dec.init(Image))
    return false;
  Dec.setStrict(true);
  return true;
}

std::optional<InstructionRelocations>
RegistrationProcessCode::read(va_t PC, DecodedInsn &Insn) {
  if (PC > UINT32_MAX || !registration_abi::chargeCalleeWork(Work, 1))
    return std::nullopt;
  if (!LastSegment || PC < LastSegment->VA ||
      PC - LastSegment->VA >= LastSegment->Data.size()) {
    if (!registration_abi::chargeCalleeWork(Work, Image.Segments.size() +
                                                      Image.Sections.size()))
      return std::nullopt;
    LastSegment = Image.getSegmentFor(PC);
  }
  const auto *Segment = LastSegment;
  if (!Segment || !Segment->isExecutable() || PC < Segment->VA ||
      PC - Segment->VA >= Segment->Data.size())
    return std::nullopt;
  const auto Span = llvm::ArrayRef(Segment->Data).drop_front(PC - Segment->VA);
  if (!Dec.decodeOne(Span.data(),
                     std::min(Span.size(), x86::kMaxInstructionLen), PC,
                     Insn) ||
      !Insn.Raw || !Insn.Raw->detail || !Insn.Size ||
      PC > UINT32_MAX - Insn.Size)
    return std::nullopt;
  auto Relocs = instructionRelocations(Image, Insn);
  std::vector<va_t> Fields;
  for (const auto &Operand : Relocs.Addresses) {
    if (Operand.Width != 4 || Operand.PCRelativeFromInstructionEnd ||
        !isExactAddressProvenance(Operand.Provenance))
      return std::nullopt;
    Fields.push_back(Operand.FieldVA);
  }
  if (!Bytes.read(PC, Insn.Size, Fields, true))
    return std::nullopt;
  return Relocs;
}
} // namespace neverd::registration_state
