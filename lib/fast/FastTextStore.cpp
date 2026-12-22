//===- FastTextStore.cpp - Function texts kept until written --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "FastTextStore.h"

#include "llvm/ADT/SmallString.h"
#include "llvm/Support/Path.h"

#if defined(__linux__)
#include <sys/vfs.h>
#endif

using namespace neverd::fast;

namespace {

/// Whether the file \p FD is open on lies in memory: tmpfs and ramfs keep
/// their files in the memory they would spare.
bool inMemory(int FD) {
#if defined(__linux__)
  struct statfs Info;
  if (fstatfs(FD, &Info) != 0)
    return true;
  constexpr unsigned long TmpfsMagic = 0x01021994UL;
  constexpr unsigned long RamfsMagic = 0x858458f6UL;
  const auto Type = static_cast<unsigned long>(Info.f_type);
  return Type == TmpfsMagic || Type == RamfsMagic;
#else
  (void)FD;
  return false;
#endif
}

} // namespace

TextStore::TextStore(size_t Count, size_t Bound, size_t Buffer)
    : Places(Count), Held(Count), Bound(Bound), BufferBytes(Buffer) {}

TextStore::~TextStore() {
  if (Out) {
    // A failed write was answered where it happened.
    Out->clear_error();
    Out.reset();
  }
  if (File)
    llvm::consumeError(File->discard());
}

bool TextStore::open() {
  // The system's temporary directory, then, where that one is in memory,
  // the persistent one, which LLVM does not tell apart on glibc.
  llvm::SmallString<128> Temporary;
  llvm::sys::path::system_temp_directory(/*ErasedOnReboot=*/true, Temporary);
  for (const llvm::StringRef Directory :
       {llvm::StringRef(Temporary), llvm::StringRef("/var/tmp")}) {
    llvm::SmallString<128> Model(Directory);
    llvm::sys::path::append(Model, "neverd-fast-%%%%%%%%.txt");
    llvm::Expected<llvm::sys::fs::TempFile> Made =
        llvm::sys::fs::TempFile::create(Model);
    if (!Made) {
      llvm::consumeError(Made.takeError());
      continue;
    }
    if (inMemory(Made->FD)) {
      llvm::consumeError(Made->discard());
      continue;
    }
    File.emplace(std::move(*Made));
    Out = std::make_unique<llvm::raw_fd_ostream>(File->FD,
                                                 /*shouldClose=*/false,
                                                 /*unbuffered=*/true);
    return true;
  }
  return false;
}

bool TextStore::append(llvm::StringRef Bytes) {
  Out->write(Bytes.data(), Bytes.size());
  if (!Out->has_error())
    return true;
  Out->clear_error();
  return false;
}

void TextStore::flush() {
  if (Gathered.empty())
    return;
  const bool Written = !Unusable && (File || open()) && append(Gathered);
  // A text gathered before its function was written again is no longer
  // where its function's place says.
  const auto Moved = [&](const Place &At, uint64_t Offset) {
    return At.Where == Kind::Gathered && At.Offset == Offset;
  };
  if (Written) {
    for (const auto &[I, Offset] : GatheredOf)
      if (Moved(Places[I], Offset))
        Places[I] = {Kind::File, 0, End + Offset, Places[I].Size};
    End += Gathered.size();
    Gathered.clear();
  } else {
    // Memory keeps what the file did not take, and every later text.
    Unusable = true;
    const auto Buffer = static_cast<uint32_t>(Retained.size());
    for (const auto &[I, Offset] : GatheredOf)
      if (Moved(Places[I], Offset))
        Places[I] = {Kind::Retained, Buffer, Offset, Places[I].Size};
    Retained.push_back(std::move(Gathered));
    Gathered = std::string();
  }
  GatheredOf.clear();
}

void TextStore::keep(size_t I, std::string &Text) {
  std::lock_guard<std::mutex> Hold(Lock);
  // A text written again replaces the one before it, wherever that is.
  Places[I] = Place();
  HeldBytes -= Held[I];
  Held[I] = 0;
  if (Text.empty())
    return;
  if (Unusable || HeldBytes + Text.size() <= Bound) {
    Held[I] = Text.size();
    HeldBytes += Text.size();
    return;
  }
  Places[I] = {Kind::Gathered, 0, Gathered.size(), Text.size()};
  GatheredOf.emplace_back(I, Gathered.size());
  Gathered += Text;
  std::string().swap(Text);
  if (Gathered.size() >= BufferBytes)
    flush();
}

llvm::Error TextStore::write(size_t I, const std::string &Kept,
                             llvm::raw_ostream &OS) {
  const Place &At = Places[I];
  switch (At.Where) {
  case Kind::Memory:
    OS << Kept;
    return llvm::Error::success();
  case Kind::Gathered:
    OS << llvm::StringRef(Gathered).substr(At.Offset, At.Size);
    return llvm::Error::success();
  case Kind::Retained:
    OS << llvm::StringRef(Retained[At.Buffer]).substr(At.Offset, At.Size);
    return llvm::Error::success();
  case Kind::File:
    break;
  }
  Scratch.resize(At.Size);
  size_t Done = 0;
  while (Done < At.Size) {
    llvm::Expected<size_t> Read = llvm::sys::fs::readNativeFileSlice(
        llvm::sys::fs::convertFDToNativeFile(File->FD),
        llvm::MutableArrayRef<char>(Scratch.data() + Done, At.Size - Done),
        At.Offset + Done);
    if (!Read)
      return Read.takeError();
    if (*Read == 0)
      return llvm::createStringError(
          llvm::inconvertibleErrorCode(),
          "fast decompile: a kept function text ends early");
    Done += *Read;
  }
  OS << Scratch;
  return llvm::Error::success();
}
