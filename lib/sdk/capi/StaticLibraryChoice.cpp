//===- StaticLibraryChoice.cpp - The member a CLI function names ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "StaticLibraryChoice.h"

#include "neverd/loader/Archive/StaticLibrary.h"

#include "llvm/Object/Archive.h"
#include "llvm/Support/MemoryBuffer.h"

std::string neverd::sdk::staticLibraryMemberDefining(const char *Path,
                                                     const char *Function) {
  if (!Path || !Function || !*Function)
    return {};
  auto File = llvm::MemoryBuffer::getFile(Path, /*IsText=*/false,
                                          /*RequiresNullTerminator=*/false);
  if (!File || !archive::hasArchiveMagic((*File)->getBuffer()))
    return {};
  auto Library = llvm::object::Archive::create((*File)->getMemBufferRef());
  if (!Library) {
    llvm::consumeError(Library.takeError());
    return {};
  }
  auto Members = archive::listMembers(**Library);
  if (!Members) {
    llvm::consumeError(Members.takeError());
    return {};
  }
  // A library of one object reads it unasked.
  auto Only = archive::soleObject(*Members);
  if (Only)
    return {};
  llvm::consumeError(Only.takeError());
  auto Defining = archive::memberDefining(**Library, *Members, Function);
  if (!Defining) {
    llvm::consumeError(Defining.takeError());
    return {};
  }
  return *Defining ? (*Defining)->Key : std::string();
}
