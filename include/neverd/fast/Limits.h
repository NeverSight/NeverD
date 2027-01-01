//===- Limits.h - Fast decompile bounds -----------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Bounds of the fast decompile route.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_FAST_LIMITS_H
#define NEVERD_FAST_LIMITS_H

#include <cstddef>
#include <cstdint>

namespace neverd::fast::limits {

/// Instructions one function may decode. A walk that reaches the bound has
/// run into data or another function's code, and the function is left out.
inline constexpr size_t kMaxFunctionInstructions = size_t{1} << 20;
/// At most eight extra decodes per walk to verify that two x64 store
/// streams rejoin. Each check reads one instruction on either side.
inline constexpr size_t kMaxStoreEntryChecks = 4;
/// The words an ARM function's instructions read by an offset from the
/// program counter that its walk remembers, to end a path that runs into
/// one right after a call. A function that reads more keeps the first.
inline constexpr size_t kMaxFunctionLiterals = 4096;
/// Calls of one function's walk whose path ended only because the function
/// they call was found never to return, looked at again once the rest of the
/// function is known; any beyond end their paths as found.
inline constexpr size_t kMaxInferredEnds = 64;

/// Initial reach of the single-mode start bitmap in bytes. A dense walk
/// can grow it one word at a time until a distant start needs the map.
inline constexpr uint64_t kWalkBitmapBytes = uint64_t{1} << 16;

/// On smaller graphs short climbs cost less than building and restoring
/// one extra link per reachable block. Both walks reach the same ancestor.
inline constexpr size_t kMinDominatorJumpBlocks = 128;

/// Target operations per chunk of a walk. One instruction can require
/// more and always stays together.
inline constexpr size_t kWalkChunkOperations = 1024;

/// Chunks kept for the next function on each worker. The active walk
/// can still grow to the full instruction limit.
inline constexpr size_t kRetainedWalkChunks = 1;

/// One table of short lifts per reading. The i386 decoder uses
/// a smaller table. Adjacent slots let recurring forms with the same
/// index share the bucket even when their full encodings differ.
inline constexpr unsigned kX86TemplateIndexBits = 9;
inline constexpr unsigned kMinWideTemplateIndexBits = 6;
inline constexpr unsigned kWideTemplateIndexBits = 13;
/// A viewer may keep one small x64 table until its inventory is released.
inline constexpr unsigned kX64ViewTemplateIndexBits = 11;
inline constexpr size_t kScalarTemplateWays = 4;

/// Bytes of an image's code for each slot of its table of x86-64 lifts,
/// whose index has no fewer and no more bits than the limits above.
inline constexpr size_t kX64TemplateCodeBytes = 4;

/// One part in this many of a table with fewer slots than that takes a
/// lift the first time it is seen. The others wait for one that recurs.
inline constexpr size_t kX64TemplateOpenShare = 4;

/// Include integer shifts with their flag writes.
/// Longer sequences still lift normally without occupying a slot.
inline constexpr size_t kMaxTemplateOps = 24;

/// Include the address updates and both accesses of an AArch64 pair.
/// Longer sequences use the ordinary walk's storage.
inline constexpr size_t kMaxAArch64TemplateOps = 12;

/// Bound the walk through blocks, statements and expressions that use
/// the high bytes of an argument. Longer walks keep the machine width.
inline constexpr unsigned kMaxParameterSliceWork = 4096;
inline constexpr unsigned kMaxParameterSliceDepth = 32;

/// Keep short sequences of stack stores in a vector. For large frames an
/// ordered index avoids scanning every earlier slot on each store.
inline constexpr size_t kMaxLinearFrameSlots = 128;

/// Larger walks need not keep their graph and printing buffers on a
/// worker once it has moved on to smaller functions.
inline constexpr size_t kRetainedListingInstructions = size_t{1} << 10;

/// Keep at most one exceptionally large listing across argument rounds.
/// Smaller bodies can share their worker's storage with the next function.
inline constexpr size_t kLargeListingInstructions = size_t{1} << 16;

/// Estimate for preallocating a large listing. A statement often
/// needs a line for a temporary as well as the side effect itself.
/// This is a reserve hint, never a limit on emitted text.
inline constexpr size_t kLargeStatementBytes = 96;
/// Bound speculative space when most of a large body's stores disappear.
inline constexpr size_t kMaxListingReserveBytes = size_t{8} << 20;

/// Bytes of finished function texts a whole-image reading keeps in memory;
/// those that would pass it wait in a temporary file until all are written
/// (FastTextStore.h).
inline constexpr size_t kHeldTextBytes = size_t{16} << 20;

/// Bytes of packed walks and evaluated bodies a whole-image reading keeps from
/// one pass to the next, which reads the functions past it again
/// (FastKept.h): all those of some 45 MB of code.
inline constexpr size_t kKeptReadingBytes = size_t{512} << 20;
/// One unrestricted local listing keeps at most this many packed bytes
/// between its summary and its text. A larger body is read again.
inline constexpr size_t kLocalKeptReadingBytes = size_t{1} << 20;
/// What it keeps for each byte of a larger image's code, where that is more:
/// about half of them. Below a quarter, walking every function first costs
/// more than it saves.
inline constexpr size_t kKeptBytesPerCodeByte = 6;
/// How many times its packed size a reading was seen to take as it is, at
/// most. Where not even that share of one is left, it is not packed to see.
inline constexpr size_t kMostPackedTimes = 5;

/// Functions below which the route runs on the calling thread.
inline constexpr size_t kMinParallelFunctions = 16;

/// Code for each worker of a small image. One more costs what reading a few
/// functions does: a stack and tables of its own.
inline constexpr uint64_t kCodeBytesPerWorker = 4096;

/// Amortize dispatching independent index builds on large inventories.
inline constexpr size_t kMinParallelIndexFunctions = 256;

/// Full visits dispatch estimated spans of this size or larger separately.
/// This must be a power of two to divide the size buckets exactly.
inline constexpr uint64_t kSeparateWalkBytes = 256;
/// Nearby shorter walks a worker can take with a single queue operation.
inline constexpr size_t kShortWalkBatch = 8;

/// Adjacent callers inspected together when a pass changes callee facts.
inline constexpr size_t kCallersPerPiece = 256;

/// Scan contiguous call facts while short chains usually settle. Beyond
/// this many scans, index readers and follow changes to convergence.
inline constexpr unsigned kDenseCallRounds = 8;

/// The bytes of data one worker looks through at a time for the words that
/// hold a function's entry; a multiple of any address's width.
inline constexpr size_t kDataScanPieceBytes = size_t{1} << 20;

/// Bodies a first page may follow before amortizing the work over a full read.
inline constexpr size_t kMaxViewDependencies = 512;

/// Decoded instructions across all passes of one foreground page request.
inline constexpr size_t kMaxViewInstructions = size_t{1} << 17;

/// A speculative local preview shares this allowance across the summary
/// and text walks. A missed preview must not hold up the owner's next read.
inline constexpr size_t kMaxPreviewInstructions = size_t{1} << 12;

/// Distinct exact pages retained per session. An unrestricted request then
/// amortizes setup over a whole-image read. A bounded reader reuses slots.
inline constexpr size_t kMaxIndependentViewFunctions = 16;

/// Slots the index of a function's values starts with; a power of two. The
/// index doubles as a function needs more.
inline constexpr size_t kInitialValueIndexSlots = 128;

/// Keep a worker's usual value storage across functions. A small walk
/// following a large one can give back both the nodes and their index.
inline constexpr size_t kRetainedValueNodes = 4096;

/// Bytes of a register file found by table: the cell of each byte below
/// this is looked up directly, and a byte above it among the cells' ranges.
inline constexpr uint64_t kMaxRegisterTableBytes = uint64_t{1} << 12;

/// The vector registers of a machine that a function may have in one cell
/// each, and the bytes of the widest of them.
inline constexpr unsigned kMaxVectorRegisters = 32;
inline constexpr unsigned kMaxVectorBytes = 64;

/// Entries a jump table may have. A guard that allows more is taken for
/// something other than a table's bound.
inline constexpr uint64_t kMaxJumpTableEntries = 4096;
/// Entries that have to be cases before a table whose index nothing checks
/// may end at a slot that holds no case.
inline constexpr uint64_t kMinUnguardedTableEntries = 2;
/// The entries read of a table nothing checks the index of to tell that it
/// holds functions.
inline constexpr uint64_t kMaxFunctionsReadOfATable = 16;
/// The values such a table has no code for that the text names one by one.
inline constexpr size_t kMaxUnusedEntriesNamed = 4;
/// The work the loader may spend proving one entry of a jump table, in its
/// own measure of lookups.
inline constexpr size_t kMaxTableEntryReadWork = size_t{1} << 16;

/// An image is loaded at a multiple of two to this power, so the bits of an
/// address below it are the same wherever its image is loaded.
inline constexpr unsigned kImageAlignmentBits = 12;
/// Operations looked through to find the low bits of an address that a
/// check of its alignment tests: an address of the image and a few offsets
/// and scaled indices added to it.
inline constexpr unsigned kMaxAlignmentDepth = 6;
/// The largest alignment a check is followed for on the stack pointer the
/// function started with: what a check that passed says of it, which a
/// later check of a frame address is decided by.
inline constexpr uint64_t kMaxStackResidue = 64;

/// Blocks searched backwards along one way into a jump table for the guard
/// that bounds its index.
inline constexpr unsigned kMaxGuardChain = 8;

/// Steps back over all the ways into a jump table together, where the
/// search follows each way into a block several lead to.
inline constexpr unsigned kMaxGuardSteps = 64;

/// Edges visited while proving a common source or excluding cases that
/// earlier switches and branches have already dispatched.
inline constexpr unsigned kMaxCaseProofSteps = 2048;

/// Values visited back through every way into a computed jump for where its
/// destination was loaded, to find it is another function.
inline constexpr unsigned kMaxCalleePointerSteps = 256;

/// Values a pointer the program keeps encoded is computed from.
inline constexpr unsigned kMaxEncodedPointerValues = 32;

/// Operations nested in a jump's destination or index that the search for
/// a guard looks through.
inline constexpr unsigned kMaxGuardExpressionDepth = 32;

/// Times a function is read again after its jump tables named new code.
inline constexpr unsigned kMaxJumpTableRounds = 16;

/// Instructions on the way to a computed jump that a walk evaluates to find
/// the cases it goes on to: first those that usually hold the guard and the
/// table's address, then those a table's address is kept over.
inline constexpr size_t kJumpWayInstructions = 24;
inline constexpr size_t kLongJumpWayInstructions = 512;

/// Instructions of a function that is read whole where it is walked, if all
/// it does is jump on by an address it computes, as the stub of an import.
inline constexpr size_t kStubInstructions = 8;

/// Values looked at to find what a value may be where it is read: the
/// constants and call results it is carried from through the registers of
/// the blocks before. A compiler joins a few constants, or a call's result
/// kept across a loop.
inline constexpr unsigned kMaxSourceValues = 64;

/// Frame slots a function may be evaluated as holding a constant in, for
/// computed jumps that are read by one, and how deep in a jump's
/// destination the slots and registers it is computed from are looked
/// for.
inline constexpr unsigned kMaxAssumedSlots = 4;
inline constexpr unsigned kMaxAssumptionDepth = 8;
/// Times a function is evaluated again with more assumed for its computed
/// jumps.
inline constexpr unsigned kMaxAssumptionRounds = 8;
/// Loop starts one evaluation may give up a cell a computed jump asked for
/// at, while still assuming it where other loops start. A loop that calls
/// a routine in its body loses a volatile register the jump's table base
/// is kept in, which the code after it sets again. Past this many, the
/// cell is given up everywhere.
inline constexpr unsigned kMaxGivenLoopRefusals = 16;
/// Times one evaluation starts over because something it assumed about a
/// loop did not hold. Each time gives up a kind of assumption, a register
/// cell for good, or a cell at one of at most kMaxGivenLoopRefusals loop
/// starts, so this is past what can happen.
inline constexpr unsigned kMaxEvaluationRestarts = 80 + kMaxGivenLoopRefusals;
/// Times one evaluation starts over with more found of what calls of
/// unknown effect on the stack pointer took off. Each time finds at least
/// one more; most functions need one.
inline constexpr unsigned kMaxStackEffectRounds = 8;
/// Limit both the number of independent stack failures and the work
/// spent replaying them. Short paths may have many exits. Preserve the
/// previous instruction budget of four walks below the large-body limit.
inline constexpr unsigned kMaxListingStackCuts = 16;
inline constexpr size_t kListingStackReplayInstructions =
    4 * kLargeListingInstructions;
/// Bound the number of call and equation pairs visited across rounds
/// when the linear stack cleanup rules leave coupled amounts.
inline constexpr size_t kMaxStackConstraintVisits = size_t{1} << 20;
/// Blocks followed past a call to find whether what comes after it reads a
/// floating value the call left on x87's register stack. A compiler uses
/// the value within a few blocks of the call; a path still unread past
/// these tells nothing.
inline constexpr unsigned kMaxStackResultBlocks = 64;
/// Values looked through to find the second integer results an argument of
/// a call carries. A compiler passes such a result on as it is, or a few
/// operations from it; an argument made of more says nothing of one.
inline constexpr unsigned kMaxPassedResultNodes = 64;

/// Visits shared by both operands while simplifying one byte slice.
/// Beyond this bound a SUBBYTES node keeps the exact operation.
inline constexpr unsigned kMaxByteSliceNodes = 128;

/// The fewest operations of one instruction, and the narrowest register put
/// together in it, that are looked at for one operation done to each element
/// of a vector: two elements take two parts of each operand, the operation
/// on each and one that joins them.
inline constexpr size_t kMinElementRun = 7;
inline constexpr unsigned kMinElementRunBytes = 16;
/// Slots the lifter's temporaries may take up for each of its operations in
/// such an instruction. A temporary of a whole register takes eight.
inline constexpr size_t kMaxElementRunSlots = 16;
/// Bitwise operations looked through for a vector that is no numbers put side
/// by side, where some of its elements are moved to other places.
inline constexpr unsigned kMaxVectorDepth = 4;

/// Operations looked through in each choice by a condition for choices by
/// the same condition, which it makes as the condition holds there. A run
/// of instructions under one condition nests them a few operations deep.
inline constexpr unsigned kMaxAssumedOperations = 16;

/// Operations looked through to find which truth value one bit of a word
/// is: a flag shifted into a word of flags, and back out of it.
inline constexpr unsigned kMaxTruthBitDepth = 8;
/// Sums, products, shifts and widenings looked through for the low part of
/// a register that was written last, where only low bytes are read.
inline constexpr unsigned kMaxLowWrittenDepth = 4;
/// Bits of a mask tested together as truth values: a word of flags is
/// tested for a few of them, as x87's condition codes are.
inline constexpr unsigned kMaxTruthBits = 8;
/// Truth operations looked through to read a truth value as the outcomes
/// of a floating comparison it holds for. Every such value the graph makes
/// is at most three deep.
inline constexpr unsigned kMaxRelationDepth = 4;

/// Walks of a function's blocks spent finding the ones nothing reaches
/// once blocks that only return are written where they are jumped to.
inline constexpr unsigned kMaxUnreachedRounds = 4;

/// Blocks that write nothing followed from a jump to a block that only
/// returns, which the text writes in place of the jump.
inline constexpr unsigned kMaxReturnChain = 4;

/// Blocks that write nothing followed from a way out of a choice to where
/// the choice goes on, which make that way no arm of the text.
inline constexpr unsigned kMaxPassedBlocks = 4;

/// Tests written as one condition: a block's own, and those of the blocks
/// after it that only test and send one way to where an earlier test of
/// the condition already goes, as the parts of a source `&&` or `||` do.
inline constexpr unsigned kMaxJoinedTests = 8;

/// Argument registers a returning block leaves zero beside a zero result
/// register for the zeros to be a clearing of the registers a call may
/// change, as a compiler option adds before each return.
inline constexpr unsigned kMinScrubbedArguments = 2;

/// Values of a test looked at for the one read of a call's result that lets
/// the call be written in the test.
inline constexpr unsigned kMaxCallTestNodes = 16;

/// Terms of the sum an address is that are looked at for the parameter it
/// is counted from. An address of more says nothing of any.
inline constexpr unsigned kMaxAddressTerms = 8;
/// Operations nested in a value a call gives that are looked at for how many
/// bytes it takes.
inline constexpr unsigned kMaxGivenValueDepth = 6;
/// How many operations deep the distance between the records of an array is
/// looked for in how the code counts to one: `((x << 3) - x) << 3` are 56
/// bytes for each x.
inline constexpr unsigned kMaxStrideDepth = 6;

/// How many variables of the frame in a row a pointer is followed through, each
/// given what the one before it holds, from the one that says what it points
/// to.
inline constexpr unsigned kMaxPointerMoves = 8;

/// Definitions looked at for whether a variable an address is made with is a
/// number, as the counter of a loop is. One of more is taken for no number.
inline constexpr unsigned kMaxNumberDefinitions = 256;

/// Slots of a function's frame followed as ones that hold an argument it was
/// passed, one for each argument a slot may hold. A slot past these is a
/// variable of which only its own reads tell anything.
inline constexpr unsigned kMaxArgumentHomes = 64;

/// Bytes from the start of a record that a field may lie at. A number of
/// this size or more, added to a parameter in an address, is itself the
/// address, as a device's registers are, and the parameter the index.
inline constexpr uint64_t kMaxRecordOffset = uint64_t(1) << 20;

/// Frame slots of one block whose just stored values the text reads as the
/// slots at one time. A value stored past that many is read as itself.
inline constexpr unsigned kMaxHeldSlots = 64;

/// Values of the test a loop's last block ends with that are said again
/// over what the loop's head is entered with, for the line that opens the
/// loop to carry the test; and values of what a block before the loop
/// leaves in a register, or tests, that are looked through for what they
/// read. A test of more stays where the code has it.
inline constexpr unsigned kMaxLoopTestNodes = 24;

/// Values looked at in the condition of the branch into a block for the
/// tests it says hold there: negations, the parts of conjunctions and
/// disjunctions, and the tests. Compilers test a value's range with two
/// comparisons joined.
inline constexpr unsigned kMaxConditionNodes = 16;
/// Values compared to find that a value a block reads is one the block
/// before it tested: the register it reads, and the few operations that
/// take a float out of a wider register, as a NaN box.
inline constexpr unsigned kMaxCarriedNodes = 32;

/// Values looked at in a word stored to the frame, to find that it only
/// gathers the incoming values of flags, as a save of the condition register
/// does: one value for each flag, its mask, widening and shift, and the joins.
inline constexpr unsigned kMaxGatheredNodes = 256;

/// Statements nested inside one another in the text before a block is
/// written at the outer level under a label instead.
inline constexpr unsigned kMaxNesting = 64;

/// Argument positions, from the first, at which a value that was set before
/// the block of a call and that only a comparison read since is taken to be
/// passed where nothing is known of the function called. The last register
/// more often holds a loop's bound or a flag there.
inline constexpr unsigned kTestedArgumentPositions = 3;

/// Words of stack arguments a call lists, where the convention passes
/// arguments on the stack. A callee that reads further up its caller's
/// frame than that is written as taking a variable number.
inline constexpr unsigned kMaxStackArguments = 32;

/// Bytes above a frame at which an address still is one of the stack: as far
/// as an instruction's displacement reaches. One further up is a number made
/// from an address, as that of the page table entry that maps it.
inline constexpr int64_t kMaxStackReach = int64_t{1} << 31;

/// Words of a table whose ends one function passes another that are read to
/// find it holds nothing but functions.
inline constexpr unsigned kMaxFunctionTable = 1u << 16;

/// Bytes of a string in read-only memory that the text quotes where its
/// address is used; a longer one is cut there.
inline constexpr size_t kMaxQuotedString = 48;

/// Characters a string has at least: a few printable bytes before a zero may
/// be any data.
inline constexpr size_t kMinQuotedString = 4;

/// Characters read of a string to tell that it is one.
inline constexpr size_t kMaxStringRead = kMaxQuotedString * 4;

/// Where no loader moves an image, its code holds an address as it holds any
/// other number. The least number that is one by what the image has there: a
/// function, a string or a variable. Sizes, counts and error codes are smaller.
inline constexpr uint64_t kMinNamedNumber = uint64_t{1} << 16;

/// The least that is one where any data of the image lies. A line number of a
/// large source file, a date or a count may be as large as the one above.
inline constexpr uint64_t kMinDataNumber = uint64_t{1} << 21;

/// The least that is one where data may lie among the code.
inline constexpr uint64_t kMinNumberAmongCode = uint64_t{1} << 24;

/// What makes a number one that people write, and no address by itself: no more
/// bits set than a few flags, the start or the end of a page, a round decimal
/// number.
inline constexpr int kMaxWrittenFlags = 3;
inline constexpr uint64_t kWrittenPage = uint64_t{1} << 12;
inline constexpr uint64_t kWrittenDecimal = 1000;

/// Operations one printed expression nests before the rest gets a name.
inline constexpr unsigned kMaxExpressionDepth = 6;

} // namespace neverd::fast::limits

#endif // NEVERD_FAST_LIMITS_H
