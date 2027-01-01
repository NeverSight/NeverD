//===- LLVMCLinkedObjects.h - Image objects named by symbol -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_LIB_BACKEND_C_PASS_LLVMC_LINKEDOBJECTS_H
#define NEVERD_LIB_BACKEND_C_PASS_LLVMC_LINKEDOBJECTS_H

namespace llvm {
class Module;
}

namespace neverd {
struct BinaryImage;
struct CEmitterOptions;
} // namespace neverd

namespace neverd::llvmc {

/// Operates on the source-only clone of a single function's module, which
/// addresses the image as offsets into the loaded image's storage. Each such
/// address computed from literals that lies in an object the program links
/// by its symbol (collectLinkedDataObjects) becomes that offset into a
/// declaration of the symbol, marked a data symbol, which LLVM C declares by
/// the symbol. An address that leaves such an object keeps the storage.
/// \p Opts says where the image's objects are kept (ReadLinkedObjects).
void nameLinkedImageObjects(llvm::Module &Module, const BinaryImage &Image,
                            const CEmitterOptions &Opts);

/// In a whole program's source clone, separate proved ELF object definitions
/// from an external mirror that also contains a runtime resolver.
void defineELFImageObjects(llvm::Module &Module, const BinaryImage &Image);

} // namespace neverd::llvmc

#endif
