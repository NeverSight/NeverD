//===- SourceDefinitionNotes.h - Refused C definitions ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SDK_CAPI_SOURCEDEFINITIONNOTES_H
#define NEVERD_SDK_CAPI_SOURCEDEFINITIONNOTES_H

#include "neverd/backend/c/CEmitterOptions.h"
#include "neverd/ir/low/GoCallContract.h"
#include "neverd/sdk/SupportNote.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"

#include <set>
#include <string>
#include <vector>

namespace neverd::sdk {

/// Identify a function omitted from a source unit and the reason it was
/// refused.
inline std::string notDecompiledNote(llvm::StringRef Name, va_t Entry,
                                     llvm::StringRef Reason) {
  // Neither a name nor a reason, which may quote one, can end the comment
  // it stands in.
  auto Commented = [](std::string Text) {
    for (size_t At = Text.find("*/"); At != std::string::npos;
         At = Text.find("*/", At))
      Text.replace(At, 2, "* /");
    return Text;
  };
  return "/* neverd.not-decompiled: " + Commented(Name.str()) + " at 0x" +
         llvm::utohexstr(Entry) + ": " + Commented(Reason.str()) + " */\n";
}

/// Render the C writer's refusals in unit order.
inline std::string refusedDefinitionNotes(
    const std::vector<CEmitterOptions::RefusedDefinition> &Refused) {
  std::string Notes;
  for (const auto &Definition : Refused)
    Notes += notDecompiledNote(
        Definition.Name.empty() ? "sub_" + llvm::utohexstr(Definition.Entry)
                                : Definition.Name,
        Definition.Entry, "c-emission-failed; " + Definition.Reason);
  return Notes.empty() ? Notes : Notes + "\n";
}

/// The note naming the files of NeverD's C support library that the text's
/// code calls into (CEmitterOptions::SupportFiles), which a program built
/// from the text links with too; empty when it calls none.
inline std::string supportNote(const std::set<std::string> &Files) {
  if (Files.empty())
    return {};
  std::string Note(SupportNoteMarker);
  for (const std::string &File : Files)
    Note += " " + File;
  Note += " (NeverD's C support library, resources/c-support: ";
  // AArch64 result storage in X8 (neverd_abi.h) is passed by assembly that
  // a build for another target leaves empty.
  const std::string Machine =
      Files.count("neverd_abi_aarch64.S")
          ? "; assemble neverd_abi_aarch64.S with this C, which calls it "
            "where the C is built for AArch64"
          : "";
  if (Files.count("neverd_go.c") && !Files.count("neverd_eh_itanium.cpp") &&
      !Files.count("neverd_eh_msvc.c"))
    return Note +
           "build neverd_go.c and this C with C11, and with POSIX "
           "threads where the system has them" +
           Machine + ") */\n";
  if (Files.count("neverd_eh_msvc_arm.S"))
    return Note +
           "build neverd_eh_msvc.c, neverd_eh_msvc_arm.S and this C "
           "with clang for Thumb Windows, and link with the Microsoft "
           "C++ runtime" +
           Machine + ") */\n";
  if (Files.count("neverd_eh_msvc_aarch64.S"))
    return Note +
           "build neverd_eh_msvc.c, neverd_eh_msvc_aarch64.S and this C "
           "with clang for ARM64 Windows, and link with the Microsoft "
           "C++ runtime" +
           Machine + ") */\n";
  if (Files.count("neverd_eh_msvc.c"))
    return Note +
           "build neverd_eh_msvc.c, neverd_eh_msvc_x86_64.S and this C "
           "with clang for x64 Windows, and link with the Microsoft "
           "C++ runtime" +
           Machine + ") */\n";
  if (Files.count("neverd_eh_itanium.cpp") || Machine.empty())
    return Note +
           "build neverd_eh_itanium.cpp against the program's C++ "
           "runtime, and this C with unwind tables" +
           Machine + ") */\n";
  return Note + Machine.substr(2) + ") */\n";
}

/// The note saying how the text's definitions are called where that is not
/// how the original's own callers call them: a Go function's C takes the
/// platform's C calling convention, where Go code calls the original by Go's
/// register ABI (or ABI0 for assembly), so a native Go caller needs a wrapper.
/// Empty when none of \p Entries is Go code.
inline std::string callableNote(const BinaryImage &Img,
                                llvm::ArrayRef<va_t> Entries) {
  if (llvm::none_of(Entries, [&](va_t Entry) { return isGoCode(Img, Entry); }))
    return {};
  return "/* neverd.callable: c (the Go functions here take the platform's C "
         "calling convention, where Go code calls the originals by Go's own "
         "ABI: a native Go caller needs a wrapper, which this text does not "
         "hold) */\n";
}

} // namespace neverd::sdk

#endif
