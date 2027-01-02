//===- LinuxBootFixture.h - x86 Linux setup header ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_UNITTESTS_LOADER_LINUXBOOTFIXTURE_H
#define NEVERD_UNITTESTS_LOADER_LINUXBOOTFIXTURE_H

#include "../web/NativeFixture.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/CRC.h"

#include <string>

namespace neverd::linux_test {

inline std::string bzImage(llvm::StringRef Payload, bool Wide = true) {
  using web::test::nativePut;
  std::string Out(5 * 512 + 32, 0);
  nativePut(Out, 0x1fe, 0xaa55, 2);
  Out.replace(0x202, 4, "HdrS");
  nativePut(Out, 0x206, 0x20c, 2);
  Out[0x211] = 1;
  Out[0x236] = Wide;
  nativePut(Out, 0x248, 32, 4);
  nativePut(Out, 0x24c, Payload.size(), 4);
  nativePut(Out, 0x1f4, (32 + Payload.size() + 15) / 16, 4);
  Out += Payload.str();
  Out.resize((Out.size() + 15) & ~size_t(15));
  return Out;
}

// A stored deflate block lets the marker text occur literally within the
// member, independently of the loader's gzip implementation.
inline std::string embeddedConfig(llvm::StringRef Text) {
  using web::test::nativePut;
  auto Member = llvm::fromHex("1f8b08000000000000ff0100000000");
  nativePut(Member, 11, Text.size(), 2);
  nativePut(Member, 13, ~Text.size(), 2);
  Member.append(Text.str());
  Member.resize(Member.size() + 8);
  nativePut(Member, Member.size() - 8,
            llvm::crc32(llvm::arrayRefFromStringRef(Text)), 4);
  nativePut(Member, Member.size() - 4, Text.size(), 4);
  return "IKCFG_ST" + Member + "IKCFG_ED";
}

} // namespace neverd::linux_test

#endif // NEVERD_UNITTESTS_LOADER_LINUXBOOTFIXTURE_H
