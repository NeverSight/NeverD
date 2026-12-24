//===- NeverDCAPIInstructionSearch.cpp - Instruction sequence search -----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Search an image's code for a sequence of instructions a pattern
/// describes (neverd/decode/InstructionPattern.h). Executable ranges are
/// decoded in address order from each known function entry, a bounded step
/// a request; a sequence lies within one run of decoded instructions that
/// no function entry or undecoded range parts.
//===----------------------------------------------------------------------===//

#include "JSONText.h"
#include "SessionImpl.h"

#include "neverd/decode/InstructionPattern.h"
#include "neverd/sdk/Limits.h"

#include "llvm/ADT/StringExtras.h"

using namespace neverd;
using namespace neverd::sdk;

llvm::json::Object
neverd::sdk::searchNativeInstructions(Session &S, llvm::StringRef Text,
                                      std::optional<va_t> From, bool Backward,
                                      size_t Limit) {
  llvm::Expected<InstructionPattern> Parsed = InstructionPattern::parse(Text);
  if (!Parsed)
    throw std::invalid_argument(llvm::toString(Parsed.takeError()));
  const InstructionPattern &Pattern = *Parsed;
  if (Pattern.readsTypedOperands() && !givesTypedOperands(S.Img.Arch))
    throw std::invalid_argument(
        "Operand classes, values and names need an x86 or ARM image; match "
        "mnemonics and operand text on this one");
  if (!S.synchronizeFunctions())
    throw std::invalid_argument("Cannot synchronize native function entries");
  auto &Search = S.InstructionSearch;
  std::vector<va_t> Seeds;
  if (S.Img.Entry)
    Seeds.push_back(S.Img.Entry);
  for (const auto &F : S.Functions)
    Seeds.push_back(F.Entry);
  llvm::sort(Seeds);
  Seeds.erase(std::unique(Seeds.begin(), Seeds.end()), Seeds.end());
  // Another pattern, or other function entries, which part the runs
  // otherwise, start the search anew.
  if (!Search.Initialized || Search.Pattern != Text || Search.Seeds != Seeds) {
    Search = {};
    Search.Pattern = Text.str();
    Search.Seeds = std::move(Seeds);
    Search.FunctionRevision = S.FunctionListRevision;
    for (size_t N = 0; N < S.Img.Segments.size(); ++N)
      if (S.Img.Segments[N].isExecutable() && !S.Img.Segments[N].Data.empty())
        Search.Segments.push_back(N);
    llvm::stable_sort(Search.Segments, [&](size_t A, size_t B) {
      return S.Img.Segments[A].VA < S.Img.Segments[B].VA;
    });
    Search.Initialized = true;
  }
  // A name: a function's at its entry, an import's at its slot or its stub.
  const auto Named = [&](va_t Address, llvm::StringRef Glob) {
    if (const std::optional<size_t> Index = S.functionIndexAt(Address))
      if (matchesGlob(Glob, llvm::StringRef(S.Functions[*Index].Name).lower()))
        return true;
    const Import *Imported = S.Img.findImportAt(Address);
    return Imported &&
           matchesGlob(Glob, llvm::StringRef(Imported->Name).lower());
  };
  // Try the instructions of the run not yet tried as a sequence's first:
  // those with as many after them as a match spans at most, or all of them
  // once the run has ended.
  const auto Match = [&](bool Ended) {
    const size_t Reach = Pattern.reach();
    while (Search.Tried < Search.Run.size() &&
           (Ended || Search.Run.size() - Search.Tried >= Reach)) {
      if (auto Taken = Pattern.matchAt(Search.Run, Search.Tried, Named)) {
        if (Search.Matches.size() >= kMaxInstructionSearchMatches)
          throw std::invalid_argument(
              "The pattern matches more than a million sequences; narrow "
              "it");
        NativeInstructionSearch::Match M;
        for (size_t Index : *Taken)
          M.Instructions.push_back(
              {Search.Run[Index].Address, Search.Texts[Index]});
        const PatternInstruction &Last = Search.Run[Taken->back()];
        M.End = Last.Address + Last.Size;
        Search.Matches.emplace(Search.Run[Search.Tried].Address, std::move(M));
      }
      ++Search.Tried;
    }
    if (Ended) {
      Search.Run.clear();
      Search.Texts.clear();
      Search.Tried = 0;
    } else if (Search.Tried >= kInstructionSearchStepInstructions) {
      // What no later sequence begins in is dropped.
      Search.Run.erase(Search.Run.begin(), Search.Run.begin() + Search.Tried);
      Search.Texts.erase(Search.Texts.begin(),
                         Search.Texts.begin() + Search.Tried);
      Search.Tried = 0;
    }
  };
  const auto NextPC = [&]() -> std::optional<va_t> {
    if (Search.Segment >= Search.Segments.size())
      return {};
    return S.Img.Segments[Search.Segments[Search.Segment]].VA + Search.Offset;
  };
  Decoder D;
  if (!D.init(S.Img))
    throw std::invalid_argument("The native decoder is unavailable");
  size_t Work = 0, Bytes = 0;
  while (Search.Segment < Search.Segments.size() &&
         Work < kInstructionSearchStepInstructions &&
         Bytes < kInstructionSearchStepBytes) {
    const auto &Seg = S.Img.Segments[Search.Segments[Search.Segment]];
    const size_t End =
        static_cast<size_t>(std::min<uint64_t>(Seg.Size, Seg.Data.size()));
    if (Search.Offset >= End) {
      Match(/*Ended=*/true);
      ++Search.Segment;
      Search.Offset = 0;
      continue;
    }
    const va_t PC = Seg.VA + Search.Offset;
    if (Backward && From && PC >= *From)
      break;
    // A function entry parts the runs: no sequence spans two functions.
    if (std::binary_search(Search.Seeds.begin(), Search.Seeds.end(), PC))
      Match(/*Ended=*/true);
    const auto Seed =
        std::upper_bound(Search.Seeds.begin(), Search.Seeds.end(), PC);
    const size_t Available =
        Seed != Search.Seeds.end() && *Seed < Seg.VA + End
            ? std::min<size_t>(End - Search.Offset, *Seed - PC)
            : End - Search.Offset;
    DecodedInsn I{};
    const bool Mode = D.selectMode(S.Img, PC);
    const int Size = Mode ? D.decodeOne(Seg.Data.data() + Search.Offset,
                                        std::min<size_t>(16, Available), PC, I)
                          : 0;
    if (Size <= 0 || !S.Img.isCodeRange(PC, Size)) {
      // Resume only at an independently known function entry, as the
      // immediate search does: instruction boundaries are not guessed.
      Match(/*Ended=*/true);
      const auto Resume = Seed != Search.Seeds.end() && *Seed < Seg.VA + End
                              ? *Seed
                              : Seg.VA + End;
      if (Search.Gaps.size() < kMaxImmediateSearchGaps)
        Search.Gaps.push_back(
            {PC, Resume, Mode ? "decode_failed" : "unknown_instruction_mode"});
      Search.Offset = static_cast<size_t>(Resume - Seg.VA);
      ++Work;
      continue;
    }
    const bool Wanted =
        Pattern.mentions(llvm::StringRef(I.Raw->mnemonic).lower());
    Search.Run.push_back(describeInstruction(D, I, S.Img.Arch, Wanted));
    Search.Texts.push_back(Wanted
                               ? (llvm::StringRef(I.Raw->mnemonic) +
                                  (I.Raw->op_str[0] ? " " : "") + I.Raw->op_str)
                                     .str()
                               : std::string());
    Match(/*Ended=*/false);
    Search.Offset += Size;
    Bytes += Size;
    Search.Bytes += Size;
    ++Work;
    if (Search.Bytes > kMaxImmediateSearchCodeBytes)
      throw std::invalid_argument("The search exceeds 512 MiB of decoded code");
  }
  if (Search.Segment >= Search.Segments.size() && !Search.Complete) {
    Match(/*Ended=*/true);
    Search.Complete = true;
  }
  const auto Progress = NextPC();
  const bool BuildingBackward = Backward && !Search.Complete &&
                                (!From || (Progress && *Progress < *From));
  llvm::json::Array Items;
  const auto Add = [&](const auto &Hit) {
    llvm::json::Array Instructions;
    std::string Context;
    for (const auto &[Address, Line] : Hit.second.Instructions) {
      Instructions.push_back(
          llvm::json::Object{{"addr", vaHex(Address)}, {"text", Line}});
      Context += (Context.empty() ? "" : "; ") + Line;
    }
    Items.push_back(
        llvm::json::Object{{"addr", vaHex(Hit.first)},
                           {"end", vaHex(Hit.second.End)},
                           {"context", jsonSafeText(Context)},
                           {"instructions", std::move(Instructions)}});
  };
  bool More = false;
  const auto &Hits = Search.Matches;
  if (!BuildingBackward && Backward) {
    auto I = From ? Hits.lower_bound(*From) : Hits.end();
    while (I != Hits.begin() && Items.size() < Limit)
      Add(*--I);
    More = I != Hits.begin();
  } else if (!BuildingBackward) {
    auto I = From ? Hits.upper_bound(*From) : Hits.begin();
    while (I != Hits.end() && Items.size() < Limit)
      Add(*I++);
    More = I != Hits.end();
  }
  const bool Building =
      BuildingBackward || (!Backward && Items.empty() && !Search.Complete);
  const bool Complete = !Building && (Backward || Search.Complete) && !More;
  llvm::json::Array Gaps;
  for (const auto &G : Search.Gaps)
    Gaps.push_back(llvm::json::Object{
        {"from", vaHex(G.From)}, {"to", vaHex(G.To)}, {"reason", G.Reason}});
  llvm::json::Object Reply{{"complete", Complete},
                           {"building", Building},
                           {"decoded_bytes", Search.Bytes},
                           {"coverage", Search.Gaps.empty()
                                            ? "decoded_executable_ranges"
                                            : "partial"},
                           {"undecoded_ranges", std::move(Gaps)}};
  Reply["next_address"] =
      !Items.empty() && !Complete
          ? llvm::json::Value(
                Items.back().getAsObject()->getString("addr")->str())
          : llvm::json::Value(nullptr);
  Reply["progress_address"] = Progress ? llvm::json::Value(vaHex(*Progress))
                                       : llvm::json::Value(nullptr);
  Reply["items"] = std::move(Items);
  return Reply;
}
