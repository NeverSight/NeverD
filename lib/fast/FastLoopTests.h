//===- FastLoopTests.h - The test a loop goes round on ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A compiler that knows a loop runs at least once moves the loop's test
/// from its head to its end: `for (i = 0; i < 32; i++)` becomes a block that
/// ends with `if (i != 32) goto head`. Where it does not know, it tests once
/// before the loop and again at the end. The text of such a loop can open
/// with the test again, `while (i != 32) {`, where two things hold. The test
/// at the end can be said of what the registers hold where the head starts
/// the next time round, which is what they hold when the last block ends.
/// And the test so said is known of every way into the loop: it sends the
/// loop round, so that asking it there changes nothing, or it is the very
/// test that decides whether the loop is entered, which the loop's own then
/// stands for. This finds the loops both hold of and the test of each, as a
/// value over what the head is entered with; what the text makes of them is
/// the printer's.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTLOOPTESTS_H
#define NEVERD_LIB_FAST_FASTLOOPTESTS_H

#include "FastEvaluate.h"
#include "FastFlow.h"
#include "FastGraph.h"
#include "FastStructure.h"
#include "FastValue.h"

#include <cstdint>
#include <vector>

namespace neverd::fast {

/// The test one loop goes round on.
struct LoopTest {
  /// The loop's head and the block its one edge back to the head leaves.
  uint32_t Head = NoBlock;
  uint32_t Latch = NoBlock;
  /// The condition of the branch that ends Latch, over what the registers
  /// hold where Head starts.
  Value Test = NoValue;
  /// The loop goes round where the condition fails.
  bool Fails = false;
  /// NoBlock where every block that enters the loop leaves the registers
  /// so that the test sends it round. Else the block that ends with the
  /// test that decides whether the loop is entered, which is this test as
  /// the registers stand there: the loop is entered exactly where its test
  /// would send it round.
  uint32_t Guard = NoBlock;
  /// The one block the way from Guard to the loop passes, which runs
  /// straight on into the loop's head; NoBlock where that way leads to the
  /// head itself.
  uint32_t Enters = NoBlock;
  /// Where a test decides it: the way past the loop and the way out of the
  /// loop each lead to a block that only returns, another for each, and
  /// the two return one value where the loop is not gone round.
  bool OneReturn = false;
  /// Or: the block the two ways first come to, each through blocks that
  /// hold no statement and lead one way on, where every register read from
  /// there on holds the same either way as long as the loop is not gone
  /// round. NoBlock for none.
  uint32_t Joins = NoBlock;
};

/// Finds, into \p Tests, the loops of the function whose one edge back to
/// the head leaves a block that ends with a test of registers and numbers
/// alone, sends one way to the head and the other out of the loop, and is
/// known of each time the loop is entered from outside: it sends the loop
/// round as every block that enters it leaves the registers, or it is the
/// test that decides whether the loop is entered at all. The values of the
/// tests are new in \p Values.
void findLoopTests(const FunctionGraph &Graph, const FunctionBody &Body,
                   const FunctionStructure &Structure, const FunctionFlow &Flow,
                   ValueGraph &Values, std::vector<LoopTest> &Tests);

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_FASTLOOPTESTS_H
