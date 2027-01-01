//===- LinuxKernelConfig.cpp - Checked IKCONFIG metadata ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// kernel/configs.c emits two markers around one gzip member in .rodata.
/// Keep the original configuration text independent of its option index.
//===----------------------------------------------------------------------===//

#include "neverd/loader/LinuxKernelConfig.h"

#include "LinuxBootCompression.h"
#include "LinuxKernelData.h"

#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/LinuxBoot.h"
#include "neverd/loader/LinuxKernelTypes.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/JSON.h"

#include <tuple>

namespace neverd {
namespace {
constexpr llvm::StringLiteral Start = "IKCFG_ST", End = "IKCFG_ED";

llvm::Error indexConfig(LinuxKernelConfig &Config, Arch Processor,
                        bool Module) {
  llvm::StringRef Text(Config.Text);
  if (Text.contains('\0') || !llvm::json::isUTF8(Text) || !Text.ends_with("\n"))
    return llvm::createStringError(
        "Linux IKCONFIG: invalid configuration text");
  while (!Text.empty()) {
    auto [Line, Tail] = Text.split('\n');
    Text = Tail;
    Line.consume_back("\r");
    if (Line.empty())
      continue;
    llvm::StringRef Key, Value;
    if (Line.starts_with("#")) {
      if (!Line.consume_front("# ") || !Line.starts_with("CONFIG_") ||
          !Line.consume_back(" is not set"))
        continue;
      Key = Line;
      Value = "n";
    } else {
      if (!Line.contains('='))
        return llvm::createStringError("Linux IKCONFIG: missing option value");
      std::tie(Key, Value) = Line.split('=');
    }
    auto Name = Key;
    if (!Name.consume_front("CONFIG_") || Name.empty() ||
        !llvm::all_of(Name,
                      [](char C) { return llvm::isAlnum(C) || C == '_'; }))
      return llvm::createStringError("Linux IKCONFIG: invalid option name");
    if (Config.Options.size() >= limits::loader::kMaxLinuxKernelConfigKeys)
      return llvm::createStringError("Linux IKCONFIG: too many options");
    if (!Config.Options.try_emplace(Key, Value.str()).second)
      return llvm::createStringError("Linux IKCONFIG: duplicate option name");
  }
  if (Config.Options.lookup("CONFIG_IKCONFIG") != (Module ? "m" : "y"))
    return llvm::createStringError("Linux IKCONFIG: inconsistent storage mode");
  for (const auto &[Kind, Key] : {std::pair{Arch::AArch64, "CONFIG_ARM64"},
                                  std::pair{Arch::X64, "CONFIG_X86_64"},
                                  std::pair{Arch::X86, "CONFIG_X86_32"}})
    if ((Kind == Processor) != (Config.Options.lookup(Key) == "y"))
      return llvm::createStringError("Linux IKCONFIG: architecture mismatch");
  return llvm::Error::success();
}
} // namespace

llvm::Expected<std::optional<LinuxKernelConfig>>
readLinuxKernelConfig(const BinaryImage &Image) {
  using Result = std::optional<LinuxKernelConfig>;
  if (Image.Arch != Arch::X86 && Image.Arch != Arch::X64 &&
      Image.Arch != Arch::AArch64)
    return Result();
  if (Image.IsRelocatable) {
    auto Info = linuxModuleInfo(Image);
    if (!Info || Info->Name != "configs")
      return Result();
  } else if (!Image.LinuxContainer && !isLinuxKernelTypeImage(Image)) {
    return Result();
  }

  // In particular, skip ELF debug sections, the container ramdisk and any
  // unallocated trailer. A flat arm64 Image has no ELF section boundaries.
  const auto Raw = llvm::toStringRef(Image.Raw);
  uint64_t Base = 0;
  llvm::StringRef Region;
  if (Image.isELF()) {
    for (const auto &S : Image.Sections) {
      if (S.Name != ".rodata" || !linux_loader::mappedData(Image, S, false))
        continue;
      if (!Region.empty())
        return llvm::createStringError("Linux IKCONFIG: ambiguous .rodata");
      Region = Raw.substr(S.FileOff, S.FileSz);
      Base = S.FileOff;
    }
  } else if (Image.Arch == Arch::AArch64) {
    Region = linux_loader::flatData(Image);
  }
  if (Region.size() > limits::loader::kMaxLinuxBootKernelBytes)
    return llvm::createStringError(
        "Linux IKCONFIG: image region exceeds limit");
  const auto At = Region.find(Start);
  if (At == llvm::StringRef::npos)
    return Result();
  const auto Member = Region.drop_front(At + Start.size());
  size_t Consumed = 0;
  auto Bytes = linux_boot::expandKernelConfig(
      llvm::arrayRefFromStringRef(Member), Consumed);
  if (!Bytes)
    return Bytes.takeError();
  auto Tail = Member.drop_front(Consumed);
  if (!Tail.consume_front(End))
    return llvm::createStringError("Linux IKCONFIG: missing end marker");
  if (Tail.contains(Start))
    return llvm::createStringError(
        "Linux IKCONFIG: ambiguous embedded configurations");
  LinuxKernelConfig Config;
  Config.GzipOffset = Base + At + Start.size();
  Config.GzipSize = Consumed;
  Config.Text = llvm::toStringRef(*Bytes).str();
  if (auto E = indexConfig(Config, Image.Arch, Image.IsRelocatable))
    return std::move(E);
  return Result(std::move(Config));
}
} // namespace neverd
