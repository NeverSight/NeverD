//===- FastTextStore.cpp - Function texts kept until written --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "FastTextStore.h"

#include "neverd/support/Parallel.h"

#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/Support/Path.h"

#include <condition_variable>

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

llvm::Error TextStore::readBack(uint64_t Offset,
                                llvm::MutableArrayRef<char> Into) const {
  while (!Into.empty()) {
    llvm::Expected<size_t> Read = llvm::sys::fs::readNativeFileSlice(
        llvm::sys::fs::convertFDToNativeFile(File->FD), Into, Offset);
    if (!Read)
      return Read.takeError();
    if (*Read == 0)
      return llvm::createStringError(
          llvm::inconvertibleErrorCode(),
          "fast decompile: a kept function text ends early");
    Offset += *Read;
    Into = Into.drop_front(*Read);
  }
  return llvm::Error::success();
}

uint64_t TextStore::sizeOf(size_t I, llvm::ArrayRef<std::string> Kept) const {
  return Places[I].Where == Kind::Memory ? Kept[I].size() : Places[I].Size;
}

llvm::Error TextStore::write(llvm::ArrayRef<std::string> Kept,
                             llvm::raw_ostream &OS) {
  if (!spilled()) {
    for (size_t I = 0; I < Kept.size(); ++I) {
      const Place &At = Places[I];
      OS << (At.Where == Kind::Memory
                 ? llvm::StringRef(Kept[I])
                 : llvm::StringRef(At.Where == Kind::Gathered
                                       ? Gathered
                                       : Retained[At.Buffer])
                       .substr(At.Offset, At.Size));
    }
    return llvm::Error::success();
  }
  // Runs of the texts in order, each about as long as a buffer.
  std::vector<size_t> Starts{0};
  uint64_t Bytes = 0;
  for (size_t I = 0; I < Kept.size(); ++I) {
    const uint64_t Size = sizeOf(I, Kept);
    if (Bytes && Bytes + Size > BufferBytes) {
      Starts.push_back(I);
      Bytes = 0;
    }
    Bytes += Size;
  }
  const size_t Runs = Starts.size();
  Starts.push_back(Kept.size());
  const auto Gather = [&](size_t Run, std::string &Into) -> llvm::Error {
    Into.clear();
    for (size_t I = Starts[Run]; I < Starts[Run + 1]; ++I) {
      const Place &At = Places[I];
      switch (At.Where) {
      case Kind::Memory:
        Into += Kept[I];
        break;
      case Kind::Gathered:
        Into.append(Gathered, At.Offset, At.Size);
        break;
      case Kind::Retained:
        Into.append(Retained[At.Buffer], At.Offset, At.Size);
        break;
      case Kind::File: {
        const size_t Before = Into.size();
        Into.resize(Before + At.Size);
        if (llvm::Error E =
                readBack(At.Offset,
                         llvm::MutableArrayRef<char>(Into).drop_front(Before)))
          return E;
        break;
      }
      }
    }
    return llvm::Error::success();
  };

  std::mutex Turns;
  std::condition_variable Passed;
  size_t Next = 0;
  bool Stopped = false;
  llvm::Error Failure = llvm::Error::success();
  parallelForEach(Runs, [&](auto Claim, size_t Total) {
    std::string Run;
    for (size_t R = Claim(); R < Total; R = Claim()) {
      // A run that is not written leaves no other waiting for its turn.
      auto Stop = llvm::scope_exit([&] {
        std::lock_guard<std::mutex> Hold(Turns);
        Stopped = true;
        Passed.notify_all();
      });
      llvm::Error E = Gather(R, Run);
      std::unique_lock<std::mutex> Hold(Turns);
      Passed.wait(Hold, [&] { return Stopped || Next == R; });
      if (Stopped || E) {
        if (Stopped)
          llvm::consumeError(std::move(E));
        else
          Failure = llvm::joinErrors(std::move(Failure), std::move(E));
        return;
      }
      OS << Run;
      ++Next;
      Passed.notify_all();
      Stop.release();
    }
  });
  return Failure;
}
