//===- LinuxOpenHow.cpp - LP64 openat2 arguments and path lookup --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "LinuxFiles.h"
#include "LinuxKernelAvailability.h"
#include "LinuxUserMemory.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_model {
namespace {
constexpr uint32_t NoXDev = 1, NoMagicLinks = 2, NoSymlinks = 4, Beneath = 8,
                   InRoot = 16, Cached = 32;
constexpr uint64_t ResolveMask =
    NoXDev | NoMagicLinks | NoSymlinks | Beneath | InRoot | Cached;
constexpr uint32_t HowSize = 24, TooLarge = 7, LinkLimit = 40;
constexpr uint32_t TmpFile = 020000000, Nonotify = 1U << 26;
// The LP64 architectures use the same set of bits, but differ in the
// positions of O_DIRECTORY, O_NOFOLLOW, O_DIRECT and O_LARGEFILE.
constexpr uint64_t ValidFlags =
    3 | OpenCreate | OpenExclusive | OpenNoCTTY | OpenTruncate | OpenAppend |
    OpenNonBlock | 010000 /* O_DSYNC */ | 020000 /* FASYNC */ | OpenDirectX64 |
    OpenLargeFileX64 | OpenDirectoryX64 | OpenNoFollowX64 |
    01000000 /* O_NOATIME */ | OpenCloseOnExec | 04000000 /* __O_SYNC */ |
    OpenPathOnly | TmpFile;
} // namespace

llvm::Expected<std::optional<uint64_t>> LinuxFiles::openAt2(
    uint32_t DirectoryFD, uint64_t Address, uint64_t How, uint64_t Size,
    const std::optional<LinuxKernelOptions> &Kernel, ProcessResult &Result) {
  using Reply = std::optional<uint64_t>;
  if (Size < HowSize)
    return Reply(uint64_t(0) - InvalidArgument);
  if (Size > Layout.PageSize)
    return Reply(uint64_t(0) - TooLarge);
  if (How >= Layout.UserLimit || Size > Layout.UserLimit - How)
    return Reply(uint64_t(0) - BadAddress);

  // copy_struct_from_user checks any extension for zeroes before copying
  // the known prefix. Do not touch the filename until validation succeeds.
  const auto ReadBytes =
      [&](uint64_t At,
          llvm::MutableArrayRef<uint8_t> Data) -> llvm::Expected<bool> {
    auto R = CPU.canAccess(At, Data.size(), Read | UserAccessible);
    if (!R)
      return R.takeError();
    if (!*R)
      return false;
    if (auto E = CPU.read(At, Data))
      return std::move(E);
    return true;
  };
  if (Size > HowSize) {
    llvm::SmallVector<uint8_t, 64> Extra(Size - HowSize);
    auto Readable = ReadBytes(How + HowSize, Extra);
    if (!Readable)
      return Readable.takeError();
    if (!*Readable)
      return Reply(uint64_t(0) - BadAddress);
    if (llvm::any_of(Extra, [](uint8_t Byte) { return Byte != 0; }))
      return Reply(uint64_t(0) - TooLarge);
  }
  uint8_t Bytes[HowSize];
  auto Readable = ReadBytes(How, Bytes);
  if (!Readable)
    return Readable.takeError();
  if (!*Readable)
    return Reply(uint64_t(0) - BadAddress);
  using llvm::support::endian::read64le;
  uint64_t Flags = read64le(Bytes);
  const uint64_t Mode = read64le(Bytes + 8);
  const uint64_t Resolve = read64le(Bytes + 16);
  const auto *Rules = Kernel && Kernel->GKI ? gkiRules(*Kernel->GKI) : nullptr;
  if (Rules && Rules->StripNonotify)
    Flags &= ~uint64_t(Nonotify);
  const bool ARM64 = CPU.architecture() == GuestArchitecture::AArch64;
  const uint32_t Directory = ARM64 ? OpenDirectoryARM64 : OpenDirectoryX64;
  const uint32_t NoFollow = ARM64 ? OpenNoFollowARM64 : OpenNoFollowX64;
  if ((Flags & ~ValidFlags) || (Resolve & ~ResolveMask) ||
      ((Resolve & Beneath) && (Resolve & InRoot)) ||
      (Mode & ~uint64_t(07777)) ||
      (Mode && !(Flags & (OpenCreate | TmpFile))) ||
      ((Flags & Directory) && (Flags & OpenCreate) && Rules &&
       Rules->RejectDirectoryCreate) ||
      ((Flags & TmpFile) && (!(Flags & Directory) || !(Flags & 3))) ||
      ((Flags & OpenPathOnly) &&
       (Flags & ~(OpenPathOnly | Directory | NoFollow | OpenCloseOnExec))))
    return Reply(uint64_t(0) - InvalidArgument);
  if ((Resolve & Cached) && (Flags & (OpenCreate | OpenTruncate | TmpFile)))
    return Reply(uint64_t(0) - TryAgain);
  return open(Address, uint32_t(Flags), uint32_t(Mode), Result, DirectoryFD,
              uint32_t(Resolve));
}

LinuxFiles::PathWalk LinuxFiles::walkOpenAt2(llvm::StringRef Name,
                                             uint32_t DirectoryFD,
                                             uint32_t Flags, uint32_t Resolve,
                                             ProcessResult &Result) const {
  // All components and link targets belong to the workload. Resolve each
  // directory in order so a later ".." cannot hide an earlier lookup error.
  if (Name.starts_with('/') && (Resolve & Beneath))
    return {{}, uint64_t(0) - CrossDevice};
  std::string Current = "/";
  if (!Name.starts_with('/') || (Resolve & InRoot)) {
    auto Base = walkPath("", DirectoryFD, Result);
    if (!Base.Path)
      return Base;
    Current = procPath(Base.Path->Name);
  }
  const std::string Root = Resolve & (InRoot | Beneath) ? Current : "/";
  const uint32_t NoFollow = CPU.architecture() == GuestArchitecture::AArch64
                                ? OpenNoFollowARM64
                                : OpenNoFollowX64;
  const uint32_t DirectoryFlag =
      CPU.architecture() == GuestArchitecture::AArch64 ? OpenDirectoryARM64
                                                       : OpenDirectoryX64;
  const bool KeepFinal =
      (Flags & NoFollow) || ((Flags & OpenCreate) && (Flags & OpenExclusive));
  const bool Proc = Options->DynamicProc || Options->DynamicProcFDs;
  const auto InProc = [&](llvm::StringRef Path) {
    return Proc && (Path == "/proc" || Path.starts_with("/proc/"));
  };
  const auto Missing = [&]() -> PathWalk {
    return {{}, uint64_t(0) - ((Resolve & Cached) ? TryAgain : NoEntry)};
  };
  // References point into the imported name or immutable catalogue targets.
  llvm::SmallVector<llvm::StringRef, 16> Pending;
  bool Directory = Name.ends_with('/');
  auto Prepend = [&](llvm::StringRef Target) {
    llvm::SmallVector<llvm::StringRef, 16> Parts;
    Target.split(Parts, '/', -1, false);
    if (Pending.empty() && Target.ends_with('/'))
      Directory = true;
    llvm::append_range(Pending, llvm::reverse(Parts));
  };
  Prepend(Name);
  unsigned Links = 0;
  while (!Pending.empty()) {
    if (const auto *M = directoryMetadata(Current);
        M && !(metadataPermissions(*M) & 1))
      return {{}, uint64_t(0) - AccessDenied};
    const auto Part = Pending.pop_back_val();
    if (Part.size() > FileNameLimit)
      return {{}, uint64_t(0) - NameTooLong};
    if (Part == ".")
      continue;
    if (Part == "..") {
      if (Current == Root) {
        if (Resolve & Beneath)
          return {{},
                  uint64_t(0) - ((Resolve & Cached) ? TryAgain : CrossDevice)};
        continue;
      }
      if ((Resolve & NoXDev) && Proc && Current == "/proc")
        return {{}, uint64_t(0) - CrossDevice};
      const size_t Slash = Current.rfind('/');
      Current.resize(Slash ? Slash : 1);
      continue;
    }
    // open_last_lookups rejects a slash on a final ordinary component
    // before opening or following it. Earlier components still have to exist.
    if (Pending.empty() && Directory && (Flags & OpenCreate))
      return {{}, uint64_t(0) - IsDirectory};
    std::string Next = Current;
    if (Next != "/")
      Next.push_back('/');
    Next.append(Part.data(), Part.size());
    if (Next.size() >= FilePathLimit)
      return {{}, uint64_t(0) - NameTooLong};
    if ((Resolve & NoXDev) && InProc(Next) != InProc(Current))
      return {{}, uint64_t(0) - CrossDevice};

    const auto Kind = lookupPath(Next, false);
    const bool Final = Pending.empty() && !Directory;
    if (Kind == PathKind::SymbolicLink && Final && KeepFinal &&
        (Flags & DirectoryFlag))
      return {{}, uint64_t(0) - NotDirectory};
    if (Kind == PathKind::SymbolicLink && !(Final && KeepFinal)) {
      if ((Resolve & NoSymlinks) || ++Links > LinkLimit)
        return {{}, uint64_t(0) - TooManySymbolicLinks};
      auto It = Options->SymbolicLinks.find(Next);
      if (It != Options->SymbolicLinks.end()) {
        const auto &Raw = It->second;
        if (Raw.size() >= FilePathLimit)
          return {{}, uint64_t(0) - NameTooLong};
        llvm::StringRef Target(reinterpret_cast<const char *>(Raw.data()),
                               Raw.size());
        if (Target.starts_with('/')) {
          if (Resolve & Beneath)
            return {{}, uint64_t(0) - CrossDevice};
          if ((Resolve & NoXDev) && InProc(Current) != InProc(Root))
            return {{}, uint64_t(0) - CrossDevice};
          Current = Root;
        }
        Prepend(Target);
        continue;
      }
      if (Proc && (Next == "/proc/self" || Next == "/proc/thread-self")) {
        Current = procPath(Next);
        continue;
      }
      if (Resolve & (NoMagicLinks | Beneath | InRoot))
        return {{}, uint64_t(0) - TooManySymbolicLinks};
      return {{}, unsupported(Result, FileLinkTraversal)};
    }
    if (Kind == PathKind::Missing) {
      if ((Resolve & Cached) || !Pending.empty())
        return Missing();
    } else if (!Pending.empty() && Kind != PathKind::Directory) {
      if (Kind == PathKind::UnmodeledProc)
        return {{}, unsupported(Result, "proc entry has no modeled semantics")};
      return {{}, uint64_t(0) - NotDirectory};
    }
    Current = std::move(Next);
  }
  return {ParsedPath{std::move(Current), Directory}, {}};
}
} // namespace neverd::emulation::linux_model
