//===- CImageObjectTests.cpp - Image data declared as C objects -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "SourceCallExecution.h"
#include "gtest/gtest.h"

#include "neverd/DataAccessWidths.h"
#include "neverd/Limits.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/render/CTypeFormat.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/support/Parallel.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/raw_ostream.h"

#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace neverd;

namespace {

constexpr auto NotFound = std::string::npos;
constexpr va_t TextVA = 0x1000, RodataVA = 0x2000, DataVA = 0x4000;
// Strings and a format in the readonly segment.
constexpr va_t Gbk = RodataVA, Utf8 = RodataVA + 0x10, Wide = RodataVA + 0x40,
               Format = RodataVA + 0x60;
// Pointer slots and scalars in the writable segment.
constexpr va_t Utf8Slot = DataVA, WideSlot = DataVA + 0x08,
               Counter = DataVA + 0x10, Unnamed = DataVA + 0x18,
               CallSlot = DataVA + 0x20;

void put(std::vector<uint8_t> &Bytes, va_t Offset,
         std::initializer_list<uint8_t> Values) {
  std::copy(Values.begin(), Values.end(), Bytes.begin() + Offset);
}

void putText(std::vector<uint8_t> &Bytes, va_t Offset,
             const std::string &Text) {
  std::copy(Text.begin(), Text.end(), Bytes.begin() + Offset);
}

void putPointer(std::vector<uint8_t> &Bytes, va_t Offset, uint64_t Value) {
  for (unsigned I = 0; I < 8; ++I)
    Bytes[Offset + I] = static_cast<uint8_t>(Value >> (8 * I));
}

Symbol dataSymbol(std::string Name, va_t Addr, uint64_t Size) {
  Symbol Sym;
  Sym.Name = std::move(Name);
  Sym.Addr = Addr;
  Sym.Size = Size;
  return Sym;
}

Segment segment(const char *Name, va_t VA, std::vector<uint8_t> Data,
                SegmentFlags Flags) {
  Segment Seg;
  Seg.Name = Name;
  Seg.VA = VA;
  Seg.Size = Data.size();
  Seg.Flags = Flags;
  Seg.Data = std::move(Data);
  return Seg;
}

/// A program's strings and the data that reaches them, as a compiler lays
/// out `const char *u8s = "中文 hello";` and `const char gbk[12] = ...`.
BinaryImage objectImage() {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  std::vector<uint8_t> Rodata(0x80, 0);
  // "中文字符" in GBK, in an object of twelve bytes.
  put(Rodata, Gbk - RodataVA, {0xD6, 0xD0, 0xCE, 0xC4, 0xD7, 0xD6, 0xB7, 0xFB});
  putText(Rodata, Utf8 - RodataVA, "中文 hello");
  // u"宽字符中文字符串" in UTF-16LE.
  put(Rodata, Wide - RodataVA,
      {0xBD, 0x5B, 0x57, 0x5B, 0x26, 0x7B, 0x2D, 0x4E, 0x87, 0x65, 0x57, 0x5B,
       0x26, 0x7B, 0x32, 0x4E});
  putText(Rodata, Format - RodataVA, "%p\n");
  std::vector<uint8_t> Data(0x28, 0);
  putPointer(Data, Utf8Slot - DataVA, Utf8);
  putPointer(Data, WideSlot - DataVA, Wide);
  put(Data, Counter - DataVA, {5});
  putPointer(Data, Unnamed - DataVA, 0x1234);
  // The call slot stays zero, as a GOT entry the dynamic linker fills.
  Img.Segments.push_back(
      segment(".text", TextVA, std::vector<uint8_t>(0x10),
              SegmentFlags::Readable | SegmentFlags::Executable));
  Img.Segments.push_back(
      segment(".rodata", RodataVA, std::move(Rodata), SegmentFlags::Readable));
  Img.Segments.push_back(
      segment(".data", DataVA, std::move(Data),
              SegmentFlags::Readable | SegmentFlags::Writable));
  Img.DataPtrRelocSlots.insert(Utf8Slot);
  Img.Symbols = {dataSymbol("gbk", Gbk, 12), dataSymbol("u8s", Utf8Slot, 8),
                 dataSymbol("u16s", WideSlot, 8),
                 dataSymbol("counter", Counter, 4)};
  return Img;
}

ExprPtr load(va_t Addr, TypeRef Type) {
  return HighExpr::makeLoad(HighExpr::makeConst(Addr, 8), std::move(Type));
}

HighStmt callStatement(ExprPtr Call) {
  HighStmt Statement;
  Statement.Kind = StmtKind::Call;
  Statement.CallExpr = std::move(Call);
  return Statement;
}

HighStmt returnStatement(ExprPtr Value) {
  HighStmt Statement;
  Statement.Kind = StmtKind::Return;
  Statement.RetVal = std::move(Value);
  return Statement;
}

HighFunc function(const char *Name, TypeRef ReturnType, va_t Entry) {
  HighFunc Func;
  Func.Name = Name;
  Func.Entry = Entry;
  Func.ReturnType = std::move(ReturnType);
  return Func;
}

/// Functions that pass the strings to libc, read the scalars and call through
/// the slot, as decompiled C prints them, with the widths of the image's
/// accesses \p Widths where the listing's names are wanted.
std::string emitObjects(const BinaryImage &Img, std::vector<HighFunc> *Out,
                        const DataAccessWidths *Widths = nullptr) {
  std::vector<HighFunc> Funcs;
  HighFunc Show = function("show", NdType::makeVoid(), TextVA);
  Show.Body = {
      callStatement(HighExpr::makeCall(
          "puts", 0x1100,
          {HighExpr::makeConst(Gbk, 8, ConstantAddressProvenance::Address)})),
      callStatement(HighExpr::makeCall(
          "puts", 0x1100, {load(Utf8Slot, NdType::makeInt(8, true))})),
      callStatement(HighExpr::makeCall(
          "printf", 0x1110,
          {HighExpr::makeConst(Format, 8, ConstantAddressProvenance::Address),
           load(WideSlot, NdType::makeInt(8, true))}))};
  Funcs.push_back(std::move(Show));
  HighFunc ReadCounter =
      function("read_counter", NdType::makeInt(4, true), TextVA + 4);
  ReadCounter.Body = {returnStatement(load(Counter, NdType::makeInt(4, true)))};
  Funcs.push_back(std::move(ReadCounter));
  HighFunc ReadUnnamed =
      function("read_unnamed", NdType::makeInt(8, true), TextVA + 8);
  ReadUnnamed.Body = {returnStatement(load(Unnamed, NdType::makeInt(8, true)))};
  Funcs.push_back(std::move(ReadUnnamed));
  HighFunc Resolve = function("resolve", NdType::makeInt(8, true), TextVA + 12);
  auto Through = HighExpr::makeCall("indirect", 0x1120, {});
  Through->IsIndirectCall = true;
  Through->IndirectTarget = load(CallSlot, NdType::makeInt(8, false));
  Through->Type = NdType::makeInt(8, true);
  Resolve.Body = {returnStatement(std::move(Through))};
  Funcs.push_back(std::move(Resolve));
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  Options.Image = &Img;
  Options.AccessWidths = Widths;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  EXPECT_TRUE(HighCEmitter().emit(Funcs, OS, Options));
  if (Out)
    *Out = std::move(Funcs);
  return Source;
}

TEST(CImageObjects, StringsDeclareTheirTextAndScalarsTheirValues) {
  const BinaryImage Img = objectImage();
  const std::string Source = emitObjects(Img, nullptr);
  // A string reached by its address is its array; the object's size keeps
  // the zero bytes after the text.
  EXPECT_NE(Source.find("const char gbk[12] = "
                        "\"\\xD6\\xD0\\xCE\\xC4\\xD7\\xD6\\xB7\\xFB\"; "
                        "/* GBK \"中文字符\" */"),
            NotFound)
      << Source;
  // A pointer slot holding a read-only string's address is its pointer.
  EXPECT_NE(Source.find("const char *u8s = \"中文 hello\";"), NotFound)
      << Source;
  EXPECT_NE(Source.find("const char16_t *u16s = u\"宽字符中文字符串\";"),
            NotFound)
      << Source;
  EXPECT_EQ(Source.find("#include <uchar.h>"), NotFound) << Source;
  EXPECT_NE(Source.find("#ifndef __cplusplus\ntypedef uint16_t char16_t;\n"),
            NotFound)
      << Source;
  EXPECT_NE(Source.find("int32_t counter = 5;"), NotFound) << Source;
  // Unnamed data reads as the listing names it, with the value it holds.
  EXPECT_NE(Source.find("int64_t qword_4018 = 0x1234;"), NotFound) << Source;
  EXPECT_NE(Source.find("off_4020;"), NotFound) << Source;
  EXPECT_NE(Source.find("off_4020)()"), NotFound) << Source;
  // String parameters and variadic arguments take the pointers C has.
  EXPECT_NE(Source.find("puts(gbk"), NotFound) << Source;
  EXPECT_NE(Source.find("puts(u8s"), NotFound) << Source;
  EXPECT_NE(Source.find("printf(\"%p\\n\", u16s"), NotFound) << Source;
}

TEST(CImageObjects, CalledSlotsTakeTheListingsNames) {
  // The listing names a slot the code only calls through as a pointer, and
  // one the code also reads by the width of its reads (`mov rax, [slot];
  // call rax`).
  const BinaryImage Img = objectImage();
  for (const bool Read : {false, true}) {
    DataAccessWidths Widths;
    if (Read)
      Widths.add(CallSlot, 8);
    const std::string Source = emitObjects(Img, nullptr, &Widths);
    EXPECT_NE(Source.find((Read ? "qword_" : "off_") +
                          llvm::utohexstr(CallSlot) + ")()"),
              NotFound)
        << Source;
  }
}

TEST(CImageObjects, RelocatedSlotNamesATargetCDoesNotDeclare) {
  // A relocated slot that holds the address of data no symbol sizes: C
  // declares no object to point at, so the slot keeps the number and the
  // comment names the target as the listing does.
  BinaryImage Img = objectImage();
  constexpr va_t Slot = Unnamed, Target = Counter + 4;
  std::vector<uint8_t> &Data = Img.Segments.back().Data;
  putPointer(Data, Slot - DataVA, Target);
  Img.DataPtrRelocSlots.insert(Slot);
  Img.Symbols.push_back(dataSymbol("table", Target, 0));
  HighFunc Read = function("read_slot", NdType::makeInt(8, true), TextVA);
  Read.Body = {returnStatement(load(Slot, NdType::makeInt(8, true)))};
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  Options.Image = &Img;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit({Read}, OS, Options));
  OS.flush();
  EXPECT_NE(Source.find(" = 0x" + llvm::utohexstr(Target) + "; /* &table */"),
            NotFound)
      << Source;
}

TEST(CImageObjects, AReadOnlyPointerKeepsItsRelocatedInitializer) {
  BinaryImage Img = objectImage();
  constexpr va_t Cell = RodataVA + 0x70;
  putPointer(Img.Segments[1].Data, Cell - RodataVA, Counter);
  Img.Symbols.push_back(dataSymbol("cell", Cell, 8));
  Img.DataPtrRelocSlots.insert(Cell);
  const auto Word = NdType::makeInt(8, false);
  HighFunc Read = function("read_address", Word, TextVA);
  Read.Body = {returnStatement(load(Cell, Word))};
  const auto Int = NdType::makeInt(4, false);
  HighFunc Value = function("read_counter", Int, TextVA + 4);
  Value.Body = {returnStatement(load(Counter, Int))};
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit({Read, Value}, OS, Options));
  OS.flush();
  source_call_execution_test::compileAndRun(Source + R"(
int main(void) {
    return read_counter() != 5 || read_address() != (uintptr_t)&counter;
}
)");
}

TEST(CImageObjects, DereferencingARelocatedCellSizesItsUnnamedInitialTarget) {
  BinaryImage Img = objectImage();
  std::erase_if(Img.Symbols,
                [](const Symbol &Sym) { return Sym.Addr == Counter; });
  putPointer(Img.Segments.back().Data, Utf8Slot - DataVA, Counter);
  const auto Word = NdType::makeInt(4, false);
  HighFunc Read = function("read_slot", Word, TextVA);
  Read.Body = {returnStatement(
      HighExpr::makeLoad(load(Utf8Slot, NdType::makeInt(8, false)), Word))};
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit({Read}, OS, Options));
  OS.flush();
  source_call_execution_test::compileAndRun(Source + R"(
int main(void) {
    uint32_t replacement = 17;
    if (read_slot() != 5) return 1;
    u8s = (uintptr_t)&replacement;
    return read_slot() != replacement;
}
)");
}

TEST(CImageObjects, DeclaredObjectsHoldTheImageBytes) {
  const BinaryImage Img = objectImage();
  const std::string Source = emitObjects(Img, nullptr);
  // The C compiles without integer and pointer confusion, and each object
  // holds what the image does.
  const std::string Check = Source + R"(
#include <string.h>
int main(void) {
  static const unsigned char GbkBytes[12] = {0xD6, 0xD0, 0xCE, 0xC4,
                                             0xD7, 0xD6, 0xB7, 0xFB};
  show();
  if (sizeof gbk != 12 || memcmp(gbk, GbkBytes, 12))
    return 1;
  if (strcmp(u8s, "\xE4\xB8\xAD\xE6\x96\x87 hello"))
    return 2;
  if (u16s[0] != 0x5BBD || u16s[7] != 0x4E32 || u16s[8])
    return 3;
  if (read_counter() != 5 || read_unnamed() != 0x1234)
    return 4;
  return 0;
}
)";
  source_call_execution_test::compileAndRun(
      Check, {"-Werror=int-conversion", "-Werror=incompatible-pointer-types"});
}

TEST(CImageObjects, WrittenSlotsKeepTheirMachineValue) {
  for (const bool Relocated : {false, true}) {
    SCOPED_TRACE(Relocated);
    BinaryImage Img = objectImage();
    // The same initial bits are a scalar unless the loader relocates them.
    // A store requires writable integer storage in either case.
    if (!Relocated)
      Img.DataPtrRelocSlots.erase(Utf8Slot);
    HighFunc Func = function("replace", NdType::makeVoid(), TextVA);
    HighStmt Store;
    Store.Kind = StmtKind::Store;
    Store.StoreAddr = HighExpr::makeConst(Utf8Slot, 8);
    Store.StoreVal = HighExpr::makeConst(0, 8);
    Store.StoreVal->Type = NdType::makeInt(8, true);
    Func.Body = {std::move(Store)};
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::ELF;
    Options.Image = &Img;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(HighCEmitter().emit({Func}, OS, Options));
    OS.flush();
    if (Relocated) {
      EXPECT_NE(Source.find("int64_t u8s = (uintptr_t)"), NotFound) << Source;
      EXPECT_EQ(Source.find("int64_t u8s = 0x2010;"), NotFound) << Source;
    } else {
      EXPECT_NE(Source.find("int64_t u8s = 0x2010;"), NotFound) << Source;
      EXPECT_EQ(Source.find("\"中文 hello\""), NotFound) << Source;
    }
    std::string Check = Source + R"(
#include <string.h>
int main(void) {
)";
    if (Relocated)
      Check += R"(
  if (u8s == 0 || u8s == 0x2010 ||
      strcmp((const char *)(uintptr_t)u8s, "\xE4\xB8\xAD\xE6\x96\x87 hello"))
    return 1;
)";
    else
      Check += R"(
  if (u8s != 0x2010)
    return 1;
)";
    Check += R"(
  replace();
  return u8s != 0;
}
)";
    source_call_execution_test::compileAndRun(
        Check,
        {"-Werror=int-conversion", "-Werror=incompatible-pointer-types"});
  }
}

TEST(CImageObjects, WideAndNonFiniteValuesKeepTheirBytes) {
  // A vector constant pool entry and a NaN have no C literal; each object
  // still holds the image's bytes.
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  std::vector<uint8_t> Rodata(0x20, 0);
  for (unsigned I = 0; I < 16; ++I)
    Rodata[I] = static_cast<uint8_t>(0xF0 + I);
  putPointer(Rodata, 0x10, 0x7FF8000000000123ull);
  Img.Segments.push_back(
      segment(".text", TextVA, std::vector<uint8_t>(0x10),
              SegmentFlags::Readable | SegmentFlags::Executable));
  Img.Segments.push_back(
      segment(".rodata", RodataVA, std::move(Rodata), SegmentFlags::Readable));
  const TypeRef U64 = NdType::makeInt(8, false);
  HighFunc High = function("high_half", U64, TextVA);
  auto Half = HighExpr::makeBinop(NdOp::SUBBYTES,
                                  load(RodataVA, NdType::makeInt(16, true)),
                                  HighExpr::makeConst(8, 4));
  Half->Type = U64;
  High.Body = {returnStatement(std::move(Half))};
  HighFunc Nan = function("nan_bits", U64, TextVA + 4);
  Nan.Body = {returnStatement(
      HighExpr::makeBitCast(load(RodataVA + 0x10, NdType::makeFloat(8)), U64))};
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  Options.Image = &Img;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit({High, Nan}, OS, Options));
  OS.flush();
  source_call_execution_test::compileAndRun(Source + R"(
int main(void) {
  if (high_half() != 0xFFFEFDFCFBFAF9F8ull)
    return 1;
  return nan_bits() != 0x7FF8000000000123ull;
}
)");
}

TEST(CImageObjects, AccessesTypeObjectsTheCodeAlsoTakesTheAddressOf) {
  // `__do_global_dtors_aux` stores one byte to `completed.0`, and
  // `deregister_tm_clones` only takes its address. Whichever function comes
  // first, the object is the byte the store writes: declared wider,
  // `completed_x2E_0 = 1;` writes past it.
  constexpr va_t Done = DataVA + 0x14, Marker = DataVA + 0x16;
  BinaryImage Img = objectImage();
  Img.Symbols.push_back(dataSymbol("done", Done, 1));
  // A label with no size, which nothing reads or writes.
  Img.Symbols.push_back(dataSymbol("marker", Marker, 0));
  auto Mark = [] {
    HighFunc Func = function("mark", NdType::makeVoid(), TextVA);
    HighStmt Store;
    Store.Kind = StmtKind::Store;
    Store.StoreAddr = HighExpr::makeConst(Done, 8);
    Store.StoreVal = HighExpr::makeConst(1, 1);
    Store.StoreVal->Type = NdType::makeInt(1, true);
    Func.Body = {std::move(Store)};
    return Func;
  };
  auto AddressOf = [](const char *Name, va_t Addr, va_t Entry) {
    HighFunc Func = function(Name, NdType::makeInt(8, true), Entry);
    Func.Body = {returnStatement(
        HighExpr::makeConst(Addr, 8, ConstantAddressProvenance::Address))};
    return Func;
  };
  for (bool AddressFirst : {true, false}) {
    SCOPED_TRACE(AddressFirst);
    std::vector<HighFunc> Funcs;
    Funcs.push_back(AddressOf("done_address", Done, TextVA + 4));
    Funcs.push_back(Mark());
    if (!AddressFirst)
      std::swap(Funcs[0], Funcs[1]);
    Funcs.push_back(AddressOf("marker_address", Marker, TextVA + 8));
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::ELF;
    Options.Image = &Img;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(HighCEmitter().emit(Funcs, OS, Options));
    EXPECT_NE(Source.find("int8_t done"), NotFound) << Source;
    // The unsized address keeps its remaining storage; the sized byte
    // above still has its scalar type.
    const std::string Check = Source + R"(
int main(void) {
  mark();
  if (sizeof done != 1 || done != 1)
    return 1;
  if (done_address() != (int64_t)(uintptr_t)&done)
    return 2;
  if (sizeof marker != 18)
    return 3;
  const unsigned char *bytes = (const unsigned char *)(uintptr_t)marker_address();
  for (unsigned i = 0; i < 18; ++i)
    if (bytes[i] != (i == 2 ? 0x34 : i == 3 ? 0x12 : 0))
      return 4;
  return 0;
}
)";
    source_call_execution_test::compileAndRun(
        Check,
        {"-Werror=int-conversion", "-Werror=incompatible-pointer-types"});
  }
}

TEST(CImageObjects, AnIndexedTableIsDeclaredWhole) {
  // `table[i & 15]` reads the table at a variable offset: the whole sized
  // object is declared, and the read goes through it, not through the
  // image address it had.
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  std::vector<uint8_t> Rodata(0x20, 0);
  for (unsigned I = 0; I < 16; ++I)
    Rodata[I] = static_cast<uint8_t>(3 * I + 7);
  Img.Segments.push_back(
      segment(".text", TextVA, std::vector<uint8_t>(0x10),
              SegmentFlags::Readable | SegmentFlags::Executable));
  Img.Segments.push_back(
      segment(".rodata", RodataVA, std::move(Rodata), SegmentFlags::Readable));
  Img.Symbols = {dataSymbol("table", RodataVA, 16)};
  const TypeRef U64 = NdType::makeInt(8, false);
  MedVar Index;
  Index.Kind = MedVar::Param;
  Index.Id = 0;
  Index.Size = 8;
  Index.TheArch = Arch::X64;
  auto Masked = HighExpr::makeBinop(
      NdOp::INT_AND, HighExpr::makeVar(Index, U64), HighExpr::makeConst(15, 8));
  Masked->Type = U64;
  auto Address = HighExpr::makeBinop(
      NdOp::INT_ADD, Masked,
      HighExpr::makeConst(RodataVA, 8, ConstantAddressProvenance::Address));
  Address->Type = U64;
  auto Read = HighExpr::makeLoad(Address, NdType::makeInt(1, false));
  auto Wide = HighExpr::makeUnary(NdOp::INT_ZEXT, Read);
  Wide->Type = U64;
  HighFunc Lookup = function("lookup", U64, TextVA);
  Lookup.Params = {{"arg0", U64}};
  Lookup.Body = {returnStatement(Wide)};
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  Options.Image = &Img;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit({Lookup}, OS, Options));
  OS.flush();
  EXPECT_NE(Source.find("table[16] = {"), NotFound) << Source;
  EXPECT_NE(Source.find("&table[0] + (arg0 & 0xF)"), NotFound) << Source;
  source_call_execution_test::compileAndRun(Source + R"(
int main(void) {
  for (uint64_t i = 0; i < 40; ++i)
    if (lookup(i) != 3 * (i & 15) + 7)
      return 1;
  return 0;
}
)");
}

TEST(CImageObjects, AnAddressIntoAnObjectReachesAllOfIt) {
  // `p = &vals[1]` and `vals[1 + i]` start inside the object: the whole
  // object is declared, and each address is the place in it.
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  std::vector<uint8_t> Rodata(0x20, 0);
  for (unsigned I = 0; I < 4; ++I)
    Rodata[4 * I] = static_cast<uint8_t>(10 * (I + 1));
  Img.Segments.push_back(
      segment(".text", TextVA, std::vector<uint8_t>(0x10),
              SegmentFlags::Readable | SegmentFlags::Executable));
  Img.Segments.push_back(
      segment(".rodata", RodataVA, std::move(Rodata), SegmentFlags::Readable));
  Img.Symbols = {dataSymbol("vals", RodataVA, 16)};
  const TypeRef U64 = NdType::makeInt(8, false);
  const TypeRef I32 = NdType::makeInt(4, true);
  MedVar Index;
  Index.Kind = MedVar::Param;
  Index.Id = 0;
  Index.Size = 8;
  Index.TheArch = Arch::X64;
  auto Scaled = HighExpr::makeBinop(
      NdOp::INT_MULT, HighExpr::makeVar(Index, U64), HighExpr::makeConst(4, 8));
  Scaled->Type = U64;
  auto Address = HighExpr::makeBinop(
      NdOp::INT_ADD, Scaled,
      HighExpr::makeConst(RodataVA + 4, 8, ConstantAddressProvenance::Address));
  Address->Type = U64;
  HighFunc After = function("after_first", I32, TextVA);
  After.Params = {{"arg0", U64}};
  After.Body = {returnStatement(HighExpr::makeLoad(Address, I32))};
  HighFunc Third = function("third", I32, TextVA + 4);
  Third.Body = {returnStatement(HighExpr::makeLoad(
      HighExpr::makeConst(RodataVA + 8, 8, ConstantAddressProvenance::Address),
      I32))};
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  Options.Image = &Img;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit({After, Third}, OS, Options));
  OS.flush();
  EXPECT_NE(Source.find("vals[16] = {"), NotFound) << Source;
  source_call_execution_test::compileAndRun(Source + R"(
int main(void) {
  if (after_first(0) != 20 || after_first(2) != 40)
    return 1;
  return third() != 30;
}
)");
}

TEST(CImageObjects, AnAddressTheCodeKeepsReachesTheWholeObject) {
  // `return vals;` and `return &vals[2];` hand out pointers that the caller
  // reads past their first element: the whole object is declared.
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  // Control characters: no string literal stands in for any part of it.
  std::vector<uint8_t> Rodata(0x20, 0);
  for (unsigned I = 0; I < 16; ++I)
    Rodata[I] = static_cast<uint8_t>(0x11 + I / 4);
  Img.Segments.push_back(
      segment(".text", TextVA, std::vector<uint8_t>(0x10),
              SegmentFlags::Readable | SegmentFlags::Executable));
  Img.Segments.push_back(
      segment(".rodata", RodataVA, std::move(Rodata), SegmentFlags::Readable));
  Img.Symbols = {dataSymbol("vals", RodataVA, 16)};
  const TypeRef U64 = NdType::makeInt(8, false);
  HighFunc Whole = function("whole", U64, TextVA);
  Whole.Body = {returnStatement(
      HighExpr::makeConst(RodataVA, 8, ConstantAddressProvenance::Address))};
  HighFunc Third = function("third_place", U64, TextVA + 4);
  Third.Body = {returnStatement(HighExpr::makeConst(
      RodataVA + 8, 8, ConstantAddressProvenance::Address))};
  for (const bool BothFunctions : {true, false}) {
    std::vector<HighFunc> Funcs = {Third};
    if (BothFunctions)
      Funcs.push_back(Whole);
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::ELF;
    Options.Image = &Img;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(HighCEmitter().emit(Funcs, OS, Options));
    OS.flush();
    EXPECT_NE(Source.find("vals[16] = {"), NotFound) << Source;
    source_call_execution_test::compileAndRun(Source + std::string(BothFunctions
                                                                       ? R"(
int main(void) {
  const int32_t *all = (const int32_t *)(uintptr_t)whole();
  const int32_t *third = (const int32_t *)(uintptr_t)third_place();
  return all[3] != 0x14141414 || third[0] != 0x13131313 ||
         third[1] != 0x14141414;
}
)"
                                                                       : R"(
int main(void) {
  const int32_t *third = (const int32_t *)(uintptr_t)third_place();
  return third[-2] != 0x11111111 || third[1] != 0x14141414;
}
)"));
  }
}

TEST(CImageObjects, MachOTextDataIsTheDataOfItsSection) {
  // Go and Rust on macOS keep constants in __TEXT's __rodata and __const,
  // whose segment is executable but whose sections hold no instructions.
  // An address the code keeps into one, as a Go string's, which runs into
  // the next with no terminator, is an object of the section's, declared
  // whole.  The unit declared only the bytes an access read, two of a
  // thirty-byte string the code passed on, and a relocated image's escape
  // with no extent fails the function.
  constexpr va_t Text = 0x100000000, Constants = 0x100001000;
  constexpr unsigned Bytes = 48;
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::MachO;
  Img.IsRelocatable = true;
  std::vector<uint8_t> Data(0x2000, 0);
  for (unsigned I = 0; I < Bytes; ++I)
    Data[Constants - Text + I] = static_cast<uint8_t>(0x80 + I);
  Img.Segments = {segment("__TEXT", Text, std::move(Data),
                          SegmentFlags::Readable | SegmentFlags::Executable)};
  Section Code;
  Code.Name = "__text";
  Code.SegmentName = "__TEXT";
  Code.VA = Text;
  Code.Size = 0x1000;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Code.Type = llvm::MachO::S_ATTR_PURE_INSTRUCTIONS |
              llvm::MachO::S_ATTR_SOME_INSTRUCTIONS;
  Section Constant;
  Constant.Name = "__rodata";
  Constant.SegmentName = "__TEXT";
  Constant.VA = Constants;
  Constant.Size = Bytes;
  // A linked image's section takes its segment's protection.
  Constant.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Constant.Type = llvm::MachO::S_REGULAR;
  Img.Sections = {Code, Constant};
  HighFunc Keeps = function("keeps", NdType::makeInt(8, false), Text + 0x100);
  Keeps.Body = {returnStatement(HighExpr::makeConst(
      Constants + 6, 8, ConstantAddressProvenance::DataAddress))};
  DataAccessWidths Widths;
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  Options.AccessWidths = &Widths;
  std::vector<CEmitterOptions::RefusedDefinition> Refused;
  Options.RefusedDefinitions = &Refused;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit({Keeps}, OS, Options));
  OS.flush();
  EXPECT_TRUE(Refused.empty())
      << (Refused.empty() ? "" : Refused.front().Reason) << Source;
  EXPECT_NE(Source.find("keeps(void) {"), NotFound) << Source;
  EXPECT_NE(Source.find("[" + std::to_string(Bytes) + "] = {"), NotFound)
      << Source;
  EXPECT_NE(Source.find("[6]"), NotFound) << Source;
}

TEST(CImageObjects, AReadOnlyWordABackingHoldsReadsAsItsValue) {
  // keeps passes on an address into __TEXT's __rodata, so the unit holds the
  // section's bytes in a backing.  reads loads a word of the same section
  // at a constant address: its value, as where no backing holds the bytes,
  // whatever another function does with the section's addresses.
  constexpr va_t Text = 0x100000000, Constants = 0x100001000;
  constexpr unsigned Bytes = 48;
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::MachO;
  std::vector<uint8_t> Data(0x2000, 0);
  for (unsigned I = 0; I < Bytes; ++I)
    Data[Constants - Text + I] = static_cast<uint8_t>(0x80 + I);
  Img.Segments = {segment("__TEXT", Text, std::move(Data),
                          SegmentFlags::Readable | SegmentFlags::Executable)};
  Section Code;
  Code.Name = "__text";
  Code.SegmentName = "__TEXT";
  Code.VA = Text;
  Code.Size = 0x1000;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Code.Type = llvm::MachO::S_ATTR_PURE_INSTRUCTIONS |
              llvm::MachO::S_ATTR_SOME_INSTRUCTIONS;
  Section Constant;
  Constant.Name = "__rodata";
  Constant.SegmentName = "__TEXT";
  Constant.VA = Constants;
  Constant.Size = Bytes;
  Constant.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Constant.Type = llvm::MachO::S_REGULAR;
  Img.Sections = {Code, Constant};
  HighFunc Keeps = function("keeps", NdType::makeInt(8, false), Text + 0x100);
  Keeps.Body = {returnStatement(HighExpr::makeConst(
      Constants + 6, 8, ConstantAddressProvenance::DataAddress))};
  HighFunc Reads = function("reads", NdType::makeInt(4, false), Text + 0x200);
  Reads.Body = {
      returnStatement(load(Constants + 8, NdType::makeInt(4, false)))};
  // A word the loader relocates holds the address it places, not the number
  // the file holds: relocated reads its backing's word.
  Img.DataPtrRelocSlots.insert(Constants + 16);
  HighFunc Relocated =
      function("relocated", NdType::makeInt(8, false), Text + 0x300);
  Relocated.Body = {
      returnStatement(load(Constants + 16, NdType::makeInt(8, false)))};
  DataAccessWidths Widths;
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  Options.AccessWidths = &Widths;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit({Keeps, Reads, Relocated}, OS, Options));
  OS.flush();
  // The backing holds the section's bytes, as words where one relocates.
  EXPECT_NE(Source.find("[" + std::to_string(Bytes) + "]"), NotFound) << Source;
  const size_t At = Source.find("reads(void) {");
  ASSERT_NE(At, NotFound) << Source;
  const std::string Body = Source.substr(At, Source.find('}', At) - At);
  EXPECT_NE(Body.find("0x8B8A8988"), NotFound) << Source;
  EXPECT_EQ(Body.find("[8]"), NotFound) << Source;
  const size_t RelocatedAt = Source.find("relocated(void) {");
  ASSERT_NE(RelocatedAt, NotFound) << Source;
  const std::string RelocatedBody =
      Source.substr(RelocatedAt, Source.find('}', RelocatedAt) - RelocatedAt);
  EXPECT_NE(RelocatedBody.find("[16]"), NotFound) << Source;
  EXPECT_EQ(RelocatedBody.find("0x9796959493929190"), NotFound) << Source;
}

void checkRuntimeSlotInReadOnlyBacking(BinaryFormat Format) {
  // The loader supplies the callback after mapping the read-only bytes.
  // A null file initializer has no relocation to identify that write.
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = Format;
  constexpr va_t Slot = RodataVA + 16;
  std::vector<uint8_t> Bytes(32);
  Bytes[24] = 63;
  Img.Segments = {
      segment(".before", RodataVA - 8, std::vector<uint8_t>(8),
              SegmentFlags::Readable),
      segment(".rdata", RodataVA, std::move(Bytes), SegmentFlags::Readable),
      segment(".after", RodataVA + 32, std::vector<uint8_t>(8),
              SegmentFlags::Readable)};
  constexpr auto Kind =
      RuntimeCallablePointerSlotKind::CastGuardOsDeterminedFailureMode;
  ASSERT_TRUE(Img.recordRuntimeCallablePointerSlot(RodataVA - 8, Kind));
  ASSERT_TRUE(Img.recordRuntimeCallablePointerSlot(RodataVA + 32, Kind));
  const auto Word = NdType::makeInt(8, false);
  HighFunc Keep = function("keep", Word, TextVA);
  Keep.Body = {returnStatement(HighExpr::makeConst(
      RodataVA + 6, 8, ConstantAddressProvenance::DataAddress))};
  auto Read = [&](const char *Name, va_t Address, unsigned Width) {
    const auto Type = NdType::makeInt(Width, false);
    auto F = function(Name, Type, TextVA + Address - RodataVA);
    F.Body = {returnStatement(load(Address, Type))};
    return F;
  };
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  DataAccessWidths Widths;
  Options.AccessWidths = &Widths;
  auto Emit = [&](std::string &Source) {
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(HighCEmitter().emit(
        {Keep, Read("read_slot", Slot, 8), Read("read_tail", Slot + 4, 4),
         Read("read_across", Slot - 1, 2), Read("read_next", Slot + 8, 4)},
        OS, Options));
    OS.flush();
  };

  // A slot on either side of this array leaves its storage immutable.
  std::string Adjacent;
  ASSERT_NO_FATAL_FAILURE(Emit(Adjacent));
  constexpr auto ReadOnly = "const unsigned char g_2000_bytes[32]";
  EXPECT_NE(Adjacent.find(ReadOnly), NotFound) << Adjacent;

  ASSERT_TRUE(Img.recordRuntimeCallablePointerSlot(Slot, Kind));
  ASSERT_FALSE(Img.hasRelocationProvenanceAt(Slot));
  std::string Source;
  ASSERT_NO_FATAL_FAILURE(Emit(Source));
  EXPECT_EQ(Source.find(ReadOnly), NotFound) << Source;
  EXPECT_NE(Source.find("return 0x3F;"), NotFound) << Source;
  EXPECT_NE(Source.find("unsigned char g_2000_bytes[32]"), NotFound) << Source;
  EXPECT_EQ(Source.find("const unsigned char g_2000_bytes"), NotFound)
      << Source;
  EXPECT_EQ(Source.find("neverd.ro."), NotFound) << Source;
  const std::string Program = Source + R"(
int main(void) {
  if (read_slot() || read_tail() || read_across()) return 1;
  unsigned char *slot = (unsigned char *)(uintptr_t)keep() + 10;
  slot[0] = 0x12;
  slot[7] = 0x34;
  return read_slot() != 0x3400000000000012ull || read_tail() != 0x34000000 ||
         read_across() != 0x1200 || read_next() != 63;
}
)";
  for (const char *Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(Program, {Level});
}

TEST(CImageObjects, RuntimeCallableSlotsKeepTheirLoadsInAReadOnlyBacking) {
  checkRuntimeSlotInReadOnlyBacking(BinaryFormat::COFF);
}

TEST(CImageObjects, ALoaderInitializedTableIsNotSharedAsImmutable) {
  checkRuntimeSlotInReadOnlyBacking(BinaryFormat::ELF);
}

TEST(CImageObjects, EscapingUnsizedAddressesKeepTheirImageStorage) {
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
    for (bool Named : {false, true}) {
      SCOPED_TRACE(::testing::Message() << int(Format) << '/' << Named);
      BinaryImage Img;
      Img.Arch = Arch::X64;
      Img.Bits = Bitness::Bits64;
      Img.Format = Format;
      std::vector<uint8_t> Data(96, 0xa5);
      for (unsigned I = 0; I < 64; ++I)
        Data[I] = I == 0 ? 0x80 : I == 1 ? 0 : (I * 13 + 3) & 255;
      Img.Segments = {
          segment(".text", TextVA, std::vector<uint8_t>(16),
                  SegmentFlags::Readable | SegmentFlags::Executable),
          segment(".rodata", RodataVA, std::move(Data),
                  SegmentFlags::Readable)};
      Img.Symbols = {dataSymbol("next_object", RodataVA + 64, 0)};
      if (Named)
        Img.Symbols.push_back(dataSymbol("payload", RodataVA, 0));
      const TypeRef U64 = NdType::makeInt(8, false);
      HighFunc Whole = function("whole", U64, TextVA);
      Whole.Body = {returnStatement(HighExpr::makeConst(
          RodataVA, 8, ConstantAddressProvenance::DataAddress))};
      HighFunc Interior = function("interior", U64, TextVA + 4);
      Interior.Body = {returnStatement(HighExpr::makeConst(
          RodataVA + 16, 8, ConstantAddressProvenance::DataAddress))};
      // Production naming is available, but no local load supplies an
      // extent: only the caller reads these bytes.
      DataAccessWidths Widths;
      CEmitterOptions Options;
      Options.TheArch = Img.Arch;
      Options.Format = Format;
      Options.Image = &Img;
      Options.AccessWidths = &Widths;
      std::string Source;
      llvm::raw_string_ostream OS(Source);
      ASSERT_TRUE(HighCEmitter().emit({Whole, Interior}, OS, Options));
      OS.flush();
      EXPECT_NE(Source.find("[64] = {"), NotFound) << Source;
      EXPECT_EQ(Source.find("[96]"), NotFound) << Source;
      const std::string Harness = Source + R"(
int main(void) {
  const unsigned char *all = (const unsigned char *)(uintptr_t)whole();
  const unsigned char *part = (const unsigned char *)(uintptr_t)interior();
  if (part != all + 16)
    return 1;
  for (unsigned i = 0; i < 64; ++i) {
    unsigned char expected = i == 0 ? 0x80 : i == 1 ? 0 : (i * 13 + 3) & 255;
    if (all[i] != expected || (part - 16)[i] != expected)
      return 2;
  }
  return 0;
}
)";
      for (llvm::StringRef Level : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            Harness, {Level, "-fsanitize=address,undefined",
                      "-fno-sanitize-recover=all"});
    }
  }
}

TEST(CImageObjects, SharedAddressUsesKeepStorageInEitherFunctionOrder) {
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
    for (bool Named : {false, true}) {
      BinaryImage Img;
      Img.Arch = Arch::X64;
      Img.Bits = Bitness::Bits64;
      Img.Format = Format;
      std::vector<uint8_t> Data(64);
      for (unsigned I = 0; I < Data.size(); ++I)
        Data[I] = I == 0 ? 0x80 : I == 1 ? 0 : (I * 13 + 3) & 255;
      Img.Segments = {
          segment(".text", TextVA, std::vector<uint8_t>(16),
                  SegmentFlags::Readable | SegmentFlags::Executable),
          segment(".data", DataVA, std::move(Data),
                  SegmentFlags::Readable | SegmentFlags::Writable)};
      if (Named)
        Img.Symbols.push_back(dataSymbol("payload", DataVA, 0));
      // These are two uses of the same node, not separately constructed
      // constants with the same address. Reading one byte does not bound
      // what the caller reaches through the returned pointer.
      const auto Address = HighExpr::makeConst(
          DataVA, 8, ConstantAddressProvenance::DataAddress);
      HighFunc Whole = function("whole", NdType::makeInt(8, false), TextVA);
      Whole.Body = {returnStatement(Address)};
      HighFunc Read =
          function("read_byte", NdType::makeInt(1, false), TextVA + 4);
      Read.Body = {
          returnStatement(HighExpr::makeLoad(Address, Read.ReturnType))};
      DataAccessWidths Widths;
      CEmitterOptions Options;
      Options.TheArch = Img.Arch;
      Options.Format = Format;
      Options.Image = &Img;
      Options.AccessWidths = &Widths;
      for (bool ReadFirst : {true, false}) {
        SCOPED_TRACE(::testing::Message()
                     << int(Format) << '/' << Named << '/' << ReadFirst);
        std::string Source;
        llvm::raw_string_ostream OS(Source);
        ASSERT_TRUE(
            HighCEmitter().emit(ReadFirst ? std::vector<HighFunc>{Read, Whole}
                                          : std::vector<HighFunc>{Whole, Read},
                                OS, Options));
        OS.flush();
        const std::string Harness = Source + R"(
int main(void) {
  if (read_byte() != 0x80)
    return 1;
  const unsigned char *all = (const unsigned char *)(uintptr_t)whole();
  for (unsigned i = 0; i < 64; ++i) {
    unsigned char expected = i == 0 ? 0x80 : i == 1 ? 0 : (i * 13 + 3) & 255;
    if (all[i] != expected)
      return 2;
  }
  return 0;
}
)";
        for (llvm::StringRef Level : {"-O0", "-O2"})
          source_call_execution_test::compileAndRun(
              Harness, {Level, "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all"});
      }
    }
  }
}

TEST(CImageObjects, EscapingUnsizedStorageBeyondTheEmbedLimitIsRefused) {
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
    for (bool Named : {false, true}) {
      BinaryImage Img;
      Img.Arch = Arch::X64;
      Img.Bits = Bitness::Bits64;
      Img.Format = Format;
      Img.IsRelocatable = Format == BinaryFormat::ELF;
      std::vector<uint8_t> Data(limits::kMaxSingleGlobalEmbedLen + 1, 0xa5);
      Data[0] = 0x80;
      Data[1] = 0;
      Img.Segments = {
          segment(".text", TextVA, std::vector<uint8_t>(16),
                  SegmentFlags::Readable | SegmentFlags::Executable),
          segment(".data", DataVA, std::move(Data),
                  SegmentFlags::Readable | SegmentFlags::Writable)};
      if (Named)
        Img.Symbols.push_back(dataSymbol("payload", DataVA, 0));
      HighFunc Whole = function("whole", NdType::makeInt(8, false), TextVA);
      Whole.Body = {returnStatement(HighExpr::makeConst(
          DataVA, 8, ConstantAddressProvenance::DataAddress))};
      DataAccessWidths Widths;
      for (bool ListingNames : {false, true}) {
        // Without listing names, only a symbol or ELF relocation admits
        // materializing an object for an otherwise unused address.
        if (!ListingNames && !Named && !Img.IsRelocatable)
          continue;
        SCOPED_TRACE(::testing::Message()
                     << int(Format) << '/' << Named << '/' << ListingNames);
        CEmitterOptions Options;
        Options.TheArch = Img.Arch;
        Options.Format = Format;
        Options.Image = &Img;
        Options.AccessWidths = ListingNames ? &Widths : nullptr;
        std::string Source;
        llvm::raw_string_ostream OS(Source);
        EXPECT_THROW(HighCEmitter().emit({Whole}, OS, Options),
                     std::invalid_argument);
        OS.flush();
        EXPECT_TRUE(Source.empty()) << Source;
      }
    }
  }
}

// A whole program's unit holds such a stretch whole, however long: it is the
// one unit that defines the image's data, and an address the code keeps into
// a section no symbol divides has no other storage. The addresses it keeps
// and the pointers the image relocates into the stretch stay as far apart as
// in the image, and read its bytes.
TEST(CImageObjects, AWholeProgramHoldsAStretchBeyondTheEmbedLimitWhole) {
  constexpr uint64_t Bytes = limits::kMaxSingleGlobalEmbedLen + 4096;
  constexpr va_t SlotsVA = RodataVA + 0x400000;
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
    SCOPED_TRACE(int(Format));
    BinaryImage Img;
    Img.Arch = Arch::X64;
    Img.Bits = Bitness::Bits64;
    Img.Format = Format;
    std::vector<uint8_t> Table(Bytes);
    for (uint64_t I = 0; I < Bytes; ++I)
      Table[I] = static_cast<uint8_t>(I * 13 + 3);
    std::vector<uint8_t> Slots(16);
    putPointer(Slots, 0, RodataVA + 5);
    putPointer(Slots, 8, RodataVA + Bytes - 7);
    Img.Segments = {
        segment(".text", TextVA, std::vector<uint8_t>(32),
                SegmentFlags::Readable | SegmentFlags::Executable),
        segment(".rodata", RodataVA, std::move(Table), SegmentFlags::Readable),
        segment(".data", SlotsVA, std::move(Slots),
                SegmentFlags::Readable | SegmentFlags::Writable)};
    Img.DataPtrRelocSlots = {SlotsVA, SlotsVA + 8};
    const TypeRef U64 = NdType::makeInt(8, false);
    const auto Keeps = [&](const char *Name, va_t Entry, va_t Address) {
      HighFunc Function = function(Name, U64, Entry);
      Function.Body = {returnStatement(HighExpr::makeConst(
          Address, 8, ConstantAddressProvenance::DataAddress))};
      return Function;
    };
    const auto Reads = [&](const char *Name, va_t Entry, va_t Slot) {
      HighFunc Function = function(Name, U64, Entry);
      Function.Body = {returnStatement(HighExpr::makeLoad(
          HighExpr::makeConst(Slot, 8, ConstantAddressProvenance::DataAddress),
          U64))};
      return Function;
    };
    const std::vector<HighFunc> Functions = {
        Keeps("low", TextVA, RodataVA + 8),
        Keeps("high", TextVA + 4, RodataVA + Bytes - 16),
        Reads("first", TextVA + 8, SlotsVA),
        Reads("second", TextVA + 12, SlotsVA + 8)};
    DataAccessWidths Widths;
    CEmitterOptions Options;
    Options.TheArch = Img.Arch;
    Options.Format = Format;
    Options.Image = &Img;
    Options.AccessWidths = &Widths;
    // Selected functions define no object this long.
    std::string Selected;
    llvm::raw_string_ostream SelectedOS(Selected);
    EXPECT_THROW(HighCEmitter().emit(Functions, SelectedOS, Options),
                 std::invalid_argument);
    Options.WholeProgram = true;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(HighCEmitter().emit(Functions, OS, Options));
    OS.flush();
    EXPECT_NE(Source.find("[" + std::to_string(Bytes) + "] = {"), NotFound)
        << Source.substr(0, 2048);
    if (Format != BinaryFormat::ELF)
      continue;
    const std::string Harness = Source + R"(
int main(void) {
  const unsigned long bytes = )" +
                                std::to_string(Bytes) +
                                R"(;
  const unsigned char *lo = (const unsigned char *)(uintptr_t)low();
  const unsigned char *hi = (const unsigned char *)(uintptr_t)high();
  if (hi - lo != (long)(bytes - 24))
    return 1;
  for (unsigned long i = 0; i < bytes - 8; i += 1021)
    if (lo[i] != (unsigned char)((i + 8) * 13 + 3))
      return 2;
  if ((const unsigned char *)(uintptr_t)first() != lo - 3 ||
      (const unsigned char *)(uintptr_t)second() != hi + 9)
    return 3;
  return 0;
}
)";
    source_call_execution_test::compileAndRun(
        Harness,
        {"-O1", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"});
  }
}

TEST(CImageObjects, ATableWhoseBytesReadAsTextStaysATable) {
  // {10, 20, 0x4241, 40}: the first word reads as the UTF-16 text "\n" and
  // the third as "AB", but no literal holds the table the caller reads.
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  std::vector<uint8_t> Rodata(0x20, 0);
  Rodata[0] = 10;
  Rodata[4] = 20;
  Rodata[8] = 'A';
  Rodata[9] = 'B';
  Rodata[12] = 40;
  Img.Segments.push_back(
      segment(".text", TextVA, std::vector<uint8_t>(0x10),
              SegmentFlags::Readable | SegmentFlags::Executable));
  Img.Segments.push_back(
      segment(".rodata", RodataVA, std::move(Rodata), SegmentFlags::Readable));
  Img.Symbols = {dataSymbol("vals", RodataVA, 16)};
  const TypeRef U64 = NdType::makeInt(8, false);
  HighFunc Whole = function("whole", U64, TextVA);
  Whole.Body = {returnStatement(
      HighExpr::makeConst(RodataVA, 8, ConstantAddressProvenance::Address))};
  HighFunc Third = function("third_place", U64, TextVA + 4);
  Third.Body = {returnStatement(HighExpr::makeConst(
      RodataVA + 8, 8, ConstantAddressProvenance::Address))};
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  Options.Image = &Img;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit({Whole, Third}, OS, Options));
  OS.flush();
  EXPECT_EQ(Source.find("L\""), NotFound) << Source;
  EXPECT_EQ(Source.find("\"AB\""), NotFound) << Source;
  source_call_execution_test::compileAndRun(Source + R"(
int main(void) {
  const int32_t *all = (const int32_t *)(uintptr_t)whole();
  const int32_t *third = (const int32_t *)(uintptr_t)third_place();
  return all[3] != 40 || third[0] != 0x4241 || third[-2] != 10;
}
)");
}

TEST(CImageObjects, ARelocatedPointerTableNamesWhatItPointsTo) {
  // `static int *const rows[3] = {a, b, c}`: the image relocates each slot,
  // so the table holds the arrays' addresses, which the rebuilt program
  // has elsewhere.  `rows[i][j]` reads through the table.
  constexpr va_t Rows = RodataVA, A = RodataVA + 0x40, B = RodataVA + 0x60,
                 C = RodataVA + 0x80;
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  std::vector<uint8_t> Rodata(0xA0, 0);
  putPointer(Rodata, 0, A);
  putPointer(Rodata, 8, B);
  putPointer(Rodata, 16, C);
  for (unsigned I = 0; I < 4; ++I) {
    Rodata[0x40 + 4 * I] = static_cast<uint8_t>(10 + I);
    Rodata[0x60 + 4 * I] = static_cast<uint8_t>(20 + I);
    Rodata[0x80 + 4 * I] = static_cast<uint8_t>(30 + I);
  }
  Img.Segments.push_back(
      segment(".text", TextVA, std::vector<uint8_t>(0x10),
              SegmentFlags::Readable | SegmentFlags::Executable));
  Img.Segments.push_back(
      segment(".rodata", RodataVA, std::move(Rodata), SegmentFlags::Readable));
  Img.Symbols = {dataSymbol("rows", Rows, 24), dataSymbol("a", A, 16),
                 dataSymbol("b", B, 16), dataSymbol("c", C, 16)};
  Img.DataPtrRelocSlots = {Rows, Rows + 8, Rows + 16};
  const TypeRef U64 = NdType::makeInt(8, false);
  const TypeRef I32 = NdType::makeInt(4, true);
  auto Param = [&](int Id) {
    MedVar V;
    V.Kind = MedVar::Param;
    V.Id = Id;
    V.Size = 8;
    V.TheArch = Arch::X64;
    return HighExpr::makeVar(V, U64);
  };
  auto Scaled = [&](ExprPtr Index, uint64_t Scale) {
    auto E = HighExpr::makeBinop(NdOp::INT_MULT, std::move(Index),
                                 HighExpr::makeConst(Scale, 8));
    E->Type = U64;
    return E;
  };
  auto Sum = [&](ExprPtr L, ExprPtr R) {
    auto E = HighExpr::makeBinop(NdOp::INT_ADD, std::move(L), std::move(R));
    E->Type = U64;
    return E;
  };
  auto Row = HighExpr::makeLoad(
      Sum(Scaled(Param(0), 8),
          HighExpr::makeConst(Rows, 8, ConstantAddressProvenance::Address)),
      U64);
  HighFunc Pick = function("pick", I32, TextVA);
  Pick.Params = {{"arg0", U64}, {"arg1", U64}};
  Pick.Body = {
      returnStatement(HighExpr::makeLoad(Sum(Row, Scaled(Param(1), 4)), I32))};
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  Options.Format = BinaryFormat::ELF;
  Options.Image = &Img;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit({Pick}, OS, Options));
  OS.flush();
  EXPECT_NE(Source.find("(uintptr_t)&b[0]"), NotFound) << Source;
  // A function in a separate unit can have an extern declaration
  // for the relocated rows without the definition of their union.
  const auto Start = Source.find("/* neverd.entry:");
  ASSERT_NE(Start, NotFound) << Source;
  const auto View = Source.substr(Start);
  EXPECT_EQ(View.find("rows.b["), NotFound) << Source;
  EXPECT_NE(View.find("(unsigned char *)&rows"), NotFound) << Source;
  source_call_execution_test::compileAndRun(std::string(R"(
#include <stdint.h>
extern union rows_words rows;
)") + View + R"(
union rows_words { uintptr_t w[3]; unsigned char b[24]; };
static int32_t values[] = {7, 22, 30};
union rows_words rows = { .w = {0, 0, (uintptr_t)values} };
int main(void) { return pick(2,1)!=22; }
)");

  source_call_execution_test::compileAndRun(Source + R"(
int main(void) {
  for (uint64_t i = 0; i < 3; ++i)
    for (uint64_t j = 0; j < 4; ++j)
      if (pick(i, j) != (int32_t)(10 * (i + 1) + j))
        return 1;
  return 0;
}
)");
}

/// An x86-64 ELF image with \p Rodata and \p Data at RodataVA and DataVA.
BinaryImage dataImage(std::vector<uint8_t> Rodata, std::vector<uint8_t> Data) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  Img.Segments.push_back(
      segment(".text", TextVA, std::vector<uint8_t>(0x20),
              SegmentFlags::Readable | SegmentFlags::Executable));
  Img.Segments.push_back(
      segment(".rodata", RodataVA, std::move(Rodata), SegmentFlags::Readable));
  Img.Segments.push_back(
      segment(".data", DataVA, std::move(Data),
              SegmentFlags::Readable | SegmentFlags::Writable));
  return Img;
}

std::string emitWithImage(const std::vector<HighFunc> &Funcs,
                          const BinaryImage &Img,
                          const DataAccessWidths *Widths = nullptr) {
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  Options.AccessWidths = Widths;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  EXPECT_TRUE(HighCEmitter().emit(Funcs, OS, Options));
  OS.flush();
  return Source;
}

ExprPtr dataParam(int Id) {
  MedVar V;
  V.Kind = MedVar::Param;
  V.Id = Id;
  V.Size = 8;
  V.TheArch = Arch::X64;
  return HighExpr::makeVar(V, NdType::makeInt(8, false));
}

ExprPtr cursorTemp(int Id) {
  MedVar V;
  V.Kind = MedVar::Temp;
  V.Id = Id;
  V.Size = 8;
  V.TheArch = Arch::X64;
  return HighExpr::makeVar(V, NdType::makeInt(8, false));
}

HighStmt cursorAssignment(int Id, ExprPtr Value) {
  HighStmt S;
  S.Kind = StmtKind::Assign;
  S.Dst = cursorTemp(Id);
  S.Val = std::move(Value);
  S.KeepsName = true;
  return S;
}

ExprPtr cursorArithmetic(NdOp Op, ExprPtr Left, ExprPtr Right) {
  auto E = HighExpr::makeBinop(Op, std::move(Left), std::move(Right));
  E->Type = NdType::makeInt(8, false);
  return E;
}

HighFunc cursorWalk(bool Backward, bool WriteOnly) {
  const TypeRef U64 = NdType::makeInt(8, false);
  HighFunc Walk = function("walk", U64, TextVA);
  Walk.Body = {cursorAssignment(0, HighExpr::makeConst(
                                       DataVA + (Backward ? 40 : 16), 8,
                                       ConstantAddressProvenance::DataAddress)),
               cursorAssignment(1, HighExpr::makeConst(4, 8)),
               cursorAssignment(2, HighExpr::makeConst(0, 8))};
  HighStmt Loop;
  Loop.Kind = StmtKind::While;
  Loop.Cond = cursorTemp(1);
  Loop.Body = {cursorAssignment(3, cursorTemp(0))};
  if (!WriteOnly)
    Loop.Body.push_back(cursorAssignment(
        2, cursorArithmetic(NdOp::INT_ADD, cursorTemp(2),
                            HighExpr::makeLoad(cursorTemp(3), U64))));
  HighStmt Store;
  Store.Kind = StmtKind::Store;
  Store.StoreAddr = cursorTemp(3);
  Store.StoreVal =
      WriteOnly ? HighExpr::makeConst(41, 8)
                : cursorArithmetic(NdOp::INT_ADD,
                                   HighExpr::makeLoad(cursorTemp(3), U64),
                                   HighExpr::makeConst(1, 8));
  Loop.Body.push_back(std::move(Store));
  auto View = std::make_shared<HighExpr>();
  View->Kind = ExprKind::Cast;
  View->Type = U64;
  View->Operands = {cursorArithmetic(Backward ? NdOp::INT_SUB : NdOp::INT_ADD,
                                     cursorTemp(3), HighExpr::makeConst(8, 8))};
  Loop.Body.push_back(cursorAssignment(0, std::move(View)));
  Loop.Body.push_back(
      cursorAssignment(1, cursorArithmetic(NdOp::INT_SUB, cursorTemp(1),
                                           HighExpr::makeConst(1, 8))));
  Walk.Body.push_back(std::move(Loop));
  Walk.Body.push_back(returnStatement(cursorTemp(2)));
  return Walk;
}

TEST(CImageObjects, AdvancingCursorsKeepTheWholeMutableImageObject) {
  // No symbol or direct access supplies the table's extent. Both directions
  // go through a second variable and a same-width cast on the backedge.
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
    for (bool Backward : {false, true}) {
      for (bool WriteOnly : {false, true}) {
        SCOPED_TRACE(::testing::Message()
                     << int(Format) << '/' << Backward << '/' << WriteOnly);
        std::vector<uint8_t> Data(56, 0xa5);
        const uint64_t Values[] = {9, 21, 35, 57};
        for (unsigned I = 0; I < 4; ++I)
          putPointer(Data, 16 + I * 8, Values[I]);
        BinaryImage Img = dataImage({}, std::move(Data));
        Img.Format = Format;
        HighFunc Address =
            function("image_bytes", NdType::makeInt(8, false), TextVA + 0x10);
        Address.Body = {returnStatement(HighExpr::makeConst(
            DataVA, 8, ConstantAddressProvenance::DataAddress))};
        const std::string Source =
            emitWithImage({cursorWalk(Backward, WriteOnly), Address}, Img);
        EXPECT_NE(Source.find("[56] = {"), NotFound) << Source;
        const std::string Harness =
            Source + "\n#include <string.h>\n#define WRITE_ONLY " +
            (WriteOnly ? "1" : "0") + R"(
int main(void) {
  unsigned char expected[56];
  memset(expected, 0xa5, sizeof expected);
  for (unsigned round = 0; round < 2; ++round) {
    if (walk() != (WRITE_ONLY ? 0 : 122 + round * 4))
      return 1;
    const uint64_t values[] = {9, 21, 35, 57};
    for (unsigned i = 0; i < 4; ++i) {
      uint64_t value = WRITE_ONLY ? 41 : values[i] + round + 1;
      memcpy(expected + 16 + i * 8, &value, 8);
    }
    if (memcmp((void *)(uintptr_t)image_bytes(), expected, sizeof expected))
      return 2;
  }
  return 0;
}
)";
        for (llvm::StringRef Level : {"-O0", "-O2"})
          source_call_execution_test::compileAndRun(
              Harness, {Level, "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all"});
      }
    }
  }
}

// A walk over a table ends at the address where the table does and what
// follows it begins. To the cursor, which stays in the table it walks, that
// address is one past the table's end, and the unit spells it so. Read as
// the object that begins there, it was the address of another object of the
// unit, which no pointer into the table equals: bzip2's walk over its suffix
// table, which ends where .dynamic begins, ran off the table. A value that
// is no such cursor meets the same address as what begins there, in the
// same function too.
TEST(CImageObjects, AWalksBoundIsOnePastTheObjectItWalks) {
  constexpr va_t TableVA = DataVA, NextVA = DataVA + 32;
  // The table ends its section, a named object follows it in one, or its
  // bytes are text, which an address of them alone would print as a string
  // of its own.
  enum class Table { EndsSection, Named, Text };
  for (const Table Kind : {Table::EndsSection, Table::Named, Table::Text}) {
    SCOPED_TRACE(int(Kind));
    BinaryImage Img;
    Img.Arch = Arch::X64;
    Img.Bits = Bitness::Bits64;
    Img.Format = BinaryFormat::ELF;
    const std::string Text = "abcdefghijklmnopqrstuvwxyz01234";
    std::vector<uint8_t> Bytes(32);
    const uint64_t Values[] = {9, 21, 35, 57};
    for (unsigned I = 0; I < 4; ++I)
      putPointer(Bytes, I * 8, Values[I]);
    if (Kind == Table::Text)
      std::copy(Text.begin(), Text.end(), Bytes.begin());
    Img.Segments = {segment(".text", TextVA, std::vector<uint8_t>(0x20),
                            SegmentFlags::Readable | SegmentFlags::Executable)};
    if (Kind == Table::Named) {
      Bytes.resize(64, 0xa5);
      Img.Segments.push_back(
          segment(".data", TableVA, std::move(Bytes),
                  SegmentFlags::Readable | SegmentFlags::Writable));
      Img.Symbols.push_back(dataSymbol("table", TableVA, 32));
      Img.Symbols.push_back(dataSymbol("after", NextVA, 32));
    } else {
      Img.Segments.push_back(
          segment(Kind == Table::Text ? ".rodata" : ".data.rel.ro", TableVA,
                  std::move(Bytes), SegmentFlags::Readable));
      Img.Segments.push_back(
          segment(".dynamic", NextVA, std::vector<uint8_t>(32, 0xa5),
                  SegmentFlags::Readable | SegmentFlags::Writable));
    }
    for (const Segment &Seg : llvm::drop_begin(Img.Segments)) {
      Section Holder;
      Holder.Name = Seg.Name;
      Holder.VA = Seg.VA;
      Holder.Size = Seg.Size;
      Holder.Flags = Seg.Flags;
      Img.Sections.push_back(std::move(Holder));
    }
    const TypeRef U64 = NdType::makeInt(8, false);
    const auto Next = [&] {
      return HighExpr::makeConst(NextVA, 8,
                                 ConstantAddressProvenance::DataAddress);
    };
    const auto Meets = [&](ExprPtr Value) {
      ExprPtr Test =
          HighExpr::makeBinop(NdOp::INT_EQUAL, std::move(Value), Next());
      Test->Type = NdType::makeInt(1, false);
      auto Wide = std::make_shared<HighExpr>();
      Wide->Kind = ExprKind::UnaryOp;
      Wide->Op = NdOp::INT_ZEXT;
      Wide->Type = U64;
      Wide->Operands = {std::move(Test)};
      return Wide;
    };
    // Each word read, and that one was: a walk that ends anywhere else
    // counts another number of them, whatever the bytes it runs into hold.
    const auto Counted = [&](ExprPtr Address) {
      return cursorArithmetic(
          NdOp::INT_ADD,
          cursorArithmetic(NdOp::INT_ADD, cursorTemp(2),
                           HighExpr::makeLoad(std::move(Address), U64)),
          HighExpr::makeConst(uint64_t(1) << 40, 8));
    };
    // walk(p): the sum of the table's words, and one more where p is the
    // address of what follows it.
    HighFunc Walk = function("walk", U64, TextVA);
    Walk.Params = {{"arg0", U64}};
    Walk.Body = {
        cursorAssignment(
            0, HighExpr::makeConst(TableVA, 8,
                                   ConstantAddressProvenance::DataAddress)),
        cursorAssignment(2, HighExpr::makeConst(0, 8))};
    HighStmt Loop;
    Loop.Kind = StmtKind::While;
    Loop.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, cursorTemp(0), Next());
    Loop.Cond->Type = NdType::makeInt(1, false);
    Loop.Body = {
        cursorAssignment(3, cursorTemp(0)),
        cursorAssignment(2, Counted(cursorTemp(3))),
        cursorAssignment(0, cursorArithmetic(NdOp::INT_ADD, cursorTemp(3),
                                             HighExpr::makeConst(8, 8)))};
    Walk.Body.push_back(std::move(Loop));
    Walk.Body.push_back(returnStatement(
        cursorArithmetic(NdOp::INT_ADD, cursorTemp(2), Meets(dataParam(0)))));
    // A cursor that may hold a caller's pointer too proves nothing of
    // where it is: the address it meets is what begins there.
    HighFunc Mixed = function("mixed", U64, TextVA + 0x8);
    Mixed.Params = {{"arg0", U64}, {"arg1", U64}};
    HighStmt Given;
    Given.Kind = StmtKind::If;
    Given.Cond = dataParam(1);
    Given.Body = {cursorAssignment(0, dataParam(0))};
    Mixed.Body = {
        cursorAssignment(
            0, HighExpr::makeConst(TableVA + 24, 8,
                                   ConstantAddressProvenance::DataAddress)),
        std::move(Given),
        returnStatement(Meets(cursorArithmetic(NdOp::INT_ADD, cursorTemp(0),
                                               HighExpr::makeConst(8, 8))))};
    HighFunc Begins = function("next_begins", U64, TextVA + 0x10);
    Begins.Body = {returnStatement(Next())};
    // back(): the same sum from the table's end down to its start. The
    // cursor starts where the table ends and what follows begins; it is
    // the table's end, since the address it is held against is the table's.
    HighFunc Back = function("back", U64, TextVA + 0x14);
    Back.Body = {cursorAssignment(0, Next()),
                 cursorAssignment(2, HighExpr::makeConst(0, 8))};
    HighStmt Down;
    Down.Kind = StmtKind::DoWhile;
    Down.Cond = HighExpr::makeBinop(
        NdOp::INT_NOTEQUAL, cursorTemp(0),
        HighExpr::makeConst(TableVA, 8,
                            ConstantAddressProvenance::DataAddress));
    Down.Cond->Type = NdType::makeInt(1, false);
    Down.Body = {
        cursorAssignment(3, cursorArithmetic(NdOp::INT_SUB, cursorTemp(0),
                                             HighExpr::makeConst(8, 8))),
        cursorAssignment(2, Counted(cursorTemp(3))),
        cursorAssignment(0, cursorTemp(3))};
    Back.Body.push_back(std::move(Down));
    Back.Body.push_back(returnStatement(cursorTemp(2)));
    // Neither does a cursor kept in the frame, which another view of its
    // bytes may write.
    HighFunc Spilled = function("spilled", U64, TextVA + 0x18);
    MedVar Slot;
    Slot.Kind = MedVar::Stack;
    Slot.Id = 7;
    Slot.StackOff = -16;
    Slot.Size = 8;
    Slot.TheArch = Arch::X64;
    HighStmt Keep;
    Keep.Kind = StmtKind::Assign;
    Keep.Dst = HighExpr::makeVar(Slot, U64);
    Keep.Val = HighExpr::makeConst(TableVA + 24, 8,
                                   ConstantAddressProvenance::DataAddress);
    Spilled.Body = {std::move(Keep),
                    returnStatement(Meets(cursorArithmetic(
                        NdOp::INT_ADD, HighExpr::makeVar(Slot, U64),
                        HighExpr::makeConst(8, 8))))};
    DataAccessWidths Widths;
    const std::string Source =
        emitWithImage({Walk, Mixed, Begins, Back, Spilled}, Img, &Widths);
    // The whole table; the walk reads nothing of what follows it.
    EXPECT_NE(Source.find("[32]"), NotFound) << Source;
    // What the last definition of \p Name returns.
    const auto Returned = [&](llvm::StringRef Name) {
      const size_t Begin = Source.rfind((Name + "(").str());
      const size_t Value =
          Begin == NotFound ? NotFound : Source.find("return ", Begin);
      const size_t End = Value == NotFound ? NotFound : Source.find(';', Value);
      return End == NotFound ? std::string()
                             : Source.substr(Value + 7, End - Value - 7);
    };
    const std::string Follows = Returned("next_begins");
    ASSERT_FALSE(Follows.empty()) << Source;
    EXPECT_NE(Returned("spilled").find("== " + Follows), NotFound) << Source;
    EXPECT_NE(Returned("mixed").find("== " + Follows), NotFound) << Source;
    const std::string Harness = Source +
                                "\n#include <string.h>\n#define TEXT " +
                                (Kind == Table::Text ? "1" : "0") + R"(
int main(void) {
  uint64_t sum = 122;
  if (TEXT) {
    static const char text[32] = "abcdefghijklmnopqrstuvwxyz01234";
    sum = 0;
    for (unsigned i = 0; i < 4; ++i) {
      uint64_t word;
      memcpy(&word, text + 8 * i, 8);
      sum += word;
    }
  }
  sum += 4ull << 40;
  if (walk(0) != sum || walk(next_begins()) != sum + 1)
    return 1;
  if (back() != sum)
    return 3;
  return mixed(next_begins() - 8, 1) != 1 ? 2 : 0;
}
)";
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(
          Harness,
          {Level, "-fsanitize=address,undefined", "-fno-sanitize-recover=all"});
  }
}

TEST(CImageObjects, KernelTypeComparisonRelocatesWithoutAListing) {
  // A batch need not have a listing or an access width. Nothing reads
  // the type object here: its identity alone determines the result.
  BinaryImage Img = dataImage({}, std::vector<uint8_t>(48));
  Img.Arch = Arch::AArch64;
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Kernel->EmbeddedData = {{DataVA, 16}};
  Img.AArch64LinuxKernel = Kernel;
  const auto U64 = NdType::makeInt(8, false);
  for (bool Copy : {false, true}) {
    const auto Match = [&](const char *Name, va_t Entry,
                           ConstantAddressProvenance P) {
      auto Token = HighExpr::makeConst(DataVA, 8, P);
      auto Value = HighExpr::makeBinop(NdOp::INT_EQUAL, dataParam(0),
                                       Copy ? cursorTemp(1) : Token);
      Value->Type = NdType::makeInt(1, false);
      HighFunc F = function(Name, Value->Type, Entry);
      F.Params = {{"arg0", U64}};
      if (Copy) {
        F.Body = {cursorAssignment(0, Token),
                  cursorAssignment(1, cursorTemp(0))};
      }
      F.Body.push_back(returnStatement(Value));
      return F;
    };
    using P = ConstantAddressProvenance;
    const auto Source =
        emitWithImage({Match("has_type", TextVA, P::Address),
                       Match("has_number", TextVA + 4, P::Scalar)},
                      Img);
    ASSERT_NE(Source.find("0x4000 .. 0x4010"), NotFound) << Source;
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(Source + R"(
int main(void) {
  uintptr_t address = (uintptr_t)g_4000_bytes;
  return !has_type(address) || has_type(address + 8) || has_type(0x4000) ||
         has_number(address) || !has_number(0x4000);
}
)",
                                                {Level});
  }
}

TEST(CImageObjects, KernelRODataArgumentsKeepTheirImageOwner) {
  // The linker merged constant data and ro_after_init into one RW
  // mapping. No listing or exact object symbol names the two suffixes.
  std::vector<uint8_t> Data(48);
  putText(Data, 5, "table");
  Data[12] = 37; // This escaped object extends past its first NUL.
  BinaryImage Img = dataImage({}, std::move(Data));
  Img.Arch = Arch::AArch64;
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Kernel->ReadOnlyData = {DataVA, DataVA + 16};
  // Embedded kallsyms alone bounds the writable slot that is passed on
  // by address. No listing names the slot, and no load reads it here.
  Kernel->EmbeddedData = {{DataVA + 24, 8}};
  Img.AArch64LinuxKernel = Kernel;
  Img.Symbols = {dataSymbol("after_init", DataVA + 16, 0)};
  const auto U64 = NdType::makeInt(8, false);
  HighFunc Pass = function("keep_word", U64, TextVA);
  Pass.Params = {{"arg0", U64}};
  Pass.Body = {returnStatement(dataParam(0))};
  // The same pointer can be kept in a temporary across calls.
  for (bool Hoist : {false, true}) {
    const auto Relay = [&](const char *Name, va_t Entry, va_t Addr,
                           ConstantAddressProvenance Kind) {
      auto Value = HighExpr::makeConst(Addr, 8, Kind);
      auto Call = HighExpr::makeCall("keep_word", TextVA,
                                     {Hoist ? cursorTemp(1) : Value});
      Call->Type = U64;
      HighFunc F = function(Name, U64, Entry);
      if (Hoist)
        F.Body = {cursorAssignment(0, Value),
                  cursorAssignment(1, cursorTemp(0))};
      F.Body.push_back(returnStatement(Call));
      return F;
    };
    using P = ConstantAddressProvenance;
    const auto Source = emitWithImage(
        {Pass, Relay("first", TextVA + 4, DataVA + 5, P::Address),
         Relay("suffix", TextVA + 8, DataVA + 7, P::DataAddress),
         Relay("number", TextVA + 12, DataVA + 5, P::Scalar),
         Relay("slot", TextVA + 16, DataVA + 24, P::Address),
         Relay("slot_number", TextVA + 20, DataVA + 24, P::Scalar)},
        Img);
    ASSERT_NE(Source.find("0x4000 .. 0x4010"), NotFound) << Source;
    ASSERT_NE(Source.find("0x4018 .. 0x4020"), NotFound) << Source;
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(Source + R"(
int main(void) {
  const char *s = (const char *)(uintptr_t)first();
  if (slot_number() != 0x4018 || slot() == slot_number()) return 1;
  unsigned char *p = (unsigned char *)(uintptr_t)slot();
  p[7] = 99;
  if (((unsigned char *)(uintptr_t)slot())[7] != 99) return 2;
  return number() != 0x4005 || (const char *)(uintptr_t)suffix() != s + 2 ||
         s[0] != 't' || s[2] != 'b' || s[4] != 'e' || s[5] != 0 || s[7] != 37;
}
)",
                                                {Level});
  }
}

TEST(CImageObjects, KernelCallEscapesAnAnonymousLinkedDataRecord) {
  // The linker kept two sized symbols, not the writable record between
  // them. Its identity escapes only as an argument. The adjacent objects
  // have independent lifetimes and must not be part of its storage.
  BinaryImage Img = dataImage({}, std::vector<uint8_t>(80));
  Img.Arch = Arch::AArch64;
  Img.AArch64LinuxKernel = std::make_shared<AArch64LinuxKernelMetadata>();
  auto &Contents = Img.Segments.back();
  Section Data;
  Data.Name = Contents.Name;
  Data.VA = Contents.VA;
  Data.Size = Data.FileSz = Contents.Size;
  Data.Flags = Contents.Flags;
  Img.Sections = {Data};
  Img.Symbols = {dataSymbol("before", DataVA, 32),
                 dataSymbol("after", DataVA + 64, 16)};
  const auto U64 = NdType::makeInt(8, false);
  HighFunc Pass = function("keep_record", U64, TextVA);
  Pass.Params = {{"arg0", U64}};
  Pass.Body = {returnStatement(dataParam(0))};
  using P = ConstantAddressProvenance;
  // The same pointer can be kept in a temporary across calls.
  for (bool Hoist : {false, true}) {
    const auto Relay = [&](const char *Name, va_t Entry, va_t Addr, P Kind) {
      auto Value = HighExpr::makeConst(Addr, 8, Kind);
      auto Call = HighExpr::makeCall("keep_record", TextVA,
                                     {Hoist ? cursorTemp(0) : Value});
      Call->Type = U64;
      HighFunc F = function(Name, U64, Entry);
      if (Hoist)
        F.Body.push_back(cursorAssignment(0, Value));
      F.Body.push_back(returnStatement(Call));
      return F;
    };
    const auto Source = emitWithImage(
        {Pass, Relay("record", TextVA + 4, DataVA + 32, P::Address),
         Relay("field", TextVA + 8, DataVA + 40, P::DataAddress),
         Relay("number", TextVA + 12, DataVA + 32, P::Scalar),
         Relay("fragment", TextVA + 16, DataVA + 40, P::AddressFragment)},
        Img);
    ASSERT_NE(Source.find("0x4020 .. 0x4040"), NotFound) << Source;
    for (llvm::StringRef Level : {"-O0", "-O2"})
      source_call_execution_test::compileAndRun(Source + R"(
int main(void) {
  if (number() != 0x4020 || fragment() != 0x4028 || record() == number()) return 1;
  unsigned char *p = (unsigned char *)(uintptr_t)record();
  if ((unsigned char *)(uintptr_t)field() != p + 8) return 2;
  p[31] = 47;
  return ((unsigned char *)(uintptr_t)field())[23] != 47;
}
)",
                                                {Level});
  }
}

TEST(CImageObjects, KernelTextStorageRequiresOnlyTextConsumers) {
  std::vector<uint8_t> Data(128);
  putText(Data, 8, "\001c%s");
  putText(Data, 24, "abc");
  Data[29] = 19;
  Data[31] = 23;
  putText(Data, 40, "%p");
  BinaryImage Img = dataImage({}, std::move(Data));
  Img.Arch = Arch::AArch64;
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Kernel->ReadOnlyData = {DataVA, DataVA + 96};
  Kernel->RoutineABIs[TextVA + 16] = AArch64LinuxRoutineABI::Printk;
  Img.AArch64LinuxKernel = Kernel;
  Img.Symbols = {dataSymbol("after_init", DataVA + 96, 0)};
  const auto Address = [](va_t Offset) {
    return HighExpr::makeConst(DataVA + Offset, 8,
                               ConstantAddressProvenance::Address);
  };
  const auto Print = [&](va_t Offset, ExprPtr Arg) {
    return callStatement(HighExpr::makeCall("_printk", TextVA + 16,
                                            {Address(Offset), std::move(Arg)}));
  };
  HighFunc F = function("log_text", NdType::makeVoid(), TextVA);
  auto Select = std::make_shared<HighExpr>();
  Select->Kind = ExprKind::BinOp;
  Select->Op = NdOp::SELECT;
  Select->Type = NdType::makeInt(8, false);
  Select->Operands = {dataParam(0), Address(24), Address(26)};
  F.Params = {{"arg0", Select->Type}};
  F.Body = {cursorAssignment(0, Select), Print(8, cursorTemp(0))};
  const auto Source = emitWithImage({F}, Img);
  EXPECT_NE(Source.find("0x4008 .. 0x400D"), NotFound) << Source;
  EXPECT_NE(Source.find("0x4018 .. 0x401C"), NotFound) << Source;
  // A later byte read through the same selected cursor reaches a second
  // item after the terminator. Text and non-text readers must still agree.
  const auto U8 = NdType::makeInt(1, false);
  auto Mixed = function("read_item", U8, TextVA + 4);
  Mixed.Params = F.Params;
  Mixed.Body = F.Body;
  Mixed.Body.push_back(returnStatement(HighExpr::makeLoad(
      cursorArithmetic(NdOp::INT_ADD, cursorTemp(0), HighExpr::makeConst(5, 8)),
      U8)));
  const auto Indexed = emitWithImage({Mixed}, Img);
  EXPECT_NE(Indexed.find("0x4000 .. 0x4060"), NotFound) << Indexed;
  const std::string Capture = R"(
static const char *seen;
static int calls;
int _printk(uintptr_t format, uint64_t text) {
  if (__builtin_memcmp((const char *)format, "\001c%s", 5)) return -1;
  seen = (const char *)(uintptr_t)text;
  return ++calls;
}
)";
  for (llvm::StringRef Level : {"-O0", "-O2"}) {
    source_call_execution_test::compileAndRun(Source + Capture + R"(
int main(void) {
  log_text(1);
  const char *start = seen;
  if (calls != 1 || __builtin_memcmp(start, "abc", 4)) return 1;
  log_text(0);
  return calls != 2 || seen != start + 2 || seen[0] != 'c' || seen[1];
}
)",
                                              {Level});
    source_call_execution_test::compileAndRun(Indexed + Capture + R"(
int main(void) {
  if (read_item(1) != 19 || calls != 1 || seen[5] != 19) return 1;
  return read_item(0) != 23 || calls != 2 || seen[5] != 23;
}
)",
                                              {Level});
  }
  const auto CheckWhole = [&] {
    const auto Whole = emitWithImage({F}, Img);
    EXPECT_NE(Whole.find("0x4000 .. 0x4060"), NotFound) << Whole;
  };
  // Same variable, unrelated node; different expression, same image address.
  F.Body.push_back(Print(40, cursorTemp(0)));
  CheckWhole();
  F.Body.back() = Print(40, Address(24));
  CheckWhole();
  // A shared expression escaping to another function is also not text-only.
  F.Body.pop_back();
  HighFunc Escape = function("escape", Select->Type, TextVA + 4);
  Escape.Body = {returnStatement(Select->Operands[1])};
  const auto Both = emitWithImage({F, Escape}, Img);
  EXPECT_NE(Both.find("0x4000 .. 0x4060"), NotFound) << Both;
  // A patched target no longer has a proved format contract.
  Img.BytePatchRanges = {{TextVA + 18, 1}};
  CheckWhole();
  // A modified format cannot establish the original argument roles.
  Img.BytePatchRanges = {{DataVA + 11, 1}};
  CheckWhole();
  Img.BytePatchRanges.clear();
  // The enclosing symbol still owns all its bytes when a coarser
  // kallsyms gap happens to have identical bounds.
  Kernel->EmbeddedData = {{DataVA, 96}};
  Img.Symbols.push_back(dataSymbol("messages", DataVA, 96));
  CheckWhole();
  Img.Symbols.pop_back();
  Kernel->EmbeddedData.clear();
  // A direct name without a loader-proven contract is insufficient.
  Kernel->RoutineABIs.clear();
  CheckWhole();
}

TEST(CImageObjects, RegisterIndexedObjectsKeepTheWholeBacking) {
  // The retained instruction carries its scale. The anonymous tables'
  // extents come from the loader, not a listing or a guessed CPU count.
  std::vector<uint8_t> Data(112);
  putPointer(Data, 32, 77);
  putPointer(Data, 96, 88);
  BinaryImage Img = dataImage({}, std::move(Data));
  Img.Arch = Arch::AArch64;
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Kernel->EmbeddedData = {{DataVA, 40}, {DataVA + 64, 40}};
  Img.AArch64LinuxKernel = Kernel;
  const auto U64 = NdType::makeInt(8, false);
  const auto Address = [](va_t VA) {
    return HighExpr::makeConst(VA, 8, ConstantAddressProvenance::DataAddress);
  };
  const auto Var = [&](bool Temp, int Id) {
    MedVar V;
    V.Kind = Temp ? MedVar::Temp : MedVar::Param;
    V.Id = Id;
    V.Size = 8;
    V.TheArch = Img.Arch;
    return HighExpr::makeVar(V, U64);
  };
  const auto Set = [&](va_t VA) {
    HighStmt S;
    S.Kind = StmtKind::Assign;
    S.Dst = Var(true, 0);
    S.Val = Address(VA);
    return S;
  };
  HighStmt Select;
  Select.Kind = StmtKind::IfElse;
  Select.Cond = Var(false, 1);
  Select.Body = {Set(DataVA + 64)};
  Select.ElseBody = {Set(DataVA)};
  auto Store = HighExpr::makeCall("indexed_store", 0,
                                  {Var(true, 0), Var(false, 0),
                                   HighExpr::makeConst(0xF8207901, 4),
                                   HighExpr::makeConst(42, 8)});
  Store->IntrinsicId = Intrinsic::A64_StoreRegisterOffset;
  Store->Type = NdType::makeVoid();
  HighFunc Write = function("set_index", U64, TextVA);
  Write.Params = {{"arg0", U64}, {"arg1", U64}};
  Write.Body = {Select, callStatement(Store),
                returnStatement(load(DataVA + 32, U64))};
  // Direct base, with no scalar access or intermediate definition.
  auto Load = HighExpr::makeCall("indexed_load", 0,
                                 {Address(DataVA + 64), Var(false, 0),
                                  HighExpr::makeConst(0xF8607900, 4)});
  Load->IntrinsicId = Intrinsic::A64_Load64RegisterOffset;
  Load->Type = U64;
  HighFunc Read = function("get_index", U64, TextVA + 4);
  Read.Params = {{"arg0", U64}};
  Read.Body = {returnStatement(Load)};
  EXPECT_NE(emitWithImage({Read}, Img).find("[40] = {"), NotFound);
  // The CPU offset can instead be in the base register. Only an
  // unscaled, full-width index is another address input.
  for (bool Scaled : {false, true}) {
    auto Flipped = HighExpr::makeCall(
        "flipped", 0,
        {Var(false, 0), Address(DataVA + 64),
         HighExpr::makeConst(Scaled ? 0xF8687800 : 0xF8686800, 4)});
    Flipped->IntrinsicId = Intrinsic::A64_Load64RegisterOffset;
    Flipped->Type = U64;
    HighFunc Other = function("flipped_index", U64, TextVA + 8);
    Other.Params = Read.Params;
    Other.Body = {returnStatement(Flipped)};
    const auto Variant = emitWithImage({Other}, Img);
    EXPECT_EQ(Variant.find("[40] = {") != NotFound, !Scaled) << Variant;
  }
  const auto Source = emitWithImage({Write, Read}, Img);
  EXPECT_NE(Source.find("0x4000 .. 0x4028"), NotFound) << Source;
  EXPECT_NE(Source.find("0x4040 .. 0x4068"), NotFound) << Source;
#if defined(__aarch64__)
  source_call_execution_test::compileAndRun(Source + R"(
int main(void) {
  return get_index(4) != 88 || set_index(4, 1) != 77 ||
         get_index(4) != 42 || set_index(4, 0) != 42;
}
)");
#endif
}

TEST(CImageObjects, SelectedListHeadsRelocateWithoutAListing) {
  const auto U64 = NdType::makeInt(8, false);
  std::vector<uint8_t> Data(48);
  putPointer(Data, 0, 0x1234);
  putPointer(Data, 16, 0x5678);
  BinaryImage Img = dataImage({}, std::move(Data));
  Img.Arch = Arch::AArch64;
  auto Kernel = std::make_shared<AArch64LinuxKernelMetadata>();
  Kernel->EmbeddedData = {{DataVA, 16}, {DataVA + 16, 16}, {DataVA + 32, 16}};
  Img.AArch64LinuxKernel = Kernel;
  const auto Address = [](va_t VA) {
    return HighExpr::makeConst(VA, 8, ConstantAddressProvenance::DataAddress);
  };
  for (bool Acquire : {false, true}) {
    SCOPED_TRACE(Acquire);
    auto Choice = std::make_shared<HighExpr>();
    Choice->Kind = ExprKind::BinOp;
    Choice->Op = NdOp::SELECT;
    Choice->Type = U64;
    Choice->Operands = {dataParam(0), Address(DataVA), Address(DataVA + 16)};
    HighFunc Read = function("read_head", U64, TextVA);
    Read.Params = {{"arg0", U64}};
    if (Acquire) {
      auto Call = HighExpr::makeCall("acquire", 0,
                                     {cursorTemp(0), HighExpr::makeConst(8, 4),
                                      HighExpr::makeConst(59, 4),
                                      HighExpr::makeConst(1, 4)});
      Call->IntrinsicId = Intrinsic::A64_LinuxAlternativeLoad;
      Call->Type = U64;
      Read.Body = {cursorAssignment(0, Choice), returnStatement(Call)};
    } else {
      Read.Body = {returnStatement(HighExpr::makeLoad(Choice, U64))};
    }
    const auto Source = emitWithImage({Read}, Img);
    ASSERT_NE(Source.find("&g_4000_bytes[0]"), NotFound) << Source;
    ASSERT_NE(Source.find("&g_4010_bytes[0]"), NotFound) << Source;
    EXPECT_EQ(Source.find("g_4020_bytes"), NotFound) << Source;
    if (Acquire) {
      EXPECT_NE(Source.find("ldar "), NotFound) << Source;
      EXPECT_NE(Source.find("ldapr "), NotFound) << Source;
    } else {
      source_call_execution_test::compileAndRun(Source + R"(
int main(void) {
  return read_head(1) != 0x1234 || read_head(0) != 0x5678;
}
)");
    }
  }
}

TEST(CImageObjects, SelectedAddressesShareTheDirectMemoryOwner) {
  const TypeRef U64 = NdType::makeInt(8, false);
  std::vector<uint8_t> Data(40, 0);
  putPointer(Data, 0, 0x1122334400000011ULL);
  putPointer(Data, 16, 0x9988776600000022ULL);
  BinaryImage Img = dataImage({}, std::move(Data));
  const auto Select = [] {
    HighStmt Branch;
    Branch.Kind = StmtKind::IfElse;
    Branch.Cond = dataParam(0);
    const auto Set = [](va_t Address) {
      return cursorAssignment(
          0, HighExpr::makeConst(Address, 8,
                                 ConstantAddressProvenance::DataAddress));
    };
    Branch.Body = {Set(DataVA + 16)};
    Branch.ElseBody = {Set(DataVA)};
    return Branch;
  };
  // The second slot has no direct access or symbol. The first has both
  // a direct read and an indirect partial write. No cursor advances.
  HighFunc Read = function("read_pick", U64, TextVA);
  Read.Params = {{"arg0", U64}};
  Read.Body = {Select(), cursorAssignment(1, cursorTemp(0)),
               returnStatement(HighExpr::makeLoad(cursorTemp(1), U64))};
  HighFunc Set = function("set_pick", U64, TextVA + 8);
  Set.Params = Read.Params;
  HighStmt Store;
  Store.Kind = StmtKind::Store;
  Store.StoreAddr = cursorTemp(0);
  Store.StoreVal = HighExpr::makeConst(0x7e, 4);
  Set.Body = {Select(), std::move(Store), returnStatement(load(DataVA, U64))};
  HighFunc Number = function("number", U64, TextVA + 16);
  Number.Body = {returnStatement(
      HighExpr::makeConst(DataVA + 16, 8, ConstantAddressProvenance::Scalar))};
  HighFunc Small = function("small", NdType::makeInt(1, false), TextVA + 24);
  Small.Body = {returnStatement(load(DataVA, Small.ReturnType))};
  const auto Source = emitWithImage({Small, Read, Set, Number}, Img);
  EXPECT_EQ(Source.find("[40] = {"), NotFound) << Source;
  for (llvm::StringRef Level : {"-O0", "-O2"})
    source_call_execution_test::compileAndRun(Source + R"(
int main(void) {
  if (small() != 0x11 || number() != 0x4010 ||
      read_pick(0) != 0x1122334400000011ULL ||
      read_pick(1) != 0x9988776600000022ULL)
    return 1;
  if (set_pick(1) != 0x1122334400000011ULL ||
      read_pick(1) != 0x998877660000007eULL)
    return 2;
  return set_pick(0) != 0x112233440000007eULL || small() != 0x7e ||
         read_pick(0) != 0x112233440000007eULL;
}
)",
                                              {Level});
}

TEST(CImageObjects, DisplacedCursorsShareStorageWithTheArrayTheyWalk) {
  const TypeRef U64 = NdType::makeInt(8, false);
  std::vector<uint8_t> Data(48);
  const uint64_t Values[] = {5, 9, 21, 35, 57, 77};
  for (unsigned I = 0; I < 6; ++I)
    putPointer(Data, I * 8, Values[I]);
  BinaryImage Img = dataImage({}, std::move(Data));
  Section Storage;
  Storage.Name = ".data";
  Storage.VA = DataVA;
  Storage.Size = 48;
  Storage.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Img.Sections.push_back(Storage);
  Img.Symbols = {dataSymbol("lead", DataVA, 8),
                 dataSymbol("table", DataVA + 8, 32),
                 dataSymbol("after", DataVA + 40, 8)};
  auto Address = [](uint64_t Offset) {
    return HighExpr::makeConst(DataVA + Offset, 8,
                               ConstantAddressProvenance::DataAddress);
  };
  HighFunc Read = function("read_first", U64, TextVA + 0x10);
  Read.Body = {returnStatement(HighExpr::makeLoad(Address(8), U64))};
  for (bool Backward : {false, true})
    for (bool Preincrement : {false, true}) {
      SCOPED_TRACE(::testing::Message() << Backward << '/' << Preincrement);
      HighFunc Walk = function("walk", U64, TextVA);
      Walk.Body = {cursorAssignment(0, Address(Backward ? 40 : 0)),
                   cursorAssignment(1, HighExpr::makeConst(4, 8)),
                   cursorAssignment(2, HighExpr::makeConst(0, 8))};
      auto Next = [&] {
        return cursorArithmetic(Backward ? NdOp::INT_SUB : NdOp::INT_ADD,
                                cursorTemp(3), HighExpr::makeConst(8, 8));
      };
      auto Slot = [&] { return Preincrement ? cursorTemp(0) : Next(); };
      HighStmt Loop;
      Loop.Kind = StmtKind::While;
      Loop.Cond = cursorTemp(1);
      Loop.Body = {cursorAssignment(3, cursorTemp(0))};
      if (Preincrement)
        Loop.Body.push_back(cursorAssignment(0, Next()));
      Loop.Body.push_back(cursorAssignment(
          2, cursorArithmetic(NdOp::INT_ADD, cursorTemp(2),
                              HighExpr::makeLoad(Slot(), U64))));
      HighStmt Store;
      Store.Kind = StmtKind::Store;
      Store.StoreAddr = Slot();
      Store.StoreVal =
          cursorArithmetic(NdOp::INT_ADD, HighExpr::makeLoad(Slot(), U64),
                           HighExpr::makeConst(1, 8));
      Loop.Body.push_back(std::move(Store));
      if (!Preincrement)
        Loop.Body.push_back(cursorAssignment(0, Next()));
      Loop.Body.push_back(
          cursorAssignment(1, cursorArithmetic(NdOp::INT_SUB, cursorTemp(1),
                                               HighExpr::makeConst(1, 8))));
      Walk.Body.push_back(std::move(Loop));
      Walk.Body.push_back(returnStatement(cursorTemp(2)));

      const auto Source = emitWithImage({Walk, Read}, Img);
      const auto Harness = Source + R"(
int main(void) {
  for (unsigned i = 0; i != 3; ++i)
    if (walk() != 122 + 4*i || read_first() != 10 + i)
      return 1;
  return 0;
}
)";
      for (llvm::StringRef Level : {"-O0", "-O2"})
        source_call_execution_test::compileAndRun(
            Harness, {Level, "-fsanitize=address,undefined",
                      "-fno-sanitize-recover=all"});
    }
}

TEST(CImageObjects, JoiningCursorStorageNeedsOneAdjacentCompleteAccess) {
  const TypeRef U64 = NdType::makeInt(8, false);
  enum class Case {
    Direct,
    Split,
    TwoStarts,
    Partial,
    Variable,
    AsValue,
    Object
  };
  for (Case C : {Case::Direct, Case::Split, Case::TwoStarts, Case::Partial,
                 Case::Variable, Case::AsValue, Case::Object}) {
    SCOPED_TRACE(int(C));
    BinaryImage Img = dataImage({}, std::vector<uint8_t>(48, 0x81));
    Img.IsRelocatable = C == Case::Object;
    Section Storage;
    Storage.Name = ".data";
    Storage.VA = DataVA;
    Storage.Size = C == Case::Split ? 8 : 48;
    Storage.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
    Img.Sections.push_back(Storage);
    if (C == Case::Split) {
      Storage.VA += 8;
      Storage.Size = 40;
      Img.Sections.push_back(Storage);
    }
    Img.Symbols = {dataSymbol("lead", DataVA, 8),
                   dataSymbol("table", DataVA + 8, 32),
                   dataSymbol("after", DataVA + 40, 8)};
    HighFunc F = function("inspect", U64, TextVA);
    auto Start = [](va_t Address) {
      return cursorAssignment(
          0, HighExpr::makeConst(Address, 8,
                                 ConstantAddressProvenance::DataAddress));
    };
    F.Body.push_back(Start(DataVA));
    if (C == Case::TwoStarts)
      F.Body.push_back(Start(DataVA + 40));
    if (C == Case::Variable)
      F.Params = {{"arg0", U64}};
    const auto Offset =
        C == Case::Variable
            ? dataParam(0)
            : HighExpr::makeConst(C == Case::Partial ? 36 : 8, 8);
    const auto Address = cursorArithmetic(NdOp::INT_ADD, cursorTemp(0), Offset);
    F.Body.push_back(returnStatement(
        C == Case::AsValue ? Address : HighExpr::makeLoad(Address, U64)));
    const auto Source = emitWithImage({F}, Img);
    EXPECT_EQ(Source.find("0x4000 .. 0x4028") != NotFound, C == Case::Direct)
        << Source;
  }
}

TEST(CImageObjects, CursorStorageIsIndependentOfFunctionAndWorkerOrder) {
  BinaryImage Img = dataImage({}, std::vector<uint8_t>(56, 0x80));
  std::vector<HighFunc> Funcs;
  for (unsigned I = 0; I < 40; ++I) {
    HighFunc F = cursorWalk(I % 2, I % 3 == 0);
    F.Name = "walk_" + std::to_string(I);
    F.Entry = TextVA + I * 0x10;
    Funcs.push_back(std::move(F));
  }
  const unsigned Saved = workerThreadOverride().load();
  setWorkerThreadCount(1);
  const std::string Serial = emitWithImage(Funcs, Img);
  setWorkerThreadCount(4);
  const std::string Parallel = emitWithImage(Funcs, Img);
  setWorkerThreadCount(Saved);
  EXPECT_EQ(Serial, Parallel);
  EXPECT_NE(Serial.find("[56] = {"), NotFound) << Serial;
}

TEST(CImageObjects, CursorStorageNeedsAnAddressPreservingMemoryPath) {
  const TypeRef U64 = NdType::makeInt(8, false);
  BinaryImage Img = dataImage({}, std::vector<uint8_t>(56, 0x80));
  for (unsigned Mode = 0; Mode < 4; ++Mode) {
    SCOPED_TRACE(Mode);
    HighFunc F = function("inspect", U64, TextVA);
    auto Base =
        HighExpr::makeConst(DataVA, 8,
                            Mode == 0 ? ConstantAddressProvenance::Scalar
                                      : ConstantAddressProvenance::DataAddress);
    ExprPtr Value = Base;
    if (Mode == 1)
      Value = HighExpr::makeLoad(Base, U64);
    if (Mode == 2) {
      auto Narrow = std::make_shared<HighExpr>();
      Narrow->Kind = ExprKind::Cast;
      Narrow->Type = NdType::makeInt(4, false);
      Narrow->Operands = {Base};
      Value = HighExpr::makeUnary(NdOp::INT_ZEXT, Narrow);
      Value->Type = U64;
    }
    F.Body = {cursorAssignment(0, Value),
              cursorAssignment(0, cursorArithmetic(NdOp::INT_ADD, cursorTemp(0),
                                                   HighExpr::makeConst(8, 8))),
              returnStatement(Mode == 3
                                  ? cursorTemp(0)
                                  : HighExpr::makeLoad(cursorTemp(0), U64))};
    const std::string Source = emitWithImage({F}, Img);
    EXPECT_EQ(Source.find("[56]"), NotFound) << Source;
  }
}

TEST(CImageObjects, RelativeStringExtentIncludesOnlyThroughTheTerminator) {
  // Two relative entries followed by their strings, then unrelated data.
  // A single function queries the image directly; a unit shares an index.
  const TypeRef U64 = NdType::makeInt(8, false);
  const auto Base = [] {
    return HighExpr::makeConst(RodataVA, 8, ConstantAddressProvenance::Address);
  };
  auto Index =
      cursorArithmetic(NdOp::INT_AND, dataParam(0), HighExpr::makeConst(1, 8));
  auto Scaled =
      cursorArithmetic(NdOp::INT_MULT, Index, HighExpr::makeConst(8, 8));
  auto Entry =
      HighExpr::makeLoad(cursorArithmetic(NdOp::INT_ADD, Base(), Scaled), U64);
  auto Target = cursorArithmetic(NdOp::INT_ADD, Base(), Entry);
  auto First = HighExpr::makeLoad(Target, NdType::makeInt(1, false));
  HighFunc F = function("lookup", U64, TextVA);
  F.Params = {{"arg0", U64}};
  F.Body = {returnStatement(First)};
  HighFunc Other = function("unrelated", U64, TextVA + 8);
  Other.Body = {returnStatement(HighExpr::makeConst(0, 8))};
  for (unsigned Offset : {17, 23, 24}) {
    SCOPED_TRACE(Offset);
    std::vector<uint8_t> Bytes(32);
    putPointer(Bytes, 0, 16);
    putPointer(Bytes, 8, 20);
    putText(Bytes, 16, "cat");
    putText(Bytes, 20, "dog");
    auto Img = dataImage(std::move(Bytes), {});
    Img.Symbols.push_back(dataSymbol("offsets", RodataVA, 16));
    Img.Relocations.emplace_back().Address = RodataVA + Offset;
    for (bool Indexed : {false, true}) {
      SCOPED_TRACE(Indexed);
      std::vector<HighFunc> Funcs{F};
      if (Indexed)
        Funcs.push_back(Other);
      const auto C = emitWithImage(Funcs, Img);
      EXPECT_EQ(C.find("[24] = {") != NotFound, Offset == 24) << C;
      if (Offset == 24)
        source_call_execution_test::compileAndRun(C + R"(
int main(void) { return lookup(0) != 'c' || lookup(1) != 'd'; }
)");
    }
  }
}

TEST(CImageObjects, DirectBoundedTablesKeepTheirExtent) {
  const TypeRef U64 = NdType::makeInt(8, false);
  std::vector<uint8_t> Data(56, 0xa5);
  for (unsigned I = 0; I < 4; ++I)
    putPointer(Data, 16 + I * 8, 9 + I * 13);
  BinaryImage Img = dataImage({}, std::move(Data));
  HighFunc F = function("lookup", U64, TextVA);
  F.Params = {{"arg0", U64}};
  F.Body = {cursorAssignment(0, cursorArithmetic(NdOp::INT_AND, dataParam(0),
                                                 HighExpr::makeConst(3, 8)))};
  auto Address = cursorArithmetic(
      NdOp::INT_ADD,
      HighExpr::makeConst(DataVA + 16, 8,
                          ConstantAddressProvenance::DataAddress),
      cursorArithmetic(NdOp::INT_MULT, cursorTemp(0),
                       HighExpr::makeConst(8, 8)));
  F.Body.push_back(returnStatement(HighExpr::makeLoad(Address, U64)));
  DataAccessWidths Widths;
  for (bool ListingNames : {false, true}) {
    SCOPED_TRACE(ListingNames);
    const std::string Source =
        emitWithImage({F}, Img, ListingNames ? &Widths : nullptr);
    EXPECT_NE(Source.find("[32] = {"), NotFound) << Source;
    EXPECT_EQ(Source.find("[56]"), NotFound) << Source;
    source_call_execution_test::compileAndRun(Source + R"(
int main(void) {
  for (uint64_t i = 0; i < 16; ++i)
    if (lookup(i) != 9 + (i & 3) * 13)
      return 1;
  return 0;
}
)");
  }
}

TEST(CImageObjects, AnAtomicOnBytesTakesItsTypedPointer) {
  // `q` is read at 8 and at 4 bytes, so it is declared as bytes; the
  // compare-exchange on it takes a uint64_t pointer, not a byte's.
  std::vector<uint8_t> Data(0x10, 0);
  Data[0] = 5;
  BinaryImage Img = dataImage(std::vector<uint8_t>(0x10), std::move(Data));
  Img.Symbols = {dataSymbol("q", DataVA, 8)};
  const TypeRef U64 = NdType::makeInt(8, false);
  auto Cas = HighExpr::makeBinop(
      NdOp::ATOMIC_CMPXCHG,
      HighExpr::makeConst(DataVA, 8, ConstantAddressProvenance::Address),
      dataParam(0));
  Cas->Operands.push_back(dataParam(1));
  Cas->Type = U64;
  Cas->MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
  HighFunc Swap = function("swap", U64, TextVA);
  Swap.Params = {{"arg0", U64}, {"arg1", U64}};
  Swap.Body = {returnStatement(Cas)};
  HighFunc Low = function("low", NdType::makeInt(4, false), TextVA + 0x10);
  Low.Body = {returnStatement(load(DataVA, NdType::makeInt(4, false)))};
  const std::string Source = emitWithImage({Swap, Low}, Img);
  source_call_execution_test::compileAndRun(Source + R"(
int main(void) { return swap(5, 7) != 5 || low() != 7; }
)");
}

TEST(CImageObjects, AStringAddressStoredAsAnIntegerConverts) {
  // The code keeps a string's address in an integer object: the literal is
  // an array, and the object takes its address.
  std::vector<uint8_t> Rodata = {'h', 'i', 0, 0};
  BinaryImage Img = dataImage(std::move(Rodata), std::vector<uint8_t>(0x10));
  Img.Symbols = {dataSymbol("msg", RodataVA, 3), dataSymbol("kept", DataVA, 8)};
  const TypeRef U64 = NdType::makeInt(8, false);
  HighStmt Keep;
  Keep.Kind = StmtKind::Store;
  Keep.StoreAddr =
      HighExpr::makeConst(DataVA, 8, ConstantAddressProvenance::Address);
  Keep.StoreVal =
      HighExpr::makeConst(RodataVA, 8, ConstantAddressProvenance::DataAddress);
  Keep.StoreVal->Type = U64;
  HighFunc Remember = function("remember", U64, TextVA);
  Remember.Body = {Keep, returnStatement(load(DataVA, U64))};
  const std::string Source = emitWithImage({Remember}, Img);
  source_call_execution_test::compileAndRun(Source + R"(
int main(void) {
  const char *text = (const char *)(uintptr_t)remember();
  return text[0] != 'h' || text[1] != 'i' || text[2] != 0;
}
)");
}

TEST(CImageObjects, AnAddressPairKeepsItsObjects) {
  // `{a, b}` stored as one 64-bit value on i386: each half is an address,
  // not the number it has in the image.
  BinaryImage Img = dataImage(std::vector<uint8_t>(0x20), {});
  Img.Arch = Arch::X86;
  Img.Bits = Bitness::Bits32;
  Img.Symbols = {dataSymbol("a", RodataVA, 8),
                 dataSymbol("b", RodataVA + 8, 8)};
  auto Pair = HighExpr::makeBinop(
      NdOp::CONCAT,
      HighExpr::makeConst(RodataVA + 8, 4,
                          ConstantAddressProvenance::DataAddress),
      HighExpr::makeConst(RodataVA, 4, ConstantAddressProvenance::DataAddress));
  Pair->Type = NdType::makeInt(8, false);
  Pair->Operands[0]->Type = Pair->Operands[1]->Type = NdType::makeInt(4, false);
  HighFunc Both = function("both", NdType::makeInt(8, false), TextVA);
  Both.Body = {returnStatement(Pair)};
  const std::string Source = emitWithImage({Both}, Img);
  const size_t Body = Source.find("both(");
  ASSERT_NE(Body, NotFound) << Source;
  EXPECT_EQ(Source.find(std::to_string(RodataVA + 8) + " << 32", Body),
            NotFound)
      << Source;
  EXPECT_NE(Source.find("&b", Body), NotFound) << Source;
}

TEST(CImageObjects, AnObjectWrittenAtAVariableOffsetIsDeclaredWhole) {
  // `count` is read directly and written as `*(base + &count)`, base a
  // reloaded GOT base that is zero: both reach the one object, which a
  // number in the write would miss.
  BinaryImage Img = dataImage({}, std::vector<uint8_t>(0x10));
  Img.LoadsAtLinkAddress = true;
  Img.Segments.erase(Img.Segments.begin() + 1);
  Img.Symbols = {dataSymbol("count", DataVA, 4)};
  const TypeRef U64 = NdType::makeInt(8, false);
  const TypeRef I32 = NdType::makeInt(4, true);
  auto Address = HighExpr::makeBinop(
      NdOp::INT_ADD, dataParam(0),
      HighExpr::makeConst(DataVA, 8, ConstantAddressProvenance::Unknown));
  Address->Type = U64;
  HighStmt Write;
  Write.Kind = StmtKind::Store;
  Write.StoreAddr = Address;
  Write.StoreVal = HighExpr::makeBinop(NdOp::SUBBYTES, dataParam(1),
                                       HighExpr::makeConst(0, 4));
  Write.StoreVal->Type = I32;
  HighFunc Put = function("put", NdType::makeVoid(), TextVA);
  Put.Params = {{"arg0", U64}, {"arg1", U64}};
  Put.Body = {Write};
  HighFunc Get = function("get", I32, TextVA + 0x10);
  Get.Body = {returnStatement(load(DataVA, I32))};
  const std::string Source = emitWithImage({Put, Get}, Img);
  source_call_execution_test::compileAndRun(Source + R"(
int main(void) {
  put(0, 99);
  return get() != 99;
}
)");
}

TEST(CImageObjects, LiteralsSpellExactlyTheirBytes) {
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  std::vector<uint8_t> Rodata(0x40, 0);
  // windows-1252 "café crème", and GBK "中文字符" before digits, which a
  // hexadecimal escape would take.
  put(Rodata, 0x00, {'c', 'a', 'f', 0xE9, ' ', 'c', 'r', 0xE8, 'm', 'e', 0});
  put(Rodata, 0x20,
      {0xD6, 0xD0, 0xCE, 0xC4, 0xD7, 0xD6, 0xB7, 0xFB, '2', '0', '2', '4', 0});
  // A trigraph, a quote and a tab.
  putText(Rodata, 0x10, "?\?=\"\tx");
  Img.Segments.push_back(
      segment(".rodata", RodataVA, std::move(Rodata), SegmentFlags::Readable));
  const auto Latin = imageCString(&Img, RodataVA);
  ASSERT_TRUE(Latin);
  EXPECT_EQ(Latin->Literal, "\"caf\\xE9 cr\\xE8me\"");
  EXPECT_EQ(Latin->Bytes, 11u);
  EXPECT_NE(Latin->Note.find("café crème"), NotFound) << Latin->Note;
  const auto Digits = imageCString(&Img, RodataVA + 0x20);
  ASSERT_TRUE(Digits);
  EXPECT_EQ(Digits->Literal,
            "\"\\xD6\\xD0\\xCE\\xC4\\xD7\\xD6\\xB7\\xFB\" \"2024\"");
  const auto Marks = imageCString(&Img, RodataVA + 0x10);
  ASSERT_TRUE(Marks);
  EXPECT_EQ(Marks->Literal, "\"?\\?=\\\"\\tx\"");
  // Nothing starts in the middle of nowhere.
  EXPECT_FALSE(imageCString(&Img, RodataVA + 0x3F));
}

TEST(CImageObjects, ObjectsWhoseIdentifiersAreNotTheirSymbolsNameThem) {
  // `__dso_handle` loses the underscores C reserves; `completed.0` is read
  // at two widths, so C declares its bytes under its name; the slot names a
  // target C does not declare by the target's symbol.
  constexpr va_t Handle = DataVA, Completed = DataVA + 0x10,
                 Slot = DataVA + 0x20, Target = DataVA + 0x30;
  std::vector<uint8_t> Data(0x40, 0);
  putPointer(Data, Slot - DataVA, Target);
  BinaryImage Img = dataImage(std::vector<uint8_t>(0x10), std::move(Data));
  Img.DataPtrRelocSlots.insert(Slot);
  Img.Symbols = {dataSymbol("__dso_handle", Handle, 8),
                 dataSymbol("completed.0", Completed, 8),
                 dataSymbol("_IO_stdin_used", Target, 0)};
  const TypeRef U64 = NdType::makeInt(8, false),
                U32 = NdType::makeInt(4, false);
  HighFunc Wide = function("wide", U64, TextVA);
  Wide.Body = {returnStatement(
      HighExpr::makeBinop(NdOp::INT_ADD,
                          HighExpr::makeBinop(NdOp::INT_ADD, load(Handle, U64),
                                              load(Completed, U64)),
                          load(Slot, U64)))};
  HighFunc Narrow = function("narrow", U32, TextVA + 0x10);
  Narrow.Body = {returnStatement(load(Completed, U32))};
  const std::string Source = emitWithImage({Wide, Narrow}, Img);
  EXPECT_NE(Source.find("/* neverd.image: 0x4000 __dso_handle */\n"), NotFound)
      << Source;
  EXPECT_NE(Source.find(" dso_handle"), NotFound) << Source;
  EXPECT_NE(Source.find("/* neverd.image: 0x4010 .. 0x4018 completed.0 */\n"
                        "unsigned char completed_0["),
            NotFound)
      << Source;
  EXPECT_NE(Source.find("/* &_IO_stdin_used */"), NotFound) << Source;
}

} // namespace
