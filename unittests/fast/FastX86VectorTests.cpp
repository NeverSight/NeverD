//===- FastX86VectorTests.cpp - Vector registers in the fast text --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What the fast decompile route writes for x86 vector code: scalar
/// conversions a compiler makes with packed instructions, packed operations
/// read whole, a vector register saved for a caller, and the alignment
/// checks of vector instructions on the function's own frame. The image also
/// holds locked instructions and one that raises a debug exception.
///
//===----------------------------------------------------------------------===//

#include "FastTestImage.h"

#include "neverd/fast/FastBytecode.h"
#include "neverd/fast/FastDecompile.h"
#include "neverd/fast/FastPrototype.h"
#include "neverd/lift/X86/X86Regs.h"

#include "llvm/Support/Error.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <future>
#include <initializer_list>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

using namespace neverd;
using fasttest::functionText;

namespace {

constexpr va_t Base = 0x140001000;

// Win64 functions, each on a boundary of 16 bytes:
//
//   int_to_float:    movd %ecx, %xmm0; cvtdq2ps %xmm0, %xmm0; ret
//   int_to_double:   movd %ecx, %xmm0; cvtdq2pd %xmm0, %xmm0; ret
//   float_to_double: unpcklps %xmm0, %xmm0; cvtps2pd %xmm0, %xmm0; ret
//   double_to_float: unpcklpd %xmm0, %xmm0; cvtpd2ps %xmm0, %xmm0; ret
//   times_thousand:  movl $1000, %eax; movd %eax, %xmm1;
//                    cvtdq2ps %xmm1, %xmm1; mulss %xmm1, %xmm0; ret
//   add_four:        movups (%rcx), %xmm0; addps (%rdx), %xmm0;
//                    movups %xmm0, (%rcx); ret
//   scale_two:       movupd (%rcx), %xmm0; unpcklpd %xmm1, %xmm1;
//                    mulpd %xmm1, %xmm0; movupd %xmm0, (%rcx); ret
//   middle_two:      movups (%rcx), %xmm0; addps %xmm0, %xmm0;
//                    psrldq $4, %xmm0; movq %xmm0, (%rdx); ret
//   read_twice:      movl (%rcx), %eax; movaps (%rdx), %xmm0;
//                    addl (%rcx), %eax; ret
//   count:           lock incl 8(%rcx); ret
//   mark:            lock orl $4, 8(%rcx); lock btsw $3, (%rcx); ret
//   stop_here:       .byte 0xf1; ret
//   keeps_state:     addps %xmm1, %xmm0; stmxcsr 8(%rsp);
//                    movl 8(%rsp), %eax; ret
//   saves_vector:    subq $56, %rsp; movaps %xmm6, 32(%rsp);
//                    movaps %xmm1, %xmm6; callq stop_here;
//                    addsd %xmm6, %xmm0; movaps 32(%rsp), %xmm6;
//                    addq $56, %rsp; ret
//   saves_late:      subq $56, %rsp; xorl %eax, %eax; testl %ecx, %ecx;
//                    je 1f; movaps %xmm6, 32(%rsp); movaps %xmm1, %xmm6;
//                    callq stop_here; cvttsd2si %xmm6, %eax;
//                    movaps 32(%rsp), %xmm6; 1: addq $56, %rsp; ret
//   reads_saved:     subq $56, %rsp; movaps %xmm6, 32(%rsp);
//                    movaps %xmm1, %xmm6; callq stop_here;
//                    movq 32(%rsp), %rax; movaps 32(%rsp), %xmm6;
//                    addq $56, %rsp; ret
//   stores_vector:   subq $56, %rsp; movaps %xmm0, 32(%rsp);
//                    leaq 32(%rsp), %rcx; callq stop_here;
//                    addq $56, %rsp; ret
//   odd_frame:       subq $48, %rsp; movaps %xmm0, (%rsp);
//                    movaps %xmm1, 16(%rsp); movq %rsp, %rcx;
//                    callq stop_here; addq $48, %rsp; ret
//   fused:           vfmadd213sd (%r8), %xmm1, %xmm0; ret
//   fused_less:      vfnmadd231sd %xmm1, %xmm2, %xmm0; ret
//   fused_four:      movups (%rcx), %xmm0;
//                    vfmsub213ps (%rdx), %xmm2, %xmm0;
//                    movups %xmm0, (%rcx); ret
//   less_four:       movups (%rcx), %xmm0; cmpltps (%rdx), %xmm0;
//                    movups %xmm0, (%rcx); ret
//   convert_four:    cvtdq2ps (%rcx), %xmm0; movaps %xmm0, (%rdx); ret
//   one_of_four:     movups (%rcx), %xmm0; mulps (%rdx), %xmm0;
//                    shufps $0x55, %xmm0, %xmm0; ret
//   take_four:       movups (%rcx), %xmm0; subps (%rdx), %xmm0;
//                    movups %xmm0, (%rcx); ret
//   least_four:      movups (%rcx), %xmm0; minps (%rdx), %xmm0;
//                    movups %xmm0, (%rcx); ret
//   narrow_two:      cvtpd2ps (%rcx), %xmm0; movups %xmm0, (%rdx); ret
//   of_segment:      addps %gs:(%rcx), %xmm0; movups %xmm0, (%rdx); ret
//   power:           movaps %xmm0, %xmm2; 1: mulss %xmm2, %xmm0;
//                    decl %edx; jne 1b; ret
//   scaled_if:       movss (%rcx), %xmm0; testl %edx, %edx; je 1f;
//                    mulss %xmm2, %xmm0; 1: ret
constexpr uint8_t WindowsCode[] = {
    0x66, 0x0f, 0x6e, 0xc1, 0x0f, 0x5b, 0xc0, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x66, 0x0f, 0x6e, 0xc1, 0xf3, 0x0f, 0xe6, 0xc0,
    0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x0f, 0x14, 0xc0, 0x0f,
    0x5a, 0xc0, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x66, 0x0f, 0x14, 0xc0, 0x66, 0x0f, 0x5a, 0xc0, 0xc3, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xb8, 0xe8, 0x03, 0x00, 0x00, 0x66, 0x0f, 0x6e,
    0xc8, 0x0f, 0x5b, 0xc9, 0xf3, 0x0f, 0x59, 0xc1, 0xc3, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x0f, 0x10, 0x01, 0x0f, 0x58, 0x02, 0x0f, 0x11, 0x01, 0xc3, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x66, 0x0f, 0x10, 0x01, 0x66, 0x0f, 0x14, 0xc9,
    0x66, 0x0f, 0x59, 0xc1, 0x66, 0x0f, 0x11, 0x01, 0xc3, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x0f, 0x10, 0x01, 0x0f, 0x58, 0xc0, 0x66, 0x0f, 0x73, 0xd8, 0x04, 0x66,
    0x0f, 0xd6, 0x02, 0xc3, 0x8b, 0x01, 0x0f, 0x28, 0x02, 0x03, 0x01, 0xc3,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xf0, 0xff, 0x41, 0x08,
    0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xf0, 0x83, 0x49, 0x08, 0x04, 0x66, 0xf0, 0x0f, 0xba, 0x29, 0x03, 0xc3,
    0xcc, 0xcc, 0xcc, 0xcc, 0xf1, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x0f, 0x58, 0xc1, 0x0f,
    0xae, 0x5c, 0x24, 0x08, 0x8b, 0x44, 0x24, 0x08, 0xc3, 0xcc, 0xcc, 0xcc,
    0x48, 0x83, 0xec, 0x38, 0x0f, 0x29, 0x74, 0x24, 0x20, 0x0f, 0x28, 0xf1,
    0xe8, 0xcf, 0xff, 0xff, 0xff, 0xf2, 0x0f, 0x58, 0xc6, 0x0f, 0x28, 0x74,
    0x24, 0x20, 0x48, 0x83, 0xc4, 0x38, 0xc3, 0xcc, 0x48, 0x83, 0xec, 0x38,
    0x31, 0xc0, 0x85, 0xc9, 0x74, 0x16, 0x0f, 0x29, 0x74, 0x24, 0x20, 0x0f,
    0x28, 0xf1, 0xe8, 0xa9, 0xff, 0xff, 0xff, 0xf2, 0x0f, 0x2c, 0xc6, 0x0f,
    0x28, 0x74, 0x24, 0x20, 0x48, 0x83, 0xc4, 0x38, 0xc3, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x48, 0x83, 0xec, 0x38,
    0x0f, 0x29, 0x74, 0x24, 0x20, 0x0f, 0x28, 0xf1, 0xe8, 0x7f, 0xff, 0xff,
    0xff, 0x48, 0x8b, 0x44, 0x24, 0x20, 0x0f, 0x28, 0x74, 0x24, 0x20, 0x48,
    0x83, 0xc4, 0x38, 0xc3, 0x48, 0x83, 0xec, 0x38, 0x0f, 0x29, 0x44, 0x24,
    0x20, 0x48, 0x8d, 0x4c, 0x24, 0x20, 0xe8, 0x5d, 0xff, 0xff, 0xff, 0x48,
    0x83, 0xc4, 0x38, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x48, 0x83, 0xec, 0x30, 0x0f, 0x29, 0x04, 0x24, 0x0f, 0x29, 0x4c, 0x24,
    0x10, 0x48, 0x89, 0xe1, 0xe8, 0x3b, 0xff, 0xff, 0xff, 0x48, 0x83, 0xc4,
    0x30, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xc4, 0xc2, 0xf1, 0xa9,
    0x00, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xc4, 0xe2, 0xe9, 0xbd, 0xc1, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x0f, 0x10, 0x01, 0xc4, 0xe2, 0x69, 0xaa, 0x02,
    0x0f, 0x11, 0x01, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0x0f, 0x10, 0x01, 0x0f,
    0xc2, 0x02, 0x01, 0x0f, 0x11, 0x01, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x0f, 0x5b, 0x01, 0x0f, 0x29, 0x02, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x0f, 0x10, 0x01, 0x0f, 0x59, 0x02, 0x0f, 0xc6,
    0xc0, 0x55, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x0f, 0x10, 0x01, 0x0f,
    0x5c, 0x02, 0x0f, 0x11, 0x01, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x0f, 0x10, 0x01, 0x0f, 0x5d, 0x02, 0x0f, 0x11, 0x01, 0xc3, 0xcc, 0xcc,
    0xcc, 0xcc, 0xcc, 0xcc, 0x66, 0x0f, 0x5a, 0x01, 0x0f, 0x11, 0x02, 0xc3,
    0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0x65, 0x0f, 0x58, 0x01,
    0x0f, 0x11, 0x02, 0xc3, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc,
    0x0f, 0x28, 0xd0, 0xf3, 0x0f, 0x59, 0xc2, 0xff, 0xca, 0x75, 0xf8, 0xc3,
    0xcc, 0xcc, 0xcc, 0xcc, 0xf3, 0x0f, 0x10, 0x01, 0x85, 0xd2, 0x74, 0x04,
    0xf3, 0x0f, 0x59, 0xc2, 0xc3,
};

const std::vector<std::pair<va_t, std::string>> WindowsFunctions = {
    {Base + 0x0, "int_to_float"},
    {Base + 0x10, "int_to_double"},
    {Base + 0x20, "float_to_double"},
    {Base + 0x30, "double_to_float"},
    {Base + 0x40, "times_thousand"},
    {Base + 0x60, "add_four"},
    {Base + 0x70, "scale_two"},
    {Base + 0x90, "middle_two"},
    {Base + 0xa0, "read_twice"},
    {Base + 0xb0, "count"},
    {Base + 0xc0, "mark"},
    {Base + 0xd0, "stop_here"},
    {Base + 0xe0, "keeps_state"},
    {Base + 0xf0, "saves_vector"},
    {Base + 0x110, "saves_late"},
    {Base + 0x140, "reads_saved"},
    {Base + 0x160, "stores_vector"},
    {Base + 0x180, "odd_frame"},
    {Base + 0x1a0, "fused"},
    {Base + 0x1b0, "fused_less"},
    {Base + 0x1c0, "fused_four"},
    {Base + 0x1d0, "less_four"},
    {Base + 0x1e0, "convert_four"},
    {Base + 0x1f0, "one_of_four"},
    {Base + 0x200, "take_four"},
    {Base + 0x210, "least_four"},
    {Base + 0x220, "narrow_two"},
    {Base + 0x230, "of_segment"},
    {Base + 0x240, "power"},
    {Base + 0x250, "scaled_if"}};

/// The image, with an unwind record for odd_frame that has the processor
/// enter it below an error code where \p Interrupted.
BinaryImage image(bool Interrupted = false) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Base = Base - 0x1000;
  Image.Entry = Base;
  fasttest::mapBytes(Image, ".text", Base,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(WindowsCode), std::end(WindowsCode));
  fasttest::setFormat(Image, BinaryFormat::COFF);
  if (Interrupted) {
    ExceptionFunction Unwind;
    Unwind.CodeRange = {Base + 0x180, Base + 0x19a};
    Unwind.Encoding = ExceptionEncoding::X64UnwindV1;
    UnwindOperation Machine;
    Machine.Kind = UnwindOperationKind::PushMachineFrame;
    Machine.OpInfo = 1;
    Unwind.UnwindOperations.push_back(Machine);
    Image.ExceptionMetadata.Functions.push_back(Unwind);
    Image.ExceptionMetadata.rebuildIndex();
  }
  return Image;
}

std::string text() { return fasttest::decompile(image(), WindowsFunctions); }

/// The text where three functions are stated to return a float: int_to_float
/// of an int32_t, double_to_float of a double, and scaled_if of an address,
/// an int32_t and a float.
std::string textWithStatedFloats() {
  fast::StatedFunctions Stated;
  const auto State = [&](va_t Entry,
                         std::initializer_list<fast::StatedArgument> Takes) {
    fast::StatedFunction Function;
    Function.Returns = fast::StatedFunction::Result::Floating;
    Function.ResultBytes = 4;
    for (const fast::StatedArgument &Argument : Takes)
      Function.Arguments.push_back(Argument);
    Stated.add(Entry, Function);
  };
  fast::StatedArgument Integer;
  Integer.At = static_cast<uint32_t>(x86reg::RCX);
  Integer.Bytes = 4;
  State(Base, {Integer});
  fast::StatedArgument Double;
  Double.In = fast::StatedArgument::Place::FloatingRegister;
  Double.At = static_cast<uint32_t>(x86reg::XMM0);
  Double.Bytes = 8;
  State(Base + 0x30, {Double});
  fast::StatedArgument Address = Integer, Factor = Double;
  Address.Bytes = 8;
  Integer.At = static_cast<uint32_t>(x86reg::RDX);
  Factor.At = static_cast<uint32_t>(x86reg::XMM2);
  Factor.Bytes = 4;
  State(Base + 0x250, {Address, Integer, Factor});
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  llvm::Error Failure = fast::fastDecompile(
      image(), WindowsFunctions, OS, /*Stats=*/nullptr, nullptr, &Stated);
  EXPECT_FALSE(static_cast<bool>(Failure));
  llvm::consumeError(std::move(Failure));
  return Text;
}

void expectHas(const std::string &Text, const char *Name,
               std::initializer_list<const char *> Parts) {
  const std::string Function = functionText(Text, Name);
  for (const char *Part : Parts)
    EXPECT_NE(Function.find(Part), std::string::npos)
        << "missing: " << Part << "\n"
        << Function;
}

void expectLacks(const std::string &Text, const char *Name,
                 std::initializer_list<const char *> Parts) {
  const std::string Function = functionText(Text, Name);
  EXPECT_FALSE(Function.empty()) << Name;
  for (const char *Part : Parts)
    EXPECT_EQ(Function.find(Part), std::string::npos)
        << "unexpected: " << Part << "\n"
        << Function;
}

} // namespace

TEST(FastX86Vector, ConcurrentPagesKeepTheirOwnVectorWidths) {
  // Read a word, then copy 16, 32 and 64 bytes through the same register.
  constexpr uint8_t Code[] = {
      0x8b, 0x01, 0xc3, // movl (%rcx), %eax; ret
      // vmovups (%rcx), %xmm4; vmovups %xmm4, (%rdx); ret
      0xc5, 0xf8, 0x10, 0x21, 0xc5, 0xf8, 0x11, 0x22, 0xc3,
      // vmovups (%rcx), %ymm4; vmovups %ymm4, (%rdx); ret
      0xc5, 0xfc, 0x10, 0x21, 0xc5, 0xfc, 0x11, 0x22, 0xc3,
      // vmovups (%rcx), %zmm4; vmovups %zmm4, (%rdx); ret
      0x62, 0xf1, 0x7c, 0x48, 0x10, 0x21, 0x62, 0xf1, 0x7c, 0x48, 0x11, 0x22,
      0xc3, 0xc3};
  constexpr va_t Narrow = Base + 3, Medium = Base + 12, Wide = Base + 21;
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Image.Base = Image.Entry = Base;
  fasttest::mapBytes(Image, ".text", Base,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(Code), std::end(Code));
  const std::vector<std::pair<va_t, std::string>> Functions = {
      {Base, "word"},
      {Narrow, "narrow"},
      {Medium, "medium"},
      {Wide, "wide"},
      {Base + 34, "next"}};
  const fast::FastViewReader Reader(Image, Functions);
  // Keep each result alive across both the other read and reuse.
  const auto Check = [&](va_t Entry, const fast::FastDecompileOutput &Got) {
    fast::FastDecompileOutput Want;
    auto Error = fast::fastDecompileFunction(Image, Functions, Entry, Want);
    ASSERT_FALSE(bool(Error)) << llvm::toString(std::move(Error));
    ASSERT_EQ(Want.Functions.size(), 1u);
    ASSERT_EQ(Got.Functions.size(), 1u);
    const auto &Actual = Got.Functions.front();
    const auto &Expected = Want.Functions.front();
    EXPECT_TRUE(Expected.LeftOut.empty());
    EXPECT_FALSE(Expected.Partial);
    EXPECT_EQ(Actual.Entry, Entry);
    EXPECT_EQ(Actual.Text, Expected.Text);
    EXPECT_EQ(Actual.Instructions, Expected.Instructions);
    EXPECT_EQ(Actual.Lines, Expected.Lines);
    EXPECT_EQ(Actual.LeftOut, Expected.LeftOut);
    EXPECT_EQ(Actual.Partial, Expected.Partial);
  };
  for (va_t Entry : {Wide, Narrow, Medium, Base, Medium, Wide, Narrow}) {
    SCOPED_TRACE(Entry);
    const va_t Other = Entry == Wide ? Narrow : Wide;
    fast::FastDecompileOutput First, Second, Next;
    auto Pending = std::async(std::launch::async,
                              [&] { return Reader.readLocal(Entry, First); });
    auto Concurrent = Reader.readLocal(Other, Second);
    auto Error = llvm::joinErrors(std::move(Concurrent), Pending.get());
    ASSERT_FALSE(bool(Error)) << llvm::toString(std::move(Error));
    Error = Reader.readLocal(Entry, Next);
    ASSERT_FALSE(bool(Error)) << llvm::toString(std::move(Error));
    Check(Entry, First);
    Check(Other, Second);
    Check(Entry, Next);
  }
}

// A compiler converts one number with the packed instruction, whose other
// lanes nothing reads: the text has C's conversion of that number.
TEST(FastX86Vector, ReadsAPackedConversionOfOneNumberAsC) {
  const std::string Text = text();
  expectHas(Text, "int_to_float", {"(float)(int32_t)rcx"});
  expectHas(Text, "int_to_double", {"return (double)(int32_t)rcx;"});
  expectHas(Text, "float_to_double",
            {"return (double)__builtin_bit_cast(float, (uint32_t)xmm0_0);"});
  expectHas(Text, "times_thousand", {" * 1e+03f"});
  for (const char *Name :
       {"int_to_float", "int_to_double", "float_to_double", "times_thousand"})
    expectLacks(Text, Name, {"mxcsr", "_state(", "_mm_"});
}

// A float is stated narrower than the register it comes back in: the lane
// above it, which the packed conversion writes too, is no part of it.
TEST(FastX86Vector, TakesAStatedFloatFromTheLowLane) {
  const std::string Text = textWithStatedFloats();
  expectHas(Text, "double_to_float",
            {"float double_to_float(double xmm0_0)", "return (float)xmm0_0;"});
  expectHas(Text, "int_to_float",
            {"float int_to_float(", "return (float)(int32_t)"});
  for (const char *Name : {"double_to_float", "int_to_float"})
    expectLacks(Text, Name, {"_mm_", "__builtin_bit_cast", "uint64_t"});
  // Nor is what a scalar instruction leaves above its result.
  expectHas(Text, "scaled_if", {"float scaled_if(", " * "});
  expectLacks(Text, "scaled_if", {"<< 32", ">> 32"});
}

// Bytes taken across the parts a register was put together from are those
// of each part: nothing wider than the register is made up to take them.
TEST(FastX86Vector, TakesBytesAcrossPartsFromEach) {
  const std::string Text = text();
  expectHas(Text, "power",
            {"xmm0_0 = (uint64_t)(uint32_t)(xmm0_0 >> 32) << 32 | "});
  expectLacks(Text, "power", {"uint96_t", "uint128_t", "xmm0_1"});
}

// Read whole, a packed operation is what Intel's function for it returns.
TEST(FastX86Vector, NamesAPackedOperationReadWhole) {
  const std::string Text = text();
  expectHas(Text, "add_four",
            {"= _mm_add_ps(v1, v2);", "*(uint128_t *)rcx = v3;",
             "__neverd_require_aligned(rdx, 0x10);"});
  expectHas(Text, "scale_two", {"= _mm_mul_pd(v1, "});
  expectHas(Text, "double_to_float", {"_mm_cvtpd_ps("});
  expectHas(Text, "convert_four", {"= _mm_cvtepi32_ps(v1);"});
  expectHas(Text, "less_four", {"= _mm_cmplt_ps(v1, v2);"});
  expectHas(Text, "fused_four", {"= _mm_fmsub_ps(", ", v1, v2);"});
  // What is taken from what, and which of two is given back where neither is
  // less, the order of the operands says.
  expectHas(Text, "take_four", {"= _mm_sub_ps(v1, v2);"});
  expectHas(Text, "least_four", {"= _mm_min_ps(v1, v2);"});
  // The lanes a narrowing leaves zero are part of what it gives.
  expectHas(Text, "narrow_two",
            {"= _mm_cvtpd_ps(v1);", "*(uint128_t *)rdx = v2;"});
  // Whether an operand of a segment is aligned its address does not say.
  expectHas(Text, "of_segment", {"_state("});
  expectLacks(Text, "of_segment", {"_mm_", "__neverd_require_aligned"});
}

// The bytes of one lane are the operation on one number, also where the same
// operation is read whole; bytes across lanes are each lane's, unbroken.
TEST(FastX86Vector, ReadsOneLaneAsTheOperationOnOneNumber) {
  const std::string Text = text();
  expectHas(Text, "scale_two",
            {"_mm_mul_pd(v1, _mm_set1_pd(xmm1_0))",
             "return __builtin_bit_cast(double, (uint64_t)v1) * xmm1_0;"});
  expectHas(Text, "one_of_four", {" * "});
  expectLacks(Text, "one_of_four", {"_mm_"});
  expectHas(Text, "middle_two",
            {"(uint32_t)(v1 >> 32)", " << 32 | ", "(uint32_t)(v1 >> 64)"});
  expectLacks(Text, "middle_two", {"uint8_t", "_mm_"});
}

// A product and an addend rounded once, with the signs the instruction
// gives them.
TEST(FastX86Vector, WritesAFusedMultiplyAdd) {
  const std::string Text = text();
  expectHas(Text, "fused", {"return __builtin_fma(xmm1_0, xmm0_0, *r8);"});
  expectHas(Text, "fused_less",
            {"return __builtin_fma(-xmm2_0, xmm1_0, xmm0_0);"});
}

// Code that reads the floating state itself keeps what each operation does
// to it.
TEST(FastX86Vector, KeepsPackedStateWhereTheFunctionReadsIt) {
  const std::string Text = text();
  expectHas(Text, "keeps_state",
            {"__neverd_x86_read_mxcsr()", "__neverd_x86_fp_arith_state("});
  expectLacks(Text, "keeps_state", {"_mm_add_ps"});
}

// A vector register put in the frame and taken back is the caller's, not
// part of what the function does, also where only one way saves it. One the
// function reads from there is shown.
TEST(FastX86Vector, HidesAVectorRegisterSavedForTheCaller) {
  const std::string Text = text();
  for (const char *Name : {"saves_vector", "saves_late"})
    expectLacks(Text, Name, {"xmm6", "local_", "__neverd_require_aligned"});
  expectHas(Text, "saves_vector", {"return xmm0_0 + xmm1_0;"});
  expectHas(Text, "reads_saved", {"xmm6_0"});
  expectHas(Text, "stores_vector", {"local_18 = "});
}

// Windows calls a function with the stack at a known place in its 16 bytes,
// which decides whether a frame's slot is aligned: a check that passes says
// nothing, one that fails stays.
TEST(FastX86Vector, LeavesOutACheckTheEntryStackDecides) {
  const std::string Text = text();
  expectLacks(Text, "stores_vector", {"__neverd_require_aligned"});
  const std::string Odd = functionText(Text, "odd_frame");
  const size_t First = Odd.find("__neverd_require_aligned(&local_30, 0x10);");
  ASSERT_NE(First, std::string::npos) << Odd;
  EXPECT_EQ(Odd.find("__neverd_require_aligned", First + 1), std::string::npos)
      << Odd;
  // An exception with an error code enters its handler on an aligned stack.
  const std::string Below =
      fasttest::decompile(image(/*Interrupted=*/true), WindowsFunctions);
  expectHas(Below, "odd_frame", {"local_30 = "});
  expectLacks(Below, "odd_frame", {"__neverd_require_aligned"});
}

// A check changes no memory: what is read on both sides of it is one value.
TEST(FastX86Vector, ReadsMemoryOnceAroundACheck) {
  const std::string Text = text();
  expectHas(Text, "read_twice",
            {"__neverd_require_aligned(rdx, 0x10);", "return v1 + v1;"});
}

// Atomic changes say how wide they are by the pointer they are given.
TEST(FastX86Vector, WritesALockedChangeAsWideAsItIs) {
  const std::string Text = text();
  expectHas(Text, "count", {"__atomic_add((uint32_t *)(rcx + 8), 1);"});
  expectHas(Text, "mark",
            {"__neverd_lock_or((uint32_t *)(rcx + 8), 4);",
             "__neverd_lock_bts((uint16_t *)rcx, 3);"});
}

// A function that keeps nine 64-byte registers over its branches, a part of
// each written apart, holds more parts of registers than the masks of live
// ones have bits for:
//
//   vmovdqu64 0x40*N(%rcx), %zmmN for N from 1 to 9;
//   movlps 0x280+8*N(%rcx), %xmmN for N from 1 to 9;
//   movq 0x400(%rcx), %r10; testq %r8, %r8; je 1f; incq (%rdx);
//   1: vmovq %r10, %xmm10; testq %r9, %r9; je 2f; incq (%rdx);
//   2: vmovdqu64 %zmmN, 0x40*N(%rdx) for N from 1 to 9;
//   vmovq %xmm10, 0x400(%rdx); ret
constexpr uint8_t ManyLiveCode[] = {
    0x62, 0xf1, 0xfe, 0x48, 0x6f, 0x49, 0x01, 0x62, 0xf1, 0xfe, 0x48, 0x6f,
    0x51, 0x02, 0x62, 0xf1, 0xfe, 0x48, 0x6f, 0x59, 0x03, 0x62, 0xf1, 0xfe,
    0x48, 0x6f, 0x61, 0x04, 0x62, 0xf1, 0xfe, 0x48, 0x6f, 0x69, 0x05, 0x62,
    0xf1, 0xfe, 0x48, 0x6f, 0x71, 0x06, 0x62, 0xf1, 0xfe, 0x48, 0x6f, 0x79,
    0x07, 0x62, 0x71, 0xfe, 0x48, 0x6f, 0x41, 0x08, 0x62, 0x71, 0xfe, 0x48,
    0x6f, 0x49, 0x09, 0x0f, 0x12, 0x89, 0x88, 0x02, 0x00, 0x00, 0x0f, 0x12,
    0x91, 0x90, 0x02, 0x00, 0x00, 0x0f, 0x12, 0x99, 0x98, 0x02, 0x00, 0x00,
    0x0f, 0x12, 0xa1, 0xa0, 0x02, 0x00, 0x00, 0x0f, 0x12, 0xa9, 0xa8, 0x02,
    0x00, 0x00, 0x0f, 0x12, 0xb1, 0xb0, 0x02, 0x00, 0x00, 0x0f, 0x12, 0xb9,
    0xb8, 0x02, 0x00, 0x00, 0x44, 0x0f, 0x12, 0x81, 0xc0, 0x02, 0x00, 0x00,
    0x44, 0x0f, 0x12, 0x89, 0xc8, 0x02, 0x00, 0x00, 0x4c, 0x8b, 0x91, 0x00,
    0x04, 0x00, 0x00, 0x4d, 0x85, 0xc0, 0x74, 0x03, 0x48, 0xff, 0x02, 0xc4,
    0x41, 0xf9, 0x6e, 0xd2, 0x4d, 0x85, 0xc9, 0x74, 0x03, 0x48, 0xff, 0x02,
    0x62, 0xf1, 0xfe, 0x48, 0x7f, 0x4a, 0x01, 0x62, 0xf1, 0xfe, 0x48, 0x7f,
    0x52, 0x02, 0x62, 0xf1, 0xfe, 0x48, 0x7f, 0x5a, 0x03, 0x62, 0xf1, 0xfe,
    0x48, 0x7f, 0x62, 0x04, 0x62, 0xf1, 0xfe, 0x48, 0x7f, 0x6a, 0x05, 0x62,
    0xf1, 0xfe, 0x48, 0x7f, 0x72, 0x06, 0x62, 0xf1, 0xfe, 0x48, 0x7f, 0x7a,
    0x07, 0x62, 0x71, 0xfe, 0x48, 0x7f, 0x42, 0x08, 0x62, 0x71, 0xfe, 0x48,
    0x7f, 0x4a, 0x09, 0xc5, 0x79, 0xd6, 0x92, 0x00, 0x04, 0x00, 0x00, 0xc3,
};

// What such a function computes is written where a later block reads it, by
// way of a register without a bit too, and nowhere else.
TEST(FastX86Vector, KeepsWhatIsReadPastTheMasksOfLiveRegisters) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Image.Base = Image.Entry = Base;
  fasttest::mapBytes(Image, ".text", Base,
                     SegmentFlags::Readable | SegmentFlags::Executable,
                     std::begin(ManyLiveCode), std::end(ManyLiveCode));
  const std::string Text = fasttest::decompile(Image, {{Base, "moves_state"}});
  expectHas(Text, "moves_state", {"    r10 = v", "xmm9_7 = v", "xmm10 = v"});
  expectLacks(Text, "moves_state", {"xmm10_", "zf = "});
}

// The one-byte instruction that raises a debug exception is no call.
TEST(FastX86Vector, WritesTheDebugExceptionAsItsByte) {
  expectHas(text(), "stop_here", {"__asm__(\".byte 0xf1\");"});
}
