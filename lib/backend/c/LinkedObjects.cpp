//===- LinkedObjects.cpp - Objects a function's C names by symbol --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "LinkedObjects.h"

#include "neverd/libc/LibCNames.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/SymbolDecoration.h"

namespace neverd {

const LinkedObjectMap &linkedObjects(const BinaryImage &Image,
                                     const CEmitterOptions &Opts,
                                     std::optional<LinkedObjectMap> &Own) {
  if (Opts.ReadLinkedObjects)
    return Opts.ReadLinkedObjects();
  if (!Own)
    Own.emplace(collectLinkedDataObjects(Image));
  return *Own;
}

const LinkedObjectMap::value_type *
linkedObjectHolding(const BinaryImage &Image, const LinkedObjectMap &Objects,
                    va_t Addr) {
  for (auto It = Objects.upper_bound(Addr); It != Objects.begin();) {
    --It;
    if (libc::headerOfDataObject(
            cNameOfSymbol(It->second.Name, Image.Format, Image.Arch)))
      continue;
    return Addr - It->first < It->second.Bytes ? &*It : nullptr;
  }
  return nullptr;
}

} // namespace neverd
