# Structured exits in HighC and LLVMC

A jump can disappear when a guard, loop edge or fallthrough reaches the
same statement with the same values in the same exception scope. A jump
count alone cannot establish that the new listing is better.

## Reading a guard

When the last test of a loop chooses between more work followed by
`continue` and an immediate `break`, HighC can put the break first.
The work then stays at loop-body depth. Reaching the closing brace retries
the loop, so the missing `continue` is intentional. A branch that carries
assignments must still perform them on the path that owns them.

- [HighC statement writer](../lib/backend/c/HighC/HighCStmtWriter.cpp) and
  [LLVMC function writer](../lib/backend/c/LLVMC/LLVMCFuncWriter.cpp)
  can keep a short transfer on the same line as its test. Selecting the
  transfer can still lead to a different instruction from selecting the
  condition. The two views need not choose identical layouts.
- [HighC Itanium calls](../lib/backend/c/HighC/HighCItaniumExceptions.cpp)
  can share a failure transfer without sharing the calls' argument records
  or successful results. A landing address and the first visible cleanup
  need not coincide. A label followed by an empty statement can therefore
  be necessary even when no expression prints at that address.
- In LLVMC a private action can stay under its guard. A probe in a protected
  search loop must stay inside the same try as its retry path. An ordinary
  exit and a local unwind can require different copies or flag updates
  even if the next visible statement is the same.

## Following an edge

Start with what has to run on the way to the next statement.

- A retry may have a test at the bottom. In
  [source regions](../lib/ir/SourceRegions.cpp), moving the declaration
  of a saved decision out of the loop does not move the test itself.
  A `continue` that bypassed the test must still bypass it. A decision
  already consumed at entry can serve as the retry test only if the
  loop does not need the old value.
- When a jump skips checks but not protected work, the
  [HighIR guard](../lib/ir/high/structure/HighCFSimplifyIfElse.cpp)
  keeps those checks inside the try. On an exceptional edge, copying
  the exception object is not enough: the selector and the order of
  the copies matter too. A cleanup that reloads a spill after a call
  cannot move the read ahead of that call. When two protected calls
  share a failure path, each successful call still owns the copies of
  its result. A failed call must not make another arm run.
- In [LLVMC regions](../lib/backend/c/LLVMC/LLVMCSourceRegions.cpp),
  a guard can keep a private action on one path and let the other fall
  through. A return through a PHI must use the value from that incoming
  edge. A shared handler still needs an entry for its other callers.
  In a split try, keep a label for a branch that skips the first block,
  not for the ordinary call that enters the function.
- In either view several short numeric `case` labels on one line name
  the same action. A new action starts a new line. This is a
  [layout choice](../lib/backend/c/CSwitchLabels.h), not evidence of
  a missing case or a deleted transfer.

For small examples compare
[TheRetryCopiesCanFollowAnExitGuard](../unittests/lift/core/SourceRegionsTests.cpp),
[AJumpSkipsTheChecksButNotTheProtectedWork](../unittests/lift/core/HighControlFlowSemanticsTests.cpp)
and
[NormalLiteralCanSkipTheHandlerBeforeTheJoin](../unittests/lift/eh/SEHSharedTryLayoutTests.cpp).

## Checking a change

Compare the same function in both views. Trace the successful and failing
paths separately, including side effects and incoming values. Count jumps
and labels separately, then check indentation and duplicated work. A new
missing label or a rejected function is not a reduction.

For examples, see the source spans in
[ShortLoopTransfersKeepTheirOwnSourceSpans](../unittests/lift/core/CSourcePresentationTests.cpp),
the landing entries in
[ADetachedRelayCanJoinALaterPeerButNotItsWork](../unittests/lift/eh/ItaniumHandlerBodiesTests.cpp)
and the protected loop in
[OneSearchKeepsItsProbeAndItsBackEdgeInTheTry](../unittests/lift/eh/SEHSharedTryLayoutTests.cpp).
See the [incremental test workflow](testing.md#incremental-ctest-workflow).
