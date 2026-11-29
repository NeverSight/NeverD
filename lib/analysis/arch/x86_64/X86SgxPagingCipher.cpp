//===- X86SgxPagingCipher.cpp - Authenticated EPC paging ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Never expose a page decrypted with an invalid tag to the EPC owner.
//===----------------------------------------------------------------------===//

#include "X86SgxPagingCipher.h"

#include "neverd/analysis/arch/x86_64/X86ModeExecution.h"

#include "llvm/Support/Endian.h"

#ifdef NEVERD_SGX_OPENSSL
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#endif

namespace neverd::analysis {
bool X86ModeExecution::supportsAuthenticatedSgxPaging() {
#ifdef NEVERD_SGX_OPENSSL
  return true;
#else
  return false;
#endif
}
} // namespace neverd::analysis

namespace neverd::analysis::detail {
llvm::Expected<std::shared_ptr<const X86SgxPagingCipher>>
X86SgxPagingCipher::create() {
#ifdef NEVERD_SGX_OPENSSL
  auto Result = std::shared_ptr<X86SgxPagingCipher>(new X86SgxPagingCipher);
  if (RAND_priv_bytes(Result->Key.data(), Result->Key.size()) != 1)
    return llvm::createStringError("cannot generate a private EPC paging key");
  return Result;
#else
  return llvm::createStringError(
      "software EPC paging requires an AES-GCM provider");
#endif
}

X86SgxPagingCipher::~X86SgxPagingCipher() {
#ifdef NEVERD_SGX_OPENSSL
  OPENSSL_cleanse(Key.data(), Key.size());
#endif
}

llvm::Expected<bool> X86SgxPagingCipher::crypt(bool Encrypt, uint64_t Version,
                                               const Header &AAD,
                                               const Page &Input, Page &Output,
                                               Tag &MAC) const {
#ifdef NEVERD_SGX_OPENSSL
  using Context =
      std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)>;
  Context C(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
  std::array<uint8_t, 12> Nonce{};
  llvm::support::endian::write64be(Nonce.data(), Version);
  int Count = 0;
  if (!C ||
      EVP_CipherInit_ex(C.get(), EVP_aes_128_gcm(), nullptr, Key.data(),
                        Nonce.data(), Encrypt) != 1 ||
      EVP_CipherUpdate(C.get(), nullptr, &Count, AAD.data(), AAD.size()) != 1 ||
      EVP_CipherUpdate(C.get(), Output.data(), &Count, Input.data(),
                       Input.size()) != 1 ||
      Count != int(Input.size()))
    return llvm::createStringError("AES-GCM could not process an EPC page");
  if (!Encrypt && EVP_CIPHER_CTX_ctrl(C.get(), EVP_CTRL_GCM_SET_TAG, MAC.size(),
                                      MAC.data()) != 1)
    return llvm::createStringError("AES-GCM rejected the tag length");
  Tag Final{};
  if (EVP_CipherFinal_ex(C.get(), Final.data(), &Count) != 1) {
    OPENSSL_cleanse(Output.data(), Output.size());
    if (!Encrypt)
      return false;
    return llvm::createStringError("AES-GCM could not finish an EPC page");
  }
  if (Count || (Encrypt && EVP_CIPHER_CTX_ctrl(C.get(), EVP_CTRL_GCM_GET_TAG,
                                               MAC.size(), MAC.data()) != 1))
    return llvm::createStringError("AES-GCM returned an invalid EPC result");
  return true;
#else
  return llvm::createStringError(
      "software EPC paging requires an AES-GCM provider");
#endif
}
} // namespace neverd::analysis::detail
