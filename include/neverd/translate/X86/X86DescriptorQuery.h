//===- X86DescriptorQuery.h - Paged table queries ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read-only selector visibility and descriptor values over owned paged RAM.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TRANSLATE_X86_X86DESCRIPTORQUERY_H
#define NEVERD_TRANSLATE_X86_X86DESCRIPTORQUERY_H

#include "neverd/translate/X86/X86PagedMemory.h"

#include "llvm/Support/Error.h"

#include <cstdint>

namespace neverd::translate {

enum class X86DescriptorQuery { AccessRights, Limit, Read, Write };

struct X86DescriptorQueryResult : X86MemoryAccessResult {
  uint32_t Value = 0;
  bool Visible = false;
};

struct X86QueryTables {
  uint64_t GDTRBase, LDTRBase;
  uint32_t GDTRLimit, LDTRLimit;
  uint8_t CPL;
  bool UnusableLDTR, Wrap32;
};

llvm::Expected<X86DescriptorQueryResult>
queryX86Descriptor(const X86QueryTables &State,
                      X86PagedMemory &Memory, X86DescriptorQuery Query,
                      uint16_t Selector);

} // namespace neverd::translate

#endif // NEVERD_TRANSLATE_X86_X86DESCRIPTORQUERY_H
