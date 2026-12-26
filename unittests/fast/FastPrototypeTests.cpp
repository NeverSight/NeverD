//===- FastPrototypeTests.cpp - Functions something states ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The fast decompile route on functions whose prototypes are stated
/// (neverd/fast/FastPrototype.h), as debug information states them: a
/// hand-assembled Win64 image whose functions read less, more or other than
/// their code alone shows.
///
//===----------------------------------------------------------------------===//

#include "FastTestImage.h"

#include "neverd/fast/FastBytecode.h"
#include "neverd/fast/FastDecompile.h"
#include "neverd/fast/FastPrototype.h"
#include "neverd/fast/FastViewPages.h"
#include "neverd/ir/TargetRegInfo.h"

#include <cstdint>
#include <initializer_list>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using fast::StatedArgument;
using fast::StatedFunction;
using fast::StatedFunctions;
using fasttest::functionText;
using Result = StatedFunction::Result;

namespace {

constexpr va_t Base = 0x140000000;
constexpr va_t StoresAddress = Base + 0x1000;
constexpr va_t SaysWhether = Base + 0x1010;
constexpr va_t ReadsThird = Base + 0x1020;
constexpr va_t MixesKinds = Base + 0x1030;
constexpr va_t TakesSix = Base + 0x1040;
constexpr va_t ReadsMore = Base + 0x1050;
constexpr va_t TakesMore = Base + 0x1060;
constexpr va_t Halves = Base + 0x1080;
constexpr va_t CallsStore = Base + 0x1090;
constexpr va_t ReadsStore = Base + 0x10a0;
constexpr va_t CallsSix = Base + 0x10c0;
constexpr va_t CallsMixed = Base + 0x1100;
constexpr va_t CallsMore = Base + 0x1130;

// Each function on a boundary of 16 bytes:
//
//   stores_address: mov %rcx, (%rdx); lea 8(%rcx), %rax; ret
//   says_whether:   xor %eax, %eax; cmp %edx, %ecx; sete %al; ret
//   reads_third:    mov %r8, %rax; ret
//   mixes_kinds:    cvtsi2sd %ecx, %xmm0; mulsd %xmm1, %xmm0;
//                   cvttsd2si %xmm0, %eax; add %r8d, %eax; ret
//   takes_six:      mov 0x30(%rsp), %eax; add %ecx, %eax; ret
//   reads_more:     lea (%rcx,%rdx), %rax; ret
//   takes_more:     mov %rcx, 8(%rsp); mov %rdx, 0x10(%rsp);
//                   mov %r8, 0x18(%rsp); mov %r9, 0x20(%rsp);
//                   lea 0x10(%rsp), %rax; mov %rax, (%rcx); ret
//   halves:         mulss half(%rip), %xmm0; ret
//   calls_store:    sub $0x28, %rsp; call stores_address; add $0x28, %rsp; ret
//   reads_store:    push %rbx; sub $0x20, %rsp; mov %rdx, %rbx;
//                   call stores_address; mov %rax, (%rbx); add $0x20, %rsp;
//                   pop %rbx; ret
//   calls_six:      sub $0x38, %rsp; movl $6, 0x28(%rsp);
//                   movl $5, 0x20(%rsp); mov $4, %r9d; mov $3, %r8d;
//                   mov $2, %edx; mov $1, %ecx; call takes_six;
//                   add $0x38, %rsp; ret
//   calls_mixed:    sub $0x28, %rsp; movsd number(%rip), %xmm1;
//                   mov $7, %r8d; mov $9, %ecx; call mixes_kinds;
//                   add $0x28, %rsp; ret
//   calls_more:     sub $0x28, %rsp; mov $2, %edx; mov $1, %ecx;
//                   call reads_more; add $0x28, %rsp; ret
constexpr uint8_t Code[] = {
    0x48, 0x89, 0x0a, 0x48, 0x8d, 0x41, 0x08, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x31, 0xc0, 0x39, 0xd1, 0x0f, 0x94, 0xc0, 0xc3,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x4c, 0x89, 0xc0, 0xc3,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xf2, 0x0f, 0x2a, 0xc1, 0xf2, 0x0f, 0x59, 0xc1, 0xf2, 0x0f, 0x2c, 0xc0,
    0x44, 0x01, 0xc0, 0xc3, 0x8b, 0x44, 0x24, 0x30, 0x01, 0xc8, 0xc3, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x8d, 0x04, 0x11,
    0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x48, 0x89, 0x4c, 0x24, 0x08, 0x48, 0x89, 0x54, 0x24, 0x10, 0x4c, 0x89,
    0x44, 0x24, 0x18, 0x4c, 0x89, 0x4c, 0x24, 0x20, 0x48, 0x8d, 0x44, 0x24,
    0x10, 0x48, 0x89, 0x01, 0xc3, 0xcc, 0xcc, 0xcc, 0xf3, 0x0f, 0x59, 0x05,
    0x78, 0x0f, 0x00, 0x00, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x48, 0x83, 0xec, 0x28, 0xe8, 0x67, 0xff, 0xff, 0xff, 0x48, 0x83, 0xc4,
    0x28, 0xc3, 0xcc, 0xcc, 0x53, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xd3,
    0xe8, 0x53, 0xff, 0xff, 0xff, 0x48, 0x89, 0x03, 0x48, 0x83, 0xc4, 0x20,
    0x5b, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x48, 0x83, 0xec, 0x38, 0xc7, 0x44, 0x24, 0x28, 0x06, 0x00, 0x00, 0x00,
    0xc7, 0x44, 0x24, 0x20, 0x05, 0x00, 0x00, 0x00, 0x41, 0xb9, 0x04, 0x00,
    0x00, 0x00, 0x41, 0xb8, 0x03, 0x00, 0x00, 0x00, 0xba, 0x02, 0x00, 0x00,
    0x00, 0xb9, 0x01, 0x00, 0x00, 0x00, 0xe8, 0x51, 0xff, 0xff, 0xff, 0x48,
    0x83, 0xc4, 0x38, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x83, 0xec, 0x28, 0xf2, 0x0f, 0x10, 0x0d,
    0xfc, 0x0e, 0x00, 0x00, 0x41, 0xb8, 0x07, 0x00, 0x00, 0x00, 0xb9, 0x09,
    0x00, 0x00, 0x00, 0xe8, 0x14, 0xff, 0xff, 0xff, 0x48, 0x83, 0xc4, 0x28,
    0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x83, 0xec, 0x28, 0xba, 0x02, 0x00, 0x00,
    0x00, 0xb9, 0x01, 0x00, 0x00, 0x00, 0xe8, 0x0d, 0xff, 0xff, 0xff, 0x48,
    0x83, 0xc4, 0x28, 0xc3,
};

// half: 0.5f; number: 2.5
constexpr uint8_t Numbers[] = {
    0x00, 0x00, 0x00, 0x3f, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x40,
};

BinaryImage fixtureImage() {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Image.Base = Base;
  Image.Entry = CallsStore;
  fasttest::mapBytes(Image, ".text", Base + 0x1000,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  fasttest::mapBytes(Image, ".rdata", Base + 0x2000, SegmentFlags::Readable,
                     std::begin(Numbers), std::end(Numbers));
  return Image;
}

std::vector<std::pair<va_t, std::string>> fixtureFunctions() {
  return {{StoresAddress, "stores_address"}, {SaysWhether, "says_whether"},
          {ReadsThird, "reads_third"},       {MixesKinds, "mixes_kinds"},
          {TakesSix, "takes_six"},           {ReadsMore, "reads_more"},
          {TakesMore, "takes_more"},         {Halves, "halves"},
          {CallsStore, "calls_store"},       {ReadsStore, "reads_store"},
          {CallsSix, "calls_six"},           {CallsMixed, "calls_mixed"},
          {CallsMore, "calls_more"}};
}

/// Arguments in the convention's places, each given as its bytes, negative
/// for a floating one.
StatedFunction prototype(Result Returns, unsigned Bytes,
                         std::initializer_list<int> Arguments,
                         bool Variadic = false) {
  const TargetRegInfo &Target = getTargetRegInfo(Arch::X64);
  const auto Layout = Target.integerArgumentLayout(BinaryFormat::COFF);
  const auto Floating = Target.floatingParamRegs(BinaryFormat::COFF);
  StatedFunction Function;
  Function.Returns = Returns;
  Function.ResultBytes = static_cast<uint8_t>(Bytes);
  Function.Variadic = Variadic;
  unsigned Position = 0;
  for (int Argument : Arguments) {
    StatedArgument Told;
    Told.Bytes = static_cast<uint8_t>(Argument < 0 ? -Argument : Argument);
    if (Position >= Layout.Registers.size()) {
      Told.In = StatedArgument::Place::Stack;
      Told.At = static_cast<uint32_t>(Layout.EntryStackBase +
                                      8 * (Position - Layout.Registers.size()));
    } else if (Argument < 0) {
      Told.In = StatedArgument::Place::FloatingRegister;
      Told.At = static_cast<uint32_t>(Floating[Position]);
    } else {
      Told.At = static_cast<uint32_t>(Layout.Registers[Position]);
    }
    ++Position;
    Function.Arguments.push_back(Told);
  }
  return Function;
}

std::string decompile(const StatedFunctions *Stated,
                      fast::FastDecompileStats *Stats = nullptr) {
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  const BinaryImage Image = fixtureImage();
  llvm::Error Failure = fast::fastDecompile(Image, fixtureFunctions(), OS,
                                            Stats, nullptr, Stated);
  EXPECT_FALSE(static_cast<bool>(Failure));
  llvm::consumeError(std::move(Failure));
  return Text;
}

/// What the fixture's functions are stated to take and return, as their
/// source declares them.
void fill(StatedFunctions &Stated) {
  Stated.add(SaysWhether, prototype(Result::Integer, 1, {4, 4}));
  Stated.add(ReadsThird, prototype(Result::Integer, 8, {4, 4, 8}));
  Stated.add(MixesKinds, prototype(Result::Integer, 4, {4, -8, 4}));
  Stated.add(TakesSix, prototype(Result::Integer, 4, {4, 4, 4, 4, 4, 4}));
  Stated.add(TakesMore, prototype(Result::Nothing, 0, {8}, /*Variadic=*/true));
}

void expectHas(const std::string &Text, const char *Name,
               std::initializer_list<const char *> Parts) {
  const std::string Function = functionText(Text, Name);
  for (const char *Part : Parts)
    EXPECT_NE(Function.find(Part), std::string::npos)
        << "missing: " << Part << "\n"
        << Text;
}

// A heading has the arguments and the result that are stated, as wide as
// they are, though the code reads none of some and more of others.
TEST(FastPrototype, AHeadingIsWhatIsStated) {
  StatedFunctions Stated;
  fill(Stated);
  fast::FastDecompileStats Stats;
  const std::string Text = decompile(&Stated, &Stats);
  expectHas(Text, "says_whether",
            {"uint8_t says_whether(uint32_t rcx, uint32_t rdx)",
             "return rcx == rdx;"});
  expectHas(Text, "reads_third",
            {"uint64_t reads_third(uint32_t rcx, uint32_t rdx, uint64_t r8)"});
  expectHas(Text, "mixes_kinds",
            {"uint32_t mixes_kinds(uint32_t rcx, double xmm1_0, uint32_t r8)"});
  expectHas(Text, "takes_six",
            {"uint32_t takes_six(uint32_t rcx, uint32_t rdx, uint32_t r8, "
             "uint32_t r9, uint32_t stack_28, uint32_t stack_30)"});
  expectHas(Text, "takes_more", {"void takes_more(void *rcx, ...)"});
  EXPECT_EQ(Stats.Contradicted, 0u);
  EXPECT_EQ(Text.find("their prototypes do not have"), std::string::npos);
}

// A call passes what the function called is stated to take, each argument as
// wide as it is: a word of the frame stored in part is no longer read whole.
TEST(FastPrototype, ACallPassesWhatIsStated) {
  StatedFunctions Stated;
  fill(Stated);
  const std::string Text = decompile(&Stated);
  expectHas(Text, "calls_six", {"return takes_six(1, 2, 3, 4, 5, 6);"});
  expectHas(Text, "calls_mixed", {"mixes_kinds(9, ", ", 7);"});
}

// Without a statement the code alone is read, as if no function had one.
TEST(FastPrototype, NothingStatedChangesNothing) {
  const StatedFunctions Empty;
  EXPECT_EQ(decompile(&Empty), decompile(nullptr));
  // One stated function leaves the headings of the others as they were.
  StatedFunctions One;
  One.add(SaysWhether, prototype(Result::Integer, 1, {4, 4}));
  const std::string With = decompile(&One), Without = decompile(nullptr);
  for (const char *Name : {"reads_third", "takes_six", "halves", "calls_more"})
    EXPECT_EQ(functionText(With, Name), functionText(Without, Name)) << Name;
  EXPECT_NE(functionText(With, "says_whether"),
            functionText(Without, "says_whether"));
}

// Code that reads an argument its prototype does not have was built from
// another declaration: the function is shown as its code reads, with its
// callers, and the text counts such functions.
TEST(FastPrototype, CodeThatReadsMoreIsShownAsItReads) {
  StatedFunctions Stated;
  Stated.add(ReadsMore, prototype(Result::Integer, 8, {8}));
  fast::FastDecompileStats Stats;
  const std::string Text = decompile(&Stated, &Stats);
  EXPECT_EQ(Stats.Contradicted, 1u);
  expectHas(Text, "reads_more",
            {"uint64_t reads_more(uint64_t rcx, uint64_t rdx)"});
  expectHas(Text, "calls_more", {"return reads_more(1, 2);"});
  EXPECT_NE(Text.find("1 functions read an argument their prototypes do not "
                      "have and are shown as their code reads"),
            std::string::npos)
      << Text;
}

// A function stated to return nothing is shown so, and so is one that only
// calls it. Where a caller reads what it left in the result register, it
// returns that all the same.
TEST(FastPrototype, NothingIsReturnedUnlessACallerReadsIt) {
  StatedFunctions Stated;
  Stated.add(SaysWhether, prototype(Result::Nothing, 0, {4, 4}));
  Stated.add(StoresAddress, prototype(Result::Nothing, 0, {8, 8}));
  const std::string Text = decompile(&Stated);
  expectHas(Text, "says_whether",
            {"void says_whether(uint32_t rcx, uint32_t rdx)"});
  EXPECT_EQ(functionText(Text, "says_whether").find("return "),
            std::string::npos)
      << Text;
  expectHas(
      Text, "reads_store",
      {"uint64_t v1 = stores_address(rcx, rdx);", "*(uint64_t *)rdx = v1;"});
  expectHas(Text, "stores_address", {"uint64_t stores_address("});
}

// A number stated to be returned is, and one passed in a floating register
// is no integer argument of the same position.
TEST(FastPrototype, AFloatingResultIsANumber) {
  StatedFunctions Stated;
  Stated.add(Halves, prototype(Result::Floating, 4, {-4}));
  expectHas(decompile(&Stated), "halves", {"float halves(", "* 0.5f"});
  EXPECT_EQ(functionText(decompile(nullptr), "halves").find("float halves("),
            std::string::npos);
}

// An entry or a slot is stated once: the later statement replaces the first.
// A statement of a place the convention does not pass arguments in says
// nothing the route could use, and the code is read instead.
TEST(FastPrototype, AStatementTheConventionDoesNotFitIsNotUsed) {
  StatedFunctions Stated;
  Stated.add(SaysWhether, prototype(Result::Nothing, 0, {8}));
  Stated.add(SaysWhether, prototype(Result::Integer, 1, {4, 4}));
  EXPECT_EQ(Stated.size(), 1u);
  ASSERT_NE(Stated.find(SaysWhether), nullptr);
  EXPECT_EQ(Stated.find(SaysWhether)->ResultBytes, 1);
  EXPECT_EQ(Stated.find(ReadsThird), nullptr);
  StatedFunction Odd = prototype(Result::Integer, 8, {8});
  Odd.Arguments[0].At = getTargetRegInfo(Arch::X64).StackPointer;
  StatedFunctions Misplaced;
  Misplaced.add(ReadsThird, Odd);
  EXPECT_EQ(functionText(decompile(&Misplaced), "reads_third"),
            functionText(decompile(nullptr), "reads_third"));
}

// A page of the text says of every function, and of every call, what the
// whole text says, and so does a function read alone where that is enough.
TEST(FastPrototype, EveryViewSaysTheSame) {
  StatedFunctions Stated;
  fill(Stated);
  Stated.add(ReadsMore, prototype(Result::Integer, 8, {8}));
  Stated.add(StoresAddress, prototype(Result::Nothing, 0, {8, 8}));
  const BinaryImage Image = fixtureImage();
  const auto Functions = fixtureFunctions();
  fast::FastDecompileOutput Whole;
  ASSERT_FALSE(static_cast<bool>(fast::fastDecompileFunctions(
      Image, Functions, Whole, nullptr, nullptr, &Stated)));
  fast::FastViewPages Pages;
  ASSERT_FALSE(
      static_cast<bool>(Pages.read(Image, Functions, nullptr, &Stated)));
  ASSERT_EQ(Pages.Output.Functions.size(), Whole.Functions.size());
  EXPECT_EQ(Pages.Output.Heading, Whole.Heading);
  const fast::FastViewReader Reader(Image, Functions, &Stated);
  size_t Alone = 0;
  for (size_t I = 0; I < Whole.Functions.size(); ++I) {
    const fast::FastFunctionText &Want = Whole.Functions[I];
    EXPECT_EQ(Pages.Output.Functions[I].Text, Want.Text);
    auto Single = Reader.read(Want.Entry);
    ASSERT_TRUE(static_cast<bool>(Single))
        << llvm::toString(Single.takeError());
    if (!*Single)
      continue;
    ++Alone;
    EXPECT_EQ((*Single)->Text, Want.Text);
  }
  EXPECT_NE(Alone, 0u);
}

} // namespace
