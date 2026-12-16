//===- COFFArm64RegisterLeaf.h - Native parent-register leaf ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// An ARM64 unwind record can describe a separate leaf without identifying
/// the owning scope. Preserve its register ABI without inventing a parameter.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_LIB_BACKEND_C_COFFARM64REGISTERLEAF_H
#define NEVERD_LIB_BACKEND_C_COFFARM64REGISTERLEAF_H

#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <optional>
#include <string>

namespace neverd::c_stub {

struct COFFArm64RegisterLeaf {
  unsigned Reg;

  std::string write(llvm::raw_ostream &OS, llvm::StringRef Name) const {
    const std::string Decl = "void " + Name.str() + "(void)";
    OS << "#if !defined(__clang__) || !defined(_WIN32) || "
          "!defined(__aarch64__)\n"
          "#error \"register leaf requires Clang for Windows ARM64\"\n"
          "#endif\n"
          "__attribute__((naked)) "
       << Decl
       << " {\n"
          "    __asm__ volatile (\n"
          "        \".seh_proc "
       << Name
       << "\\n\"\n"
          "        \"stp x29, x30, [sp, #-16]!\\n\"\n"
          "        \".seh_save_fplr_x 16\\n\"\n"
          "        \".seh_endprologue\\n\"\n"
          "        \"ldr w8, [x"
       << Reg
       << "]\\n\"\n"
          "        \"add w8, w8, #2\\n\"\n"
          "        \"str w8, [x"
       << Reg
       << "]\\n\"\n"
          "        \".seh_startepilogue\\n\"\n"
          "        \"ldp x29, x30, [sp], #16\\n\"\n"
          "        \".seh_save_fplr_x 16\\n\"\n"
          "        \".seh_endepilogue\\n\"\n"
          "        \"ret\\n\"\n"
          "        \"svc #3\\n\"\n"
          "        \".seh_endproc\\n\");\n}\n";
    return Decl;
  }
};

// The extra instruction after RET is inside the runtime-function extent.
// Keeping it also keeps the original unpacked epilogue offset and length.
inline std::optional<COFFArm64RegisterLeaf>
coffArm64RegisterLeaf(const BinaryImage &Image, va_t Entry) {
  if (Image.Arch != Arch::AArch64 || Image.Format != BinaryFormat::COFF ||
      Image.Bits != Bitness::Bits64 || Image.IsRelocatable ||
      !Image.BytePatchRanges.empty() ||
      !Image.isFunctionEntryCandidateAt(Entry))
    return std::nullopt;
  const auto *F = Image.ExceptionMetadata.findFunctionEntry(Entry);
  constexpr uint8_t Unwind[] = {7, 0, 0x40, 8,    4,    0,
                                0, 0, 0x81, 0xe4, 0xe3, 0xe3};
  if (!F || F->Kind != RuntimeFunctionKind::Primary ||
      F->Encoding != ExceptionEncoding::ARM64Unpacked ||
      F->CodeRange.Begin != Entry || F->CodeRange.size() != 28 ||
      (F->FunctionEntry && F->FunctionEntry != Entry) ||
      !F->describesUnwindOnly() || !F->FragmentRanges.empty() ||
      !F->UnwindInfoVA || !Image.hasExecutableCodeOwnerRange(Entry, 28))
    return std::nullopt;
  const auto *Bytes = Image.readVA(Entry, 28);
  const auto *Info = Image.readVA(F->UnwindInfoVA, sizeof(Unwind));
  const auto *Text = Image.getSegmentFor(Entry);
  if (!Bytes || !Text || Text->isWritable() || !Info ||
      llvm::ArrayRef(Info, sizeof(Unwind)) != llvm::ArrayRef(Unwind))
    return std::nullopt;
  for (unsigned Reg : {25u, 27u}) {
    const auto Address = static_cast<uint8_t>(Reg << 5);
    const uint8_t Code[] = {0xfd,
                            0x7b,
                            0xbf,
                            0xa9,
                            static_cast<uint8_t>(Address | 8),
                            3,
                            0x40,
                            0xb9,
                            8,
                            9,
                            0,
                            0x11,
                            static_cast<uint8_t>(Address | 8),
                            3,
                            0,
                            0xb9,
                            0xfd,
                            0x7b,
                            0xc1,
                            0xa8,
                            0xc0,
                            3,
                            0x5f,
                            0xd6,
                            0x61,
                            0,
                            0,
                            0xd4};
    if (llvm::ArrayRef(Bytes, sizeof(Code)) != llvm::ArrayRef(Code))
      continue;
    for (const auto &Owner : Image.ExceptionMetadata.Functions)
      if (Owner.SEH)
        for (const auto &Scope : Owner.SEH->Scopes)
          if (Scope.FilterOrFinallyVA == Entry || Scope.HandlerVA == Entry)
            return std::nullopt;
    return COFFArm64RegisterLeaf{Reg};
  }
  return std::nullopt;
}
} // namespace neverd::c_stub
#endif
