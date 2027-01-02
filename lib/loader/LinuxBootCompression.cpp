//===- LinuxBootCompression.cpp - Kernel boot payload codecs ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Decode one bounded stream with cancellation between output chunks.
/// x86 appends the uncompressed length for codecs lacking gzip ISIZE.
//===----------------------------------------------------------------------===//

#include "LinuxBootCompression.h"

#include "AArch64LinuxKallsyms.h"

#include "neverd/loader/Limits.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/Limits.h"

#include "llvm/ADT/ScopeExit.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/Compression.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <zlib.h>
#ifdef NEVERD_BOOT_BZIP2
#include <bzlib.h>
#endif
#ifdef NEVERD_BOOT_XZ
#include <lzma.h>
#endif
#ifdef NEVERD_BOOT_ZSTD
#include <zstd.h>
#endif

namespace neverd::linux_boot {
namespace {

using Bytes = llvm::ArrayRef<uint8_t>;
using Output = std::vector<uint8_t>;
using limits::loader::kMaxLinuxBootKernelBytes;
using limits::loader::kMaxLinuxKernelDecoderBytes;
constexpr size_t HeaderSize = 64; // arm64 Image header
constexpr size_t LegacyBlockSize = 8u << 20;

struct Step {
  size_t Consumed, Written;
  bool Complete;
};

template <typename Decode>
bool stream(Bytes Input, Output &Out, bool Probe, const LoadProgress &Progress,
            Decode Next, size_t Maximum = kMaxLinuxBootKernelBytes,
            size_t *MemberSize = nullptr) {
  const auto Total = Input.size();
  const size_t Limit = Probe ? HeaderSize : Maximum;
  while (Out.size() < Limit) {
    Progress.report("decompress", Total - Input.size(), Total);
    const auto Done = Out.size();
    const auto Chunk =
        std::min(limits::support::kLoadByteCheckpointBytes, Limit - Done);
    Out.resize(Done + Chunk);
    auto Result = Next(Input, llvm::MutableArrayRef(Out).drop_front(Done));
    if (!Result)
      return false;
    Out.resize(Done + Result->Written);
    Input = Input.drop_front(Result->Consumed);
    if (Result->Complete && MemberSize) {
      *MemberSize = Total - Input.size();
      return true;
    }
    if (Result->Complete)
      return Probe || Input.empty();
    if (!Result->Written && !Result->Consumed)
      return false;
  }
  return Probe;
}

bool inflateGzip(Bytes Input, Output &Out, bool Probe,
                 const LoadProgress &Progress,
                 size_t Maximum = kMaxLinuxBootKernelBytes,
                 size_t *MemberSize = nullptr) {
  z_stream State{};
  if (inflateInit2(&State, MAX_WBITS + 16) != Z_OK)
    return false;
  llvm::scope_exit End([&] { inflateEnd(&State); });
  return stream(
      Input, Out, Probe, Progress,
      [&](Bytes Src,
          llvm::MutableArrayRef<uint8_t> Dst) -> std::optional<Step> {
        State.next_in = const_cast<Bytef *>(Src.data());
        State.avail_in = static_cast<uInt>(Src.size());
        State.next_out = Dst.data();
        State.avail_out = static_cast<uInt>(Dst.size());
        const auto Status = inflate(&State, Z_NO_FLUSH);
        if (Status != Z_OK && Status != Z_STREAM_END)
          return std::nullopt;
        return Step{Src.size() - State.avail_in, Dst.size() - State.avail_out,
                    Status == Z_STREAM_END};
      },
      Maximum, MemberSize);
}

#ifdef NEVERD_BOOT_BZIP2
bool expandBzip2(Bytes Input, Output &Out, bool Probe,
                 const LoadProgress &Progress) {
  bz_stream State{};
  if (BZ2_bzDecompressInit(&State, 0, 0) != BZ_OK)
    return false;
  llvm::scope_exit End([&] { BZ2_bzDecompressEnd(&State); });
  return stream(
      Input, Out, Probe, Progress,
      [&](Bytes Src,
          llvm::MutableArrayRef<uint8_t> Dst) -> std::optional<Step> {
        State.next_in = const_cast<char *>(llvm::toStringRef(Src).data());
        State.avail_in = static_cast<unsigned>(Src.size());
        State.next_out = reinterpret_cast<char *>(Dst.data());
        State.avail_out = static_cast<unsigned>(Dst.size());
        const auto Status = BZ2_bzDecompress(&State);
        if (Status != BZ_OK && Status != BZ_STREAM_END)
          return std::nullopt;
        return Step{Src.size() - State.avail_in, Dst.size() - State.avail_out,
                    Status == BZ_STREAM_END};
      });
}
#endif

#ifdef NEVERD_BOOT_XZ
bool expandLZMA(Bytes Input, Output &Out, Codec Format, bool Probe,
                const LoadProgress &Progress) {
  lzma_stream State = LZMA_STREAM_INIT;
  const auto Init =
      Format == Codec::XZ
          ? lzma_stream_decoder(&State, kMaxLinuxKernelDecoderBytes, 0)
          : lzma_alone_decoder(&State, kMaxLinuxKernelDecoderBytes);
  if (Init != LZMA_OK)
    return false;
  llvm::scope_exit End([&] { lzma_end(&State); });
  return stream(Input, Out, Probe, Progress,
                [&](Bytes Src,
                    llvm::MutableArrayRef<uint8_t> Dst) -> std::optional<Step> {
                  State.next_in = Src.data();
                  State.avail_in = Src.size();
                  State.next_out = Dst.data();
                  State.avail_out = Dst.size();
                  const auto Status = lzma_code(&State, LZMA_FINISH);
                  if (Status != LZMA_OK && Status != LZMA_STREAM_END)
                    return std::nullopt;
                  return Step{Src.size() - State.avail_in,
                              Dst.size() - State.avail_out,
                              Status == LZMA_STREAM_END};
                });
}
#endif

#ifdef NEVERD_BOOT_ZSTD
bool expandZstd(Bytes Input, Output &Out, bool Probe,
                const LoadProgress &Progress) {
  auto *State = ZSTD_createDCtx();
  if (!State)
    return false;
  llvm::scope_exit End([&] { ZSTD_freeDCtx(State); });
  if (ZSTD_isError(ZSTD_DCtx_setParameter(
          State, ZSTD_d_windowLogMax,
          std::countr_zero(kMaxLinuxKernelDecoderBytes))))
    return false;
  return stream(Input, Out, Probe, Progress,
                [&](Bytes Src,
                    llvm::MutableArrayRef<uint8_t> Dst) -> std::optional<Step> {
                  ZSTD_inBuffer In{Src.data(), Src.size(), 0};
                  ZSTD_outBuffer Target{Dst.data(), Dst.size(), 0};
                  const auto Remaining =
                      ZSTD_decompressStream(State, &Target, &In);
                  if (ZSTD_isError(Remaining))
                    return std::nullopt;
                  return Step{In.pos, Target.pos, !Remaining};
                });
}
#endif

// https://github.com/lz4/lz4/blob/dev/doc/lz4_Block_format.md
// Each block starts a fresh dictionary. Never allow a match into a previous
// block or the rest of the boot container, even during header recognition.
bool expandBlock(Bytes Block, Output &Out, bool Probe) {
  const size_t Base = Out.size();
  const size_t Limit =
      Probe ? HeaderSize
            : std::min(Base + LegacyBlockSize, kMaxLinuxBootKernelBytes);
  auto Length = [&](size_t &N) {
    if (N == 15) {
      uint8_t More;
      do {
        if (Block.empty())
          return false;
        More = Block.front();
        Block = Block.drop_front();
        N += More;
      } while (More == 255);
    }
    return true;
  };
  size_t LastMatch = Base;
  while (!Block.empty()) {
    const uint8_t Token = Block.front();
    Block = Block.drop_front();
    size_t Literals = Token >> 4;
    if (!Length(Literals) || Literals > Block.size() ||
        (!Probe && Literals > Limit - Out.size()))
      return false;
    const auto Copy = Block.take_front(std::min(Literals, Limit - Out.size()));
    Out.insert(Out.end(), Copy.begin(), Copy.end());
    if (Probe && Out.size() == HeaderSize)
      return true;
    Block = Block.drop_front(Literals);
    if (Block.empty())
      return LastMatch == Base ||
             (Literals >= 5 && Out.size() - LastMatch >= 12);
    if (Block.size() < 2)
      return false;
    const size_t Distance = readLE<uint16_t>(Block.data());
    Block = Block.drop_front(2);
    size_t Match = Token & 15;
    if (!Distance || Distance > Out.size() - Base || !Length(Match))
      return false;
    Match += 4;
    if (!Probe && Match > Limit - Out.size())
      return false;
    LastMatch = Out.size();
    Match = std::min(Match, Limit - LastMatch);
    Out.resize(LastMatch + Match);
    // Non-overlapping copies of the growing repeat, including distance 1.
    for (size_t Done = 0; Done < Match;) {
      const auto N = std::min(Distance + Done, Match - Done);
      std::memcpy(Out.data() + LastMatch + Done,
                  Out.data() + LastMatch - Distance, N);
      Done += N;
    }
    if (Probe && Out.size() == HeaderSize)
      return true;
  }
  return false;
}

bool expandLegacyLZ4(Bytes Input, Output &Out, bool Probe,
                     const LoadProgress &Progress, bool SizeTrailer = false) {
  const size_t Total = Input.size();
  Input = Input.drop_front(4);
  while (!Input.empty()) {
    Progress.report("decompress", Total - Input.size(), Total);
    if (Input.size() < 4)
      return false;
    const size_t N = readLE<uint32_t>(Input.data());
    Input = Input.drop_front(4);
    if (!N)
      return Input.empty() && !Out.empty();
    // Linux 5.10 scripts/Makefile.lib appends the expanded size even
    // outside bzImage. A trailer must exactly describe the decoded blocks.
    if (SizeTrailer && Input.empty())
      return N == Out.size();
    // Largest compressed block allowed by LZ4_compressBound.
    if (N > LegacyBlockSize + LegacyBlockSize / 255 + 16 || N > Input.size() ||
        !expandBlock(Input.take_front(N), Out, Probe))
      return false;
    if (Probe && Out.size() == HeaderSize)
      return true;
    Input = Input.drop_front(N);
  }
  return !Out.empty();
}

} // namespace

llvm::Expected<std::vector<uint8_t>>
expandKernelConfig(llvm::ArrayRef<uint8_t> Input, size_t &Consumed) {
  const auto Limit = limits::loader::kMaxLinuxKernelConfigBytes;
  Output Out;
  if (!inflateGzip(Input.take_front(Limit), Out, false, {}, Limit + 1,
                   &Consumed) ||
      Out.size() > Limit)
    return llvm::createStringError(
        "Linux IKCONFIG: invalid or oversized gzip member");
  return Out;
}

Codec codec(Bytes Input) {
  if (llvm::toStringRef(Input).starts_with(llvm::StringRef("\xfd"
                                                           "7zXZ\0",
                                                           6)))
    return Codec::XZ;
  if (Input.size() >= 4) {
    const auto Magic = readLE<uint32_t>(Input.data());
    if (llvm::toStringRef(Input).starts_with("BZh"))
      return Codec::Bzip2;
    if (Magic == 0x184c2102)
      return Codec::LegacyLZ4;
    if (Magic == 0xfd2fb528)
      return Codec::Zstd;
    if ((Magic & 0xffffff) == 0x088b1f)
      return Codec::Gzip;
    // Linux lib/decompress.c uses these two LZMA properties/dictionary
    // bytes. A standalone input must also yield a kernel or module header.
    if ((Magic & 0xffff) == 0x005d && Input.size() >= 13)
      return Codec::LZMA;
  }
  return Codec::None;
}

const char *codecName(Codec Compression) {
  switch (Compression) {
  case Codec::None:
    return "none";
  case Codec::Gzip:
    return "gzip";
  case Codec::Bzip2:
    return "bzip2";
  case Codec::LegacyLZ4:
    return "lz4-legacy";
  case Codec::Zstd:
    return "zstd";
  case Codec::XZ:
    return "xz";
  case Codec::LZMA:
    return "lzma";
  }
  llvm_unreachable("unknown Linux kernel compression");
}

bool hasModuleHeader(Bytes Header) {
  using namespace llvm::ELF;
  if (Header.size() < EI_NIDENT + 4 ||
      !llvm::toStringRef(Header).starts_with(ElfMagic) ||
      Header[EI_DATA] != ELFDATA2LSB ||
      readLE<uint16_t>(Header.data() + EI_NIDENT) != ET_REL)
    return false;
  const auto Machine = readLE<uint16_t>(Header.data() + EI_NIDENT + 2);
  return (Header[EI_CLASS] == ELFCLASS32 && Machine == EM_386) ||
         (Header[EI_CLASS] == ELFCLASS64 &&
          (Machine == EM_X86_64 || Machine == EM_AARCH64));
}

bool hasCompressedImageHeader(Bytes Input) {
  Output Header;
  const auto Prefix =
      Input.take_front(limits::support::kLoadByteCheckpointBytes);
  const auto Format = codec(Input);
  switch (Format) {
  case Codec::Gzip:
    if (!inflateGzip(Prefix, Header, true, {}))
      return false;
    break;
#ifdef NEVERD_BOOT_BZIP2
  case Codec::Bzip2:
    if (!expandBzip2(Prefix, Header, true, {}))
      return false;
    break;
#endif
  case Codec::LegacyLZ4:
    if (!expandLegacyLZ4(Input, Header, true, {}))
      return false;
    break;
#ifdef NEVERD_BOOT_ZSTD
  case Codec::Zstd:
    if (!expandZstd(Prefix, Header, true, {}))
      return false;
    break;
#endif
#ifdef NEVERD_BOOT_XZ
  case Codec::XZ:
  case Codec::LZMA:
    if (!expandLZMA(Prefix, Header, Format, true, {}))
      return false;
    break;
#endif
  default:
    return false;
  }
  return linux_arm64::hasImageHeader(Header) || hasModuleHeader(Header);
}

llvm::Expected<Output> expand(Bytes Input, Codec Compression, bool KbuildSize,
                              const LoadProgress &Progress,
                              size_t *GzipMemberSize) {
  Output Out;
  std::optional<size_t> Expected;
  if (KbuildSize && Compression != Codec::Gzip) {
    if (Input.size() < 8)
      return llvm::createStringError("Linux boot: missing kernel length");
    Expected = readLE<uint32_t>(Input.take_back(4).data());
    Input = Input.drop_back(4);
    if (!*Expected || *Expected > kMaxLinuxBootKernelBytes)
      return llvm::createStringError(
          "Linux boot: invalid expanded kernel length");
  }
  bool Valid = false;
  switch (Compression) {
  case Codec::Gzip:
    Valid = inflateGzip(Input, Out, false, Progress, kMaxLinuxBootKernelBytes,
                        GzipMemberSize);
    break;
  case Codec::Bzip2:
#ifdef NEVERD_BOOT_BZIP2
    Valid = expandBzip2(Input, Out, false, Progress);
    break;
#else
    return llvm::createStringError(
        "Linux boot: this build lacks bzip2 support");
#endif
  case Codec::LegacyLZ4:
    Valid = expandLegacyLZ4(Input, Out, false, Progress, !KbuildSize);
    break;
  case Codec::XZ:
  case Codec::LZMA:
#ifdef NEVERD_BOOT_XZ
    Valid = expandLZMA(Input, Out, Compression, false, Progress);
    break;
#else
    return llvm::createStringError("Linux boot: this build lacks %s support",
                                   codecName(Compression));
#endif
  case Codec::Zstd: {
#ifdef NEVERD_BOOT_ZSTD
    Valid = expandZstd(Input, Out, false, Progress);
#else
    if (!Expected || !llvm::compression::zstd::isAvailable())
      return llvm::createStringError(
          "Linux boot: this build lacks the required Zstandard decoder");
    Progress.report("decompress", 0, Input.size());
    Out.resize(*Expected);
    size_t Size = *Expected;
    if (auto E = llvm::compression::zstd::decompress(Input, Out.data(), Size))
      return std::move(E);
    Valid = Size == *Expected;
#endif
    break;
  }
  case Codec::None:
    llvm_unreachable("uncompressed payloads are borrowed");
  }
  if (!Valid || (Expected && Out.size() != *Expected))
    return llvm::createStringError("Linux boot: invalid or oversized %s kernel",
                                   codecName(Compression));
  Progress.report("decompress", Input.size(), Input.size());
  return Out;
}

} // namespace neverd::linux_boot
