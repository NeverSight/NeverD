//===- FastTextStore.cpp - Function texts kept until written --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "FastTextStore.h"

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

TextStore::TextStore(size_t Count, size_t Bound)
    : Where(Count), Held(Count), Bound(Bound) {}

TextStore::~TextStore() {
  Out.reset();
  if (File)
    llvm::consumeError(File->discard());
}

bool TextStore::open() {
  llvm::SmallString<128> Model;
  llvm::sys::path::system_temp_directory(/*ErasedOnReboot=*/true, Model);
  llvm::sys::path::append(Model, "neverd-fast-%%%%%%%%.txt");
  llvm::Expected<llvm::sys::fs::TempFile> Made =
      llvm::sys::fs::TempFile::create(Model);
  if (!Made) {
    llvm::consumeError(Made.takeError());
    return false;
  }
  File.emplace(std::move(*Made));
  if (inMemory(File->FD)) {
    llvm::consumeError(File->discard());
    File.reset();
    return false;
  }
  // Texts reach the file a buffer at a time; write() flushes it before
  // the first is read back.
  Out = std::make_unique<llvm::raw_fd_ostream>(File->FD,
                                               /*shouldClose=*/false);
  Out->SetBufferSize(kWriteBuffer);
  return true;
}

void TextStore::keep(size_t I, std::string &Text) {
  // A text written again replaces the one before it, wherever that is.
  Where[I].InFile = false;
  HeldBytes.fetch_sub(Held[I], std::memory_order_relaxed);
  Held[I] = 0;
  if (Text.empty())
    return;
  if (HeldBytes.load(std::memory_order_relaxed) + Text.size() <= Bound) {
    Held[I] = Text.size();
    HeldBytes.fetch_add(Text.size(), std::memory_order_relaxed);
    return;
  }
  std::lock_guard<std::mutex> Hold(Lock);
  if (!Unusable && !File && !open())
    Unusable = true;
  if (Unusable || Out->has_error()) {
    Held[I] = Text.size();
    HeldBytes.fetch_add(Text.size(), std::memory_order_relaxed);
    return;
  }
  Out->write(Text.data(), Text.size());
  if (Out->has_error()) {
    // What was written of it is never read: memory keeps the text. An error
    // of an earlier buffer's write shows here too, and the texts that
    // buffer held are read back from where they were to be: write() then
    // finds the stream failed and says so.
    Held[I] = Text.size();
    HeldBytes.fetch_add(Text.size(), std::memory_order_relaxed);
    return;
  }
  Where[I] = {End, Text.size(), true};
  End += Text.size();
  Spilled = true;
  std::string().swap(Text);
}

llvm::Error TextStore::write(size_t I, const std::string &Kept,
                             llvm::raw_ostream &OS) {
  const Place &At = Where[I];
  if (!At.InFile) {
    OS << Kept;
    return llvm::Error::success();
  }
  if (!Flushed) {
    Out->flush();
    if (Out->has_error())
      return llvm::errorCodeToError(Out->error());
    Flushed = true;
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
