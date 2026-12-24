//===- COFFSEHStates.cpp - Code behind a jump out of a __try --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Finds the landings Clang would leave in the `__try` they were jumped out
/// of, and prints what takes them out of it.
//===----------------------------------------------------------------------===//

#include "COFFSEHStates.h"

#include "llvm/ADT/BitVector.h"

namespace neverd::c_stub {

unsigned SEHStateFlow::add(bool Raises) {
  Points.emplace_back().Raises = Raises;
  return static_cast<unsigned>(Points.size() - 1);
}

void SEHStateFlow::go(unsigned From, unsigned To, bool LeavesATry) {
  if (LeavesATry)
    Points[To].Landing = true;
  else
    Points[From].Next.push_back(To);
}

std::vector<unsigned> SEHStateFlow::landings() const {
  // The points whose state is right, or does not matter because nothing they
  // lead to raises before another state is set.
  llvm::BitVector Settled(Points.size());
  // Settles what \p Work leads to, and says whether any of it may raise.
  const auto Settle = [&](std::vector<unsigned> Work) {
    bool Raises = false;
    while (!Work.empty()) {
      const unsigned At = Work.back();
      Work.pop_back();
      if (Settled.test(At))
        continue;
      Settled.set(At);
      Raises |= Points[At].Raises;
      Work.insert(Work.end(), Points[At].Next.begin(), Points[At].Next.end());
    }
    return Raises;
  };
  Settle(Entries);
  std::vector<unsigned> Reset;
  for (unsigned At = 0; At < Points.size(); ++At)
    if (Points[At].Landing && Settle({At}))
      Reset.push_back(At);
  return Reset;
}

void writeSEHStateReset(llvm::raw_ostream &OS, int Indent) {
  writeCIndentedSnippet(OS,
                        (ClangWinEH +
                         "/* out of the __try jumped out of, for Clang */\n"
                         "__try { } __except (0) { }\n#endif\n")
                            .str(),
                        Indent);
}

} // namespace neverd::c_stub
