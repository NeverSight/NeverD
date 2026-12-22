//===- ELFXtensaProfile.cpp - Xtensa ABI of an ELF image ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Which ABI an Xtensa image's code follows. The assembler records it in
/// the `.xtensa.info` section: `ABI=0` for the windowed ABI, whose calls
/// rotate the register window, `ABI=1` for CALL0. Without that record the
/// code says it: every function the windowed ABI calls starts with
/// `entry`, and CALL0 code has none.
///
//===----------------------------------------------------------------------===//

#include "ELFIntegerProfile.h"

#include "llvm/ADT/StringExtras.h"

namespace neverd::elf_loader {
namespace {
/// The first byte of `entry as, imm`: op0 6, n 3, m 0.
constexpr uint8_t EntryFirstByte = 0x36;
constexpr unsigned WindowedABI = 0, Call0ABI = 1;
} // namespace

llvm::Expected<Arch> xtensaABI(std::optional<llvm::StringRef> Info,
                               llvm::ArrayRef<uint8_t> FunctionFirstBytes) {
  std::optional<Arch> Recorded;
  // Lines of NAME=VALUE, the descriptor of a note or the whole section.
  for (llvm::StringRef Rest = Info.value_or(""); !Rest.empty();) {
    const size_t End = Rest.find_first_of(llvm::StringRef("\n\0", 2));
    llvm::StringRef Line = Rest.take_front(End).trim(" \t\r");
    Rest = End == llvm::StringRef::npos ? llvm::StringRef()
                                        : Rest.drop_front(End + 1);
    unsigned Number = 0;
    // L32R of absolute literals reads them through LITBASE, which nothing
    // in the image says.
    if (Line.consume_front("USE_ABSOLUTE_LITERALS=") &&
        (Line.getAsInteger(10, Number) || Number != 0))
      return llvm::createStringError(
          "elf: unsupported Xtensa absolute literals");
    if (!Line.consume_front("ABI="))
      continue;
    if (Line.getAsInteger(10, Number) ||
        (Number != WindowedABI && Number != Call0ABI))
      return llvm::createStringError("elf: unsupported Xtensa ABI");
    Recorded = Number == WindowedABI ? Arch::XTENSA : Arch::XTENSACALL0;
  }
  if (Recorded)
    return *Recorded;
  if (FunctionFirstBytes.empty())
    return Arch::XTENSA;
  return llvm::is_contained(FunctionFirstBytes, EntryFirstByte)
             ? Arch::XTENSA
             : Arch::XTENSACALL0;
}
} // namespace neverd::elf_loader
