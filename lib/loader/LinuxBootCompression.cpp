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
// Only a linked frame can reference a previous block. Its 16-bit distances
// cap history at 65535 bytes. Legacy blocks always use a fresh dictionary.
bool expandBlock(Bytes Block, Output &Out, bool Probe,
                 size_t BlockSize = LegacyBlockSize, bool Independent = true) {
  const size_t Base = Out.size();
  const size_t History = Independent ? Base : 0;
  const size_t Limit =
      Probe ? HeaderSize : std::min(Base + BlockSize, kMaxLinuxBootKernelBytes);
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
  std::optional<size_t> LastMatch;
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
      return !LastMatch || (Literals >= 5 && Out.size() - *LastMatch >= 12);
    if (Block.size() < 2)
      return false;
    const size_t Distance = readLE<uint16_t>(Block.data());
    Block = Block.drop_front(2);
    size_t Match = Token & 15;
    if (!Distance || Distance > Out.size() - History || !Length(Match))
      return false;
    Match += 4;
    if (!Probe && Match > Limit - Out.size())
      return false;
    const auto Start = Out.size();
    LastMatch = Start;
    Match = std::min(Match, Limit - Start);
    Out.resize(Start + Match);
    // Non-overlapping copies of the growing repeat, including distance 1.
    for (size_t Done = 0; Done < Match;) {
      const auto N = std::min(Distance + Done, Match - Done);
      std::memcpy(Out.data() + Start + Done, Out.data() + Start - Distance, N);
      Done += N;
    }
    if (Probe && Out.size() == HeaderSize)
      return true;
  }
  return false;
}

// LZ4 uses seed-zero XXH32 for the descriptor, encoded blocks and content.
// https://github.com/Cyan4973/xxHash/blob/dev/doc/xxhash_spec.md
uint32_t lz4Checksum(Bytes Data) {
  constexpr uint32_t P1 = 0x9e3779b1, P2 = 0x85ebca77, P3 = 0xc2b2ae3d,
                     P4 = 0x27d4eb2f, P5 = 0x165667b1;
  const auto Length = static_cast<uint32_t>(Data.size());
  auto Word = [&] {
    const auto V = readLE<uint32_t>(Data.data());
    Data = Data.drop_front(4);
    return V;
  };
  uint32_t Hash = P5;
  if (Length >= 16) {
    uint32_t Lanes[] = {P1 + P2, P2, 0, 0u - P1};
    do {
      for (auto &Lane : Lanes)
        Lane = std::rotl(Lane + Word() * P2, 13) * P1;
    } while (Data.size() >= 16);
    Hash = std::rotl(Lanes[0], 1) + std::rotl(Lanes[1], 7) +
           std::rotl(Lanes[2], 12) + std::rotl(Lanes[3], 18);
  }
  Hash += Length;
  while (Data.size() >= 4)
    Hash = std::rotl(Hash + Word() * P3, 17) * P4;
  for (auto B : Data)
    Hash = std::rotl(Hash + B * P5, 11) * P1;
  Hash = (Hash ^ (Hash >> 15)) * P2;
  Hash = (Hash ^ (Hash >> 13)) * P3;
  return Hash ^ (Hash >> 16);
}

// https://github.com/lz4/lz4/blob/dev/doc/lz4_Frame_format.md
// Older Android Image.lz4-dtb files can contain a v1 frame with a content
// checksum. Stop only after EndMark and the complete frame footer.
bool expandLZ4Frame(Bytes Input, Output &Out, bool Probe,
                    const LoadProgress &Progress,
                    size_t *MemberSize = nullptr) {
  const size_t Total = Input.size();
  if (Total < 7)
    return false;
  const uint8_t Flags = Input[4], BD = Input[5];
  const unsigned Code = BD >> 4;
  // No external dictionaries. Reject reserved flags and block sizes.
  if ((Flags & 0xc3) != 0x40 || (BD & 0x8f) || Code < 4)
    return false;
  const size_t Maximum = 1u << (8 + 2 * Code);
  const bool HasSize = Flags & 8;
  const size_t Check = HasSize ? 14 : 6;
  if (Total <= Check ||
      Input[Check] != uint8_t(lz4Checksum(Input.slice(4, Check - 4)) >> 8))
    return false;
  const auto Size = HasSize ? readLE<uint64_t>(Input.data() + 6) : 0;
  if (Size > kMaxLinuxBootKernelBytes)
    return false;
  Input = Input.drop_front(Check + 1);
  auto Checksum = [&](Bytes Data) {
    if (Input.size() < 4 || readLE<uint32_t>(Input.data()) != lz4Checksum(Data))
      return false;
    Input = Input.drop_front(4);
    return true;
  };
  while (Input.size() >= 4) {
    const auto Done = Total - Input.size();
    if (Probe && Done > limits::support::kLoadByteCheckpointBytes)
      return false;
    Progress.report("decompress", Done, Total);
    const auto Word = readLE<uint32_t>(Input.data());
    Input = Input.drop_front(4);
    if (!Word) {
      if (Out.empty() || (HasSize && Out.size() != Size) ||
          ((Flags & 4) && !Checksum(Out)))
        return false;
      if (MemberSize)
        *MemberSize = Total - Input.size();
      return MemberSize || Input.empty();
    }
    const size_t N = Word & 0x7fffffff;
    if (N > Maximum || N > Input.size())
      return false;
    const auto Block = Input.take_front(N);
    Input = Input.drop_front(N);
    if ((Flags & 16) && !Checksum(Block))
      return false;
    if (Word >> 31) {
      if (N > kMaxLinuxBootKernelBytes - Out.size())
        return false;
      const auto Copy =
          Probe ? Block.take_front(HeaderSize - Out.size()) : Block;
      Out.insert(Out.end(), Copy.begin(), Copy.end());
    } else if (!expandBlock(Block, Out, Probe, Maximum, Flags & 32))
      return false;
    if (Probe && Out.size() == HeaderSize)
      return true;
  }
  return false;
}

bool expandLegacyLZ4(Bytes Input, Output &Out, bool Probe,
                     const LoadProgress &Progress, bool SizeTrailer = false,
                     size_t *MemberSize = nullptr) {
  const size_t Total = Input.size();
  Input = Input.drop_front(4);
  while (!Input.empty()) {
    Progress.report("decompress", Total - Input.size(), Total);
    if (Input.size() < 4)
      return false;
    const size_t N = readLE<uint32_t>(Input.data());
    Input = Input.drop_front(4);
    // The big-endian FDT magic cannot encode a valid legacy block size.
    // Leave the entire candidate suffix to the caller for validation.
    if (MemberSize && !Out.empty() && N == 0xedfe0dd0) {
      *MemberSize = Total - Input.size() - 4;
      return true;
    }
    if (!N) {
      if (MemberSize)
        *MemberSize = Total - Input.size();
      return !Out.empty() && (Input.empty() || MemberSize);
    }
    // Linux 5.10 scripts/Makefile.lib appends the expanded size even
    // outside bzImage. A trailer must exactly describe the decoded blocks.
    if (SizeTrailer && Input.empty())
      return N == Out.size();
    // Prefer a valid block if its length equals the expanded size so far.
    const auto Before = Out.size();
    if (N > LegacyBlockSize + LegacyBlockSize / 255 + 16 || N > Input.size() ||
        !expandBlock(Input.take_front(N), Out, Probe)) {
      if (!MemberSize || !SizeTrailer || N != Before)
        return false;
      Out.resize(Before);
      *MemberSize = Total - Input.size();
      return true;
    }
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
    if (Magic == 0x184d2204)
      return Codec::LZ4Frame;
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
  case Codec::LZ4Frame:
    return "lz4-frame";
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
  case Codec::LZ4Frame:
    if (!expandLZ4Frame(Input, Header, true, {}))
      return false;
    break;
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
                              size_t *MemberSize) {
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
                        MemberSize);
    break;
  case Codec::Bzip2:
#ifdef NEVERD_BOOT_BZIP2
    Valid = expandBzip2(Input, Out, false, Progress);
    break;
#else
    return llvm::createStringError(
        "Linux boot: this build lacks bzip2 support");
#endif
  case Codec::LZ4Frame:
    Valid = expandLZ4Frame(Input, Out, false, Progress, MemberSize);
    break;
  case Codec::LegacyLZ4:
    Valid =
        expandLegacyLZ4(Input, Out, false, Progress, !KbuildSize, MemberSize);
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
