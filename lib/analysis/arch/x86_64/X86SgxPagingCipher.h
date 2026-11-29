//===- X86SgxPagingCipher.h - EPC paging domain ----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// AES-128-GCM with a private key unique to an in-process software EPC.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_ANALYSIS_ARCH_X86_64_X86SGXPAGINGCIPHER_H
#define NEVERD_LIB_ANALYSIS_ARCH_X86_64_X86SGXPAGINGCIPHER_H

#include "neverd/translate/X86/X86SgxMemory.h"

namespace neverd::analysis::detail {
class X86SgxPagingCipher final {
public:
  using Page = std::array<uint8_t, translate::X86SgxPage::Size>;
  using Tag = std::array<uint8_t, 16>;
  using Header = std::array<uint8_t, 128>;
  static llvm::Expected<std::shared_ptr<const X86SgxPagingCipher>> create();
  ~X86SgxPagingCipher();
  llvm::Expected<bool> crypt(bool Encrypt, uint64_t Version, const Header &AAD,
                             const Page &Input, Page &Output, Tag &MAC) const;
  X86SgxPagingCipher(const X86SgxPagingCipher &) = delete;
  X86SgxPagingCipher &operator=(const X86SgxPagingCipher &) = delete;

private:
  X86SgxPagingCipher() = default;
  Tag Key{};
};
} // namespace neverd::analysis::detail

#endif // NEVERD_LIB_ANALYSIS_ARCH_X86_64_X86SGXPAGINGCIPHER_H
