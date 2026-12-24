//===- PlayStationMedia.cpp - PlayStation pictures and sounds -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The Object Inspector's reports of the original PlayStation's pictures
/// (TIM) and sounds (VAG), as the console's public hardware descriptions
/// give them: a TIM's pixels and palettes in the GPU's formats, each
/// palette's picture extracted as a PNG file; a VAG's blocks of the SPU's
/// ADPCM, extracted as a WAV file of 16-bit samples. The media table finds
/// both kinds within any file, as games keep them in their archives.
//===----------------------------------------------------------------------===//

#include "ObjectInspectorInternal.h"

#include "neverd/object/Limits.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/CRC.h"
#include "llvm/Support/Endian.h"

#include <algorithm>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

using namespace llvm;
using llvm::support::endian::read16le;
using llvm::support::endian::read32be;
using llvm::support::endian::read32le;

namespace neverd::object {
namespace {

Error failed(const Twine &Message) {
  return createStringError(inconvertibleErrorCode(), Message);
}

// --- TIM pictures ------------------------------------------------------------

constexpr uint32_t kTIMId = 0x10;
// The GPU's frame buffer: 1024 halfwords by 512 lines.
constexpr unsigned kVRAMWidth = 1024, kVRAMHeight = 512;
constexpr unsigned kSectionHeader = 12;

struct TIMSection {
  uint64_t At = 0; // where its pixels start
  uint16_t X = 0, Y = 0, Width = 0, Height = 0;
};

struct TIM {
  unsigned Mode = 0; // 0 4-bit, 1 8-bit, 2 16-bit, 3 24-bit, 4 mixed
  std::optional<TIMSection> Palettes;
  TIMSection Pixels;
  uint64_t Size = 0; // the bytes the picture takes

  unsigned pixelWidth() const {
    switch (Mode) {
    case 0:
      return Pixels.Width * 4u;
    case 1:
      return Pixels.Width * 2u;
    case 3:
      return Pixels.Width * 2u / 3u;
    default:
      return Pixels.Width;
    }
  }
  unsigned paletteCount() const { return Palettes ? Palettes->Height : 0; }
};

StringRef modeName(unsigned Mode) {
  static const char *const Names[] = {"4bpp", "8bpp", "16bpp", "24bpp",
                                      "mixed"};
  return Mode < 5 ? Names[Mode] : "unknown";
}

// One section of a TIM at \p At: its size, place in VRAM and extent, the
// size counting the twelve bytes of its header.
Expected<TIMSection> timSection(StringRef File, uint64_t At, uint64_t &Next) {
  if (At > File.size() || File.size() - At < kSectionHeader)
    return failed("a TIM section runs past the file");
  const auto *S = reinterpret_cast<const uint8_t *>(File.data() + At);
  TIMSection Section;
  const uint32_t Size = read32le(S);
  Section.X = read16le(S + 4);
  Section.Y = read16le(S + 6);
  Section.Width = read16le(S + 8);
  Section.Height = read16le(S + 10);
  Section.At = At + kSectionHeader;
  if (!Section.Width || !Section.Height || Section.X >= kVRAMWidth ||
      Section.Y >= kVRAMHeight || Section.Width > kVRAMWidth - Section.X ||
      Section.Height > kVRAMHeight - Section.Y)
    return failed("a TIM section of " + Twine(Section.Width) + " by " +
                  Twine(Section.Height) + " halfwords at " + Twine(Section.X) +
                  "," + Twine(Section.Y) + " does not fit the frame buffer");
  const uint64_t Expected =
      kSectionHeader + uint64_t(Section.Width) * Section.Height * 2;
  if (Size != Expected)
    return failed("a TIM section says it is " + Twine(Size) +
                  " bytes; its extent makes it " + Twine(Expected));
  if (File.size() - At < Expected)
    return failed("a TIM section runs past the file");
  Next = At + Expected;
  return Section;
}

Expected<TIM> readTIM(StringRef File, uint64_t At) {
  if (At > File.size() || File.size() - At < 8)
    return failed("no TIM header");
  const auto *H = reinterpret_cast<const uint8_t *>(File.data() + At);
  const uint32_t Flags = read32le(H + 4);
  if (read32le(H) != kTIMId || (Flags & ~0xFu) || (Flags & 7) > 4)
    return failed("no TIM header");
  TIM Picture;
  Picture.Mode = Flags & 7;
  uint64_t Next = At + 8;
  if (Flags & 8) {
    Expected<TIMSection> Palettes = timSection(File, Next, Next);
    if (!Palettes)
      return Palettes.takeError();
    Picture.Palettes = *Palettes;
  }
  Expected<TIMSection> Pixels = timSection(File, Next, Next);
  if (!Pixels)
    return Pixels.takeError();
  Picture.Pixels = *Pixels;
  Picture.Size = Next - At;
  // A picture of indices needs a palette of their colours.
  if (Picture.Mode <= 1) {
    const unsigned Colours = Picture.Mode == 0 ? 16 : 256;
    if (!Picture.Palettes)
      return failed("a TIM of " + modeName(Picture.Mode) +
                    " pixels has no palette");
    if (Picture.Palettes->Width < Colours)
      return failed(
          "a TIM of " + modeName(Picture.Mode) + " pixels has palettes of " +
          Twine(Picture.Palettes->Width) + " colours, not " + Twine(Colours));
  }
  if (Picture.Mode == 3 && Picture.Pixels.Width % 3)
    return failed("a TIM of 24-bit pixels is " + Twine(Picture.Pixels.Width) +
                  " halfwords wide, which holds no whole pixels");
  return Picture;
}

// A 16-bit colour of the GPU as red, green, blue and alpha: five bits a
// channel, red lowest; 0x0000 draws nothing.
void colour(uint16_t C, uint8_t *RGBA) {
  const auto Scale = [](unsigned V) { return uint8_t(V << 3 | V >> 2); };
  RGBA[0] = Scale(C & 0x1F);
  RGBA[1] = Scale((C >> 5) & 0x1F);
  RGBA[2] = Scale((C >> 10) & 0x1F);
  RGBA[3] = C == 0 ? 0 : 255;
}

// The picture's pixels as rows of red, green, blue and alpha, with palette
// \p Palette for a picture of indices.
Expected<std::vector<uint8_t>> timPixels(StringRef File, const TIM &Picture,
                                         unsigned Palette) {
  if (Picture.Mode == 4)
    return failed("a TIM of mixed pixels says nothing of their format");
  const unsigned Width = Picture.pixelWidth(), Height = Picture.Pixels.Height;
  std::vector<uint8_t> Out(uint64_t(Width) * Height * 4);
  const auto *P =
      reinterpret_cast<const uint8_t *>(File.data()) + Picture.Pixels.At;
  const uint64_t Row = uint64_t(Picture.Pixels.Width) * 2;
  const uint8_t *Colours = nullptr;
  if (Picture.Mode <= 1) {
    if (Palette >= Picture.paletteCount())
      return failed("the TIM has " + Twine(Picture.paletteCount()) +
                    " palettes, no palette " + Twine(Palette));
    Colours = reinterpret_cast<const uint8_t *>(File.data()) +
              Picture.Palettes->At +
              uint64_t(Palette) * Picture.Palettes->Width * 2;
  }
  for (unsigned Y = 0; Y < Height; ++Y) {
    const uint8_t *Line = P + Y * Row;
    for (unsigned X = 0; X < Width; ++X) {
      uint8_t *Pixel = Out.data() + (uint64_t(Y) * Width + X) * 4;
      switch (Picture.Mode) {
      case 0: {
        const unsigned Index = (Line[X / 2] >> ((X & 1) * 4)) & 0xF;
        colour(read16le(Colours + Index * 2), Pixel);
        break;
      }
      case 1:
        colour(read16le(Colours + Line[X] * 2), Pixel);
        break;
      case 2:
        colour(read16le(Line + X * 2), Pixel);
        break;
      case 3:
        Pixel[0] = Line[X * 3];
        Pixel[1] = Line[X * 3 + 1];
        Pixel[2] = Line[X * 3 + 2];
        Pixel[3] = 255;
        break;
      }
    }
  }
  return Out;
}

// A PNG file of \p Width by \p Height pixels of red, green, blue and alpha,
// its image data in stored deflate blocks.
std::vector<uint8_t> png(const std::vector<uint8_t> &RGBA, unsigned Width,
                         unsigned Height) {
  std::vector<uint8_t> Out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  const auto Put32 = [](std::vector<uint8_t> &B, uint32_t V) {
    for (int Shift = 24; Shift >= 0; Shift -= 8)
      B.push_back(uint8_t(V >> Shift));
  };
  const auto Chunk = [&](const char *Type, const std::vector<uint8_t> &Data) {
    Put32(Out, uint32_t(Data.size()));
    const size_t Start = Out.size();
    Out.insert(Out.end(), Type, Type + 4);
    Out.insert(Out.end(), Data.begin(), Data.end());
    Put32(Out, crc32(ArrayRef(Out).drop_front(Start)));
  };
  std::vector<uint8_t> Header;
  Put32(Header, Width);
  Put32(Header, Height);
  Header.insert(Header.end(), {8, 6, 0, 0, 0});
  Chunk("IHDR", Header);
  // Each row after the filter byte that says it is not filtered.
  std::vector<uint8_t> Rows;
  Rows.reserve((uint64_t(Width) * 4 + 1) * Height);
  for (unsigned Y = 0; Y < Height; ++Y) {
    Rows.push_back(0);
    const auto Line = RGBA.begin() + uint64_t(Y) * Width * 4;
    Rows.insert(Rows.end(), Line, Line + uint64_t(Width) * 4);
  }
  std::vector<uint8_t> Stream = {0x78, 0x01};
  uint32_t A = 1, B = 0;
  for (uint8_t Byte : Rows) {
    A = (A + Byte) % 65521;
    B = (B + A) % 65521;
  }
  for (size_t At = 0; At < Rows.size() || At == 0;) {
    const size_t Take = std::min<size_t>(65535, Rows.size() - At);
    const bool Last = At + Take == Rows.size();
    Stream.push_back(Last ? 1 : 0);
    Stream.push_back(uint8_t(Take));
    Stream.push_back(uint8_t(Take >> 8));
    Stream.push_back(uint8_t(~Take));
    Stream.push_back(uint8_t(~Take >> 8));
    Stream.insert(Stream.end(), Rows.begin() + At, Rows.begin() + At + Take);
    At += Take;
    if (Last)
      break;
  }
  Put32(Stream, B << 16 | A);
  Chunk("IDAT", Stream);
  Chunk("IEND", {});
  return Out;
}

// --- VAG sounds --------------------------------------------------------------

constexpr unsigned kVAGHeader = 0x30, kBlockBytes = 16, kBlockSamples = 28;

struct VAG {
  uint32_t Version = 0, Bytes = 0, Rate = 0;
  std::string Name;
  uint64_t Data = 0;  // where the blocks start
  uint64_t Count = 0; // the blocks the file holds
  uint64_t Size = 0;  // the bytes the sound takes
};

Expected<VAG> readVAG(StringRef File, uint64_t At) {
  if (At > File.size() || File.size() - At < kVAGHeader ||
      File.substr(At, 4) != "VAGp")
    return failed("no VAG header");
  const auto *H = reinterpret_cast<const uint8_t *>(File.data() + At);
  VAG Sound;
  Sound.Version = read32be(H + 4);
  Sound.Bytes = read32be(H + 0x0C);
  Sound.Rate = read32be(H + 0x10);
  Sound.Name = File.substr(At + 0x20, 16)
                   .take_until([](char C) { return C == '\0'; })
                   .str();
  Sound.Data = At + kVAGHeader;
  if (!Sound.Rate || Sound.Rate > object::limits::kMaxSampleRate)
    return failed("a VAG at a sample rate of " + Twine(Sound.Rate) + " Hz");
  if (Sound.Bytes % kBlockBytes)
    return failed("a VAG of " + Twine(Sound.Bytes) +
                  " bytes of blocks, which are 16 bytes each");
  if (File.size() - Sound.Data < Sound.Bytes)
    return failed("a VAG's " + Twine(Sound.Bytes) +
                  " bytes of blocks run past the file");
  Sound.Count = Sound.Bytes / kBlockBytes;
  Sound.Size = kVAGHeader + uint64_t(Sound.Bytes);
  return Sound;
}

// The SPU's ADPCM filters: the share of the last sample and of the one
// before it, in 64ths.
constexpr int kPositive[] = {0, 60, 115, 98, 122};
constexpr int kNegative[] = {0, 0, -52, -55, -60};

Expected<std::vector<int16_t>> vagSamples(StringRef File, const VAG &Sound) {
  std::vector<int16_t> Out;
  Out.reserve(Sound.Count * kBlockSamples);
  int Old = 0, Older = 0;
  for (uint64_t K = 0; K < Sound.Count; ++K) {
    const auto *Block = reinterpret_cast<const uint8_t *>(File.data()) +
                        Sound.Data + K * kBlockBytes;
    unsigned Shift = Block[0] & 0xF;
    const unsigned Filter = (Block[0] >> 4) & 0x7;
    if (Filter > 4)
      return failed("block " + Twine(K) + " names filter " + Twine(Filter) +
                    ", which the SPU does not define");
    // The SPU reads a range of 13 to 15 as 9.
    if (Shift > 12)
      Shift = 9;
    for (unsigned S = 0; S < kBlockSamples; ++S) {
      const int Nibble = (Block[2 + S / 2] >> ((S & 1) * 4)) & 0xF;
      const int T = int16_t(uint16_t(Nibble << 12)) >> Shift;
      int Sample =
          T + ((Old * kPositive[Filter] + Older * kNegative[Filter] + 32) >> 6);
      Sample = std::clamp(Sample, -0x8000, 0x7FFF);
      Older = Old;
      Old = Sample;
      Out.push_back(int16_t(Sample));
    }
  }
  return Out;
}

// A WAV file of 16-bit samples, \p Channels of them interleaved.
std::vector<uint8_t> wav(const std::vector<int16_t> &Samples, unsigned Channels,
                         uint32_t Rate) {
  std::vector<uint8_t> Out;
  const auto Put = [&](uint32_t V, unsigned Bytes) {
    for (unsigned K = 0; K < Bytes; ++K)
      Out.push_back(uint8_t(V >> (8 * K)));
  };
  const uint32_t Data = uint32_t(Samples.size() * 2);
  Out.insert(Out.end(), {'R', 'I', 'F', 'F'});
  Put(36 + Data, 4);
  Out.insert(Out.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
  Put(16, 4);
  Put(1, 2); // PCM
  Put(Channels, 2);
  Put(Rate, 4);
  Put(Rate * Channels * 2, 4);
  Put(Channels * 2, 2);
  Put(16, 2);
  Out.insert(Out.end(), {'d', 'a', 't', 'a'});
  Put(Data, 4);
  for (int16_t S : Samples)
    Put(uint16_t(S), 2);
  return Out;
}

// --- Finding them within a file
// -----------------------------------------------

struct Found {
  uint64_t At = 0;
  std::optional<TIM> Picture;
  std::optional<VAG> Sound;
};

// Every TIM and VAG whose header and sections hold, at most \p Max of them.
std::vector<Found> scan(StringRef File, unsigned Max, bool &More) {
  std::vector<Found> Out;
  More = false;
  for (uint64_t At = 0; At + 8 <= File.size(); ++At) {
    const char C = File[At];
    if (C == 'V' && File.substr(At, 4) == "VAGp") {
      if (Expected<VAG> Sound = readVAG(File, At)) {
        if (Out.size() == Max) {
          More = true;
          break;
        }
        Out.push_back({At, std::nullopt, *Sound});
        At += Sound->Size - 1;
      } else {
        consumeError(Sound.takeError());
      }
    } else if (C == 0x10 && (At % 4) == 0 &&
               read32le(File.data() + At) == kTIMId) {
      if (Expected<TIM> Picture = readTIM(File, At)) {
        if (Out.size() == Max) {
          More = true;
          break;
        }
        Out.push_back({At, *Picture, std::nullopt});
        At += Picture->Size - 1;
      } else {
        consumeError(Picture.takeError());
      }
    }
  }
  return Out;
}

std::string pictureText(const TIM &Picture) {
  std::string Text = std::to_string(Picture.pixelWidth()) + " by " +
                     std::to_string(Picture.Pixels.Height) + " pixels of " +
                     modeName(Picture.Mode).str();
  if (Picture.paletteCount())
    Text += ", " + std::to_string(Picture.paletteCount()) + " palette" +
            (Picture.paletteCount() == 1 ? "" : "s");
  return Text;
}

std::string soundText(const VAG &Sound) {
  return std::to_string(Sound.Count * kBlockSamples) + " samples at " +
         std::to_string(Sound.Rate) + " Hz" +
         (Sound.Name.empty() ? std::string() : ", named " + Sound.Name);
}

// The file a media item decodes to: a picture with palette \p Palette, or
// a sound.
Expected<std::vector<uint8_t>> decoded(StringRef File, const Found &Item,
                                       unsigned Palette) {
  if (Item.Picture) {
    Expected<std::vector<uint8_t>> Pixels =
        timPixels(File, *Item.Picture, Palette);
    if (!Pixels)
      return Pixels.takeError();
    return png(*Pixels, Item.Picture->pixelWidth(),
               Item.Picture->Pixels.Height);
  }
  Expected<std::vector<int16_t>> Samples = vagSamples(File, *Item.Sound);
  if (!Samples)
    return Samples.takeError();
  return wav(*Samples, 1, Item.Sound->Rate);
}

} // namespace

bool isPlayStationMedia(StringRef File) {
  if (File.substr(0, 4) == "VAGp") {
    Expected<VAG> Sound = readVAG(File, 0);
    if (Sound)
      return true;
    consumeError(Sound.takeError());
    return false;
  }
  Expected<TIM> Picture = readTIM(File, 0);
  if (Picture)
    return true;
  consumeError(Picture.takeError());
  return false;
}

Error inspectPlayStationMedia(StringRef File, Report &Out) {
  if (File.substr(0, 4) == "VAGp") {
    Expected<VAG> Sound = readVAG(File, 0);
    if (!Sound)
      return Sound.takeError();
    Out.Summary["format"] = "ps-vag";
    Out.Summary["profile"] = "vagp";
    Out.Summary["file_kind"] = "sound";
    Out.tables({{"sounds", "Sounds"}});
    if (Out.wants("sounds")) {
      Field Row{"vag.sound", Sound->Name.empty() ? "sound" : Sound->Name,
                std::to_string(Sound->Rate),
                "Mono, " + soundText(*Sound) + ", version " +
                    hex(Sound->Version)};
      Row.Encoding = Out.fileSpan(Sound->Data, Sound->Bytes);
      Row.Evidence = json::Object{{"extract_member", 0}, {"format", "wav"}};
      Out.add(std::move(Row));
    }
    return Error::success();
  }
  Expected<TIM> Picture = readTIM(File, 0);
  if (!Picture)
    return Picture.takeError();
  Out.Summary["format"] = "ps-tim";
  Out.Summary["profile"] = modeName(Picture->Mode).str();
  Out.Summary["file_kind"] = "image";
  Out.tables({{"pictures", "Pictures"}});
  if (Out.wants("pictures")) {
    const unsigned Count = std::max(1u, Picture->paletteCount());
    for (unsigned K = 0; K < Count; ++K) {
      Field Row{"tim.picture." + std::to_string(K),
                Picture->Mode <= 1 ? "palette " + std::to_string(K)
                                   : std::string("picture"),
                std::to_string(Picture->pixelWidth()) + "x" +
                    std::to_string(Picture->Pixels.Height),
                pictureText(*Picture) + ", at " +
                    std::to_string(Picture->Pixels.X) + "," +
                    std::to_string(Picture->Pixels.Y) + " in VRAM"};
      Row.Encoding =
          Out.fileSpan(Picture->Pixels.At, uint64_t(Picture->Pixels.Width) *
                                               Picture->Pixels.Height * 2);
      if (Picture->Mode == 4)
        Row.Evidence = json::Object{
            {"extract_refused",
             "a TIM of mixed pixels says nothing of their format"}};
      else
        Row.Evidence = json::Object{{"extract_member", K}, {"format", "png"}};
      Out.add(std::move(Row));
      if (Picture->Mode > 1)
        break;
    }
  }
  return Error::success();
}

Error inspectPlayStationMediaScan(StringRef File, Report &Out) {
  Out.tables({{"media", "PlayStation Media"}});
  bool More = false;
  const std::vector<Found> Items =
      scan(File, object::limits::kMaxMediaItems, More);
  if (More)
    Out.diagnostic("media.unlisted",
                   "the file holds more than " +
                       std::to_string(object::limits::kMaxMediaItems) +
                       " pictures and sounds; the rest are not listed");
  uint64_t Index = 0;
  for (const Found &Item : Items) {
    if (Out.stopped())
      return Error::success();
    Field Row{"media." + std::to_string(Index), hex(Item.At),
              Item.Picture ? "TIM" : "VAG",
              Item.Picture ? pictureText(*Item.Picture)
                           : soundText(*Item.Sound)};
    Row.Encoding = Out.fileSpan(Item.At, Item.Picture ? Item.Picture->Size
                                                      : Item.Sound->Size);
    Row.Evidence = json::Object{{"index", Index},
                                {"extract_member", Index},
                                {"format", Item.Picture ? "png" : "wav"}};
    ++Index;
    Out.add(std::move(Row));
  }
  return Error::success();
}

Expected<std::vector<uint8_t>> decodePlayStationMedia(StringRef File,
                                                      const json::Value &Member,
                                                      bool WithinFile) {
  const std::optional<int64_t> Index = Member.getAsInteger();
  if (!Index || *Index < 0)
    return failed(WithinFile ? "Choose a media item by its index in the "
                               "media table"
                             : "Choose a picture by its palette, or the "
                               "sound by 0");
  if (WithinFile) {
    bool More = false;
    const std::vector<Found> Items =
        scan(File, object::limits::kMaxMediaItems, More);
    if (uint64_t(*Index) >= Items.size())
      return failed("The media table lists no item " + Twine(*Index));
    return decoded(File, Items[*Index], 0);
  }
  Found Item;
  if (File.substr(0, 4) == "VAGp") {
    Expected<VAG> Sound = readVAG(File, 0);
    if (!Sound)
      return Sound.takeError();
    if (*Index != 0)
      return failed("A VAG holds one sound, 0");
    Item.Sound = *Sound;
  } else {
    Expected<TIM> Picture = readTIM(File, 0);
    if (!Picture)
      return Picture.takeError();
    if (Picture->Mode > 1 && *Index != 0)
      return failed("A TIM without a palette holds one picture, 0");
    Item.Picture = *Picture;
  }
  return decoded(File, Item, unsigned(*Index));
}

} // namespace neverd::object
