//===- NeverDCAPICSupport.cpp - NeverD's C support library C ABI ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Hand out the C support library's files, embedded by
/// cmake/NeverDEmbedBytes.cmake from resources/c-support.
//===----------------------------------------------------------------------===//

#include "neverd/sdk/NeverDCAPICSupport.h"

#include "SessionImpl.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringRef.h"

#include <string>

namespace {

constexpr unsigned char InterfaceData[] = {
#include "neverd_eh.h.inc"
};
constexpr unsigned char PersonalityData[] = {
#include "neverd_eh_itanium.cpp.inc"
};
constexpr unsigned char X86_64Data[] = {
#include "neverd_eh_x86_64.S.inc"
};
constexpr unsigned char AArch64Data[] = {
#include "neverd_eh_aarch64.S.inc"
};
constexpr unsigned char I386Data[] = {
#include "neverd_eh_i386.S.inc"
};
constexpr unsigned char ArmData[] = {
#include "neverd_eh_arm.S.inc"
};
constexpr unsigned char MinGWData[] = {
#include "neverd_eh_mingw_x86_64.S.inc"
};
constexpr unsigned char MsvcInterfaceData[] = {
#include "neverd_eh_msvc.h.inc"
};
constexpr unsigned char MsvcFrameData[] = {
#include "neverd_eh_msvc.c.inc"
};
constexpr unsigned char MsvcArmData[] = {
#include "neverd_eh_msvc_arm.S.inc"
};
constexpr unsigned char MsvcAArch64Data[] = {
#include "neverd_eh_msvc_aarch64.S.inc"
};
constexpr unsigned char MsvcX86_64Data[] = {
#include "neverd_eh_msvc_x86_64.S.inc"
};
constexpr unsigned char GoInterfaceData[] = {
#include "neverd_go.h.inc"
};
constexpr unsigned char GoRuntimeData[] = {
#include "neverd_go.c.inc"
};
constexpr unsigned char AbiInterfaceData[] = {
#include "neverd_abi.h.inc"
};
constexpr unsigned char AbiAArch64Data[] = {
#include "neverd_abi_aarch64.S.inc"
};

template <size_t N> llvm::StringRef bytes(const unsigned char (&Data)[N]) {
  return llvm::StringRef(reinterpret_cast<const char *>(Data), N);
}

struct SupportFile {
  llvm::StringLiteral Name;
  llvm::StringRef Text;
};

} // namespace

const char *neverd_c_support_file(const char *Name) {
  if (!Name)
    return nullptr;
  static const SupportFile Files[] = {
      {"neverd_eh.h", bytes(InterfaceData)},
      {"neverd_eh_itanium.cpp", bytes(PersonalityData)},
      {"neverd_eh_x86_64.S", bytes(X86_64Data)},
      {"neverd_eh_aarch64.S", bytes(AArch64Data)},
      {"neverd_eh_i386.S", bytes(I386Data)},
      {"neverd_eh_arm.S", bytes(ArmData)},
      {"neverd_eh_mingw_x86_64.S", bytes(MinGWData)},
      {"neverd_eh_msvc.h", bytes(MsvcInterfaceData)},
      {"neverd_eh_msvc.c", bytes(MsvcFrameData)},
      {"neverd_eh_msvc_arm.S", bytes(MsvcArmData)},
      {"neverd_eh_msvc_aarch64.S", bytes(MsvcAArch64Data)},
      {"neverd_eh_msvc_x86_64.S", bytes(MsvcX86_64Data)},
      {"neverd_go.h", bytes(GoInterfaceData)},
      {"neverd_go.c", bytes(GoRuntimeData)},
      {"neverd_abi.h", bytes(AbiInterfaceData)},
      {"neverd_abi_aarch64.S", bytes(AbiAArch64Data)},
  };
  const auto *File = llvm::find_if(
      Files, [&](const SupportFile &F) { return F.Name == Name; });
  if (File == std::end(Files))
    return nullptr;
  return neverd::sdk::dupStr(File->Text.str());
}
