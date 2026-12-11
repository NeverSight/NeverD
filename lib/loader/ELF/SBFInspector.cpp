//===- SBFInspector.cpp - Original and resolved SBF coordinates ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
//
// \file
// Report the selected Solana ELF profile using the loader's raw coordinates
// and its resolved executable image.
//
//===----------------------------------------------------------------------===//

#include "../../object/ObjectInspectorInternal.h"
#include "../../sbf/analysis/SBFInstructionValidation.h"

#include "neverd/loader/ELF/SBFELFLoader.h"
#include "neverd/sbf/image/SBFProgramImage.h"
#include "neverd/sbf/image/SBFRelocations.h"
#include "neverd/sbf/runtime/SBFOpcodes.h"
#include "neverd/support/SHA256.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Errc.h"

using namespace llvm;
namespace neverd::object {

Error inspectSBF(MemoryBufferRef ELF, const json::Object &Request,
                 Report &Out) {
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  auto Raw = arrayRefFromStringRef(ELF.getBuffer());
  Image.Raw.assign(Raw.begin(), Raw.end());
  auto Admitted = loadSBFELF(Image);
  if (!Admitted)
    return Admitted.takeError();
  if (!*Admitted)
    return createStringError(errc::invalid_argument, "Expected SBF ELF");
  const auto &Metadata = *Image.SBF;
  const auto Version = sbf::versionName(Metadata.Version);
  if (auto Selected = Request.getString("profile");
      Selected && *Selected != Version)
    return createStringError(
        errc::invalid_argument,
        "Selected SBF profile differs from the loader's ELF version");

  Out.SBFLayout = Metadata.Version == sbf::Version::V0;
  if (auto Err = inspectELF64LE(ELF.getBuffer(), Out))
    return Err;
  Out.Summary["format"] = "sbf";
  Out.Summary["container"] = "elf";
  Out.Summary["architecture"] = "sbf";
  Out.Summary["profile"] = Version;
  Out.Summary["file_kind"] = "program";
  Out.Summary["layout"] =
      Metadata.StrictLayout ? "strict_program_headers" : "legacy_sections";
  Out.Summary["entry_vm"] = hex(Image.Entry);
  Out.tables({{"vm_regions", "SBF VM Regions"},
              {"instructions", "SBF Instructions"},
              {"sbf_relocations", "SBF Loader Relocations"}});

  if (Out.wants("vm_regions")) {
    size_t Index = 0;
    for (const auto &Region : Image.Segments) {
      if (Out.stopped())
        break;
      Field Row{"sbf.region." + std::to_string(Index++), Region.Name,
                hex(Region.Size), "Loader-authoritative VM range"};
      Out.target(Row, Coordinate::VM, Region.VA, Region.Size);
      Out.storage(Row, Region.FileOff, Region.FileSz);
      if (!Region.FileSz && Region.Size)
        Row.Status = "memory_only";
      Out.add(std::move(Row));
    }
  }
  if (Out.wants("sbf_relocations")) {
    for (const auto &Entry : Image.Relocations) {
      if (Out.stopped())
        break;
      const auto &Record = *Entry.ELF;
      const uint64_t At = Record.TableFileOffset + Record.Ordinal * 16;
      const auto *Type = sbf::getRelocationInfo(Entry.Type);
      Field Row{"sbf.relocation." + hex(At),
                Type ? Type->Name.str() : "Unknown", hex(Record.RawOffset),
                "Encoded relocation site and the mapped location selected by "
                "the loader"};
      Row.Encoding = Out.fileSpan(At, 16);
      Row.ByteOrder = "little";
      Out.target(Row, Coordinate::VM, Entry.Address, 1);
      Out.add(std::move(Row));
    }
  }
  if (Out.stopped())
    return Error::success();

  const bool Verify = Request.getBoolean("verify_sbf_layout") == true;
  if (!Verify && !Out.wants("instructions"))
    return Error::success();
  auto Program = sbf::buildProgramImage(Image, Metadata);
  if (!Program) {
    if (Verify)
      return Program.takeError();
    Out.diagnostic("sbf.vm_image_unavailable", toString(Program.takeError()));
    return Error::success();
  }
  const auto Text = Program->text();
  if (Verify) {
    json::Array Regions, Relocs, Functions;
    for (const auto &Region : Program->regions()) {
      if (Out.stopped())
        return Error::success();
      Regions.push_back(json::Object{
          {"vm", hex(Region.Address)},
          {"kind", unsigned(Region.Kind)},
          {"size", hex(Region.Bytes.size())},
          {"sha256", toHex(sha256(Region.Bytes), /*LowerCase=*/true)}});
    }
    for (const auto &Entry : Image.Relocations)
      Relocs.push_back(json::Array{Entry.Address, Entry.Type, Entry.SymbolIndex,
                                   Entry.ELF->RawOffset, Entry.ELF->RawInfo});
    for (const auto &Function : Program->functions())
      Functions.push_back(
          json::Array{Function.Key, Function.TargetSlot, Function.Name});
    Out.Summary["sbf_invariants"] =
        json::Object{{"entry_slot", Program->entrySlot()},
                     {"text_va", hex(Program->textAddress())},
                     {"regions", std::move(Regions)},
                     {"relocations", std::move(Relocs)},
                     {"functions", std::move(Functions)}};
  }
  if (!Out.wants("instructions"))
    return Error::success();
  for (size_t At = 0; At + sbf::kInstructionSize <= Text.size();) {
    if (Out.stopped())
      break;
    const auto OpcodeByte = Text[At + sbf::kOpcodeOffset];
    const auto *Opcode = sbf::getOpcodeInfo(OpcodeByte, Metadata.Version);
    const auto Slot = At / sbf::kInstructionSize;
    const auto Registers = Text[At + sbf::kRegisterByteOffset];
    using namespace llvm::support::endian;
    const auto Validation = sbf::validation_detail::validateInstruction(
        Text, Metadata.Version,
        {Slot, OpcodeByte, uint8_t(Registers & sbf::kRegisterEncodingMask),
         uint8_t(Registers >> sbf::kRegisterEncodingBits),
         int16_t(read16le(Text.data() + At + sbf::kBranchOffsetOffset)),
         int32_t(read32le(Text.data() + At + sbf::kImmediateOffset)), Opcode});
    const size_t Slots =
        Validation.HasLDDWContinuation ? sbf::kLDDWSlotCount : 1;
    const size_t Width = Slots * sbf::kInstructionSize;
    Field Row{"sbf.slot." + std::to_string(Slot),
              Opcode ? Opcode->Mnemonic.str() : "Unknown opcode", hex(Slot),
              "Resolved VM instruction"};
    if (At + Width <= Metadata.TextFile.Size)
      Row.Encoding = Out.fileSpan(Metadata.TextFile.Offset + At, Width);
    Row.ByteOrder = "little";
    if (!Opcode)
      Row.Status = "unsupported_encoding";
    else if (!Validation.valid())
      Row.Status = "malformed";
    Row.Evidence["resolved_bytes"] =
        toHex(Text.slice(At, Width), /*LowerCase=*/true);
    Out.target(Row, Coordinate::PC, Slot, Slots);
    Out.target(Row, Coordinate::VM, Program->textAddress() + At, Width);
    Out.add(std::move(Row));
    At += Width;
  }
  return Error::success();
}

} // namespace neverd::object
