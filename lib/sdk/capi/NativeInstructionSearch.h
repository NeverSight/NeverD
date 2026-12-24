//===- NativeInstructionSearch.h - Per-image instruction search ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The state of a search for an instruction sequence over an image's code:
/// where its decoding stands, the matches found so far, and the pattern
/// they are of. A search goes on from one request to the next.
//===----------------------------------------------------------------------===//

#pragma once
#include "neverd/Common.h"
#include "neverd/decode/InstructionPattern.h"

#include "llvm/ADT/StringRef.h"
#include "llvm/Support/JSON.h"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace neverd::sdk {
struct Session;
/// One page of the sequences \p Pattern matches, as neverd_search_page
/// describes it; std::invalid_argument for what is no search.
llvm::json::Object searchNativeInstructions(Session &, llvm::StringRef Pattern,
                                            std::optional<va_t> From,
                                            bool Backward, size_t Limit);
struct NativeInstructionSearch {
  struct Gap {
    va_t From, To;
    std::string Reason;
  };
  /// The instructions the pattern's steps took, each with its text.
  struct Match {
    va_t End = 0;
    std::vector<std::pair<va_t, std::string>> Instructions;
  };
  /// The pattern the state is of; another one starts the search anew.
  std::string Pattern;
  bool Initialized = false, Complete = false;
  uint64_t FunctionRevision = 0;
  std::vector<va_t> Seeds;
  std::vector<size_t> Segments;
  size_t Segment = 0, Offset = 0;
  uint64_t Bytes = 0;
  std::vector<Gap> Gaps;
  /// The matches by their first instruction's address.
  std::map<va_t, Match> Matches;
  /// The instructions decoded since the last function entry or gap, with
  /// their texts, and how many of them were tried as a sequence's first.
  std::vector<PatternInstruction> Run;
  std::vector<std::string> Texts;
  size_t Tried = 0;
};
} // namespace neverd::sdk
