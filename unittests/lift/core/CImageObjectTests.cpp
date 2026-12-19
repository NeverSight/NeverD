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
#include "neverd/debug/DebugContext.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/support/Parallel.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/BinaryFormat/MachO.h"
#include "llvm/Support/raw_ostream.h"

#include <optional>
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

TEST(CImageObjects, ELFHeaderStubCallsItsOwnImportedRoutine) {
  auto Image = objectImage();
  Image.Imports.push_back({"libc.so.6", "abs", 0, CallSlot});
  ASSERT_TRUE(Image.recordImportStub(TextVA, 0));
  auto Stub = function("abs", NdType::makeInt(4, true), TextVA);
  auto Call = HighExpr::makeCall("abs", CallSlot, {HighExpr::makeConst(7, 4)});
  Call->Type = Stub.ReturnType;
  Stub.Body = {returnStatement(Call)};
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  Options.Image = &Image;
  const auto Emit = [&] {
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    EXPECT_TRUE(HighCEmitter().emit({Stub}, OS, Options));
    return Source;
  };
  const auto Source = Emit();
  EXPECT_NE(Source.find("abs_1000("), NotFound) << Source;
  EXPECT_NE(Source.find("abs("), NotFound) << Source;
  EXPECT_EQ(Source.find("abs_1000_4020"), NotFound) << Source;
  source_call_execution_test::compileAndRun(
      Source + "\nint main(void) { return abs_1000() != 7; }\n");

  // An unrelated target with the same spelling cannot use the stub proof.
  Call->CallAddr = CallSlot + 8;
  EXPECT_EQ(Emit().find("abs("), NotFound);
  Call->CallAddr = CallSlot;
  Image.ConflictingImportStorageSlots.insert(CallSlot);
  EXPECT_EQ(Emit().find("abs("), NotFound);
  Image.ConflictingImportStorageSlots.clear();
  Image.ImportStorageSlots[CallSlot] = {"abs", 4};
  EXPECT_EQ(Emit().find("abs("), NotFound);
  Image.ImportStorageSlots.clear();
  Call->Operands.clear();
  EXPECT_EQ(Emit().find("abs("), NotFound);
}

TEST(CImageObjects, ELFStubUsesTheImportedHeadersFixedSignature) {
  class Headers final : public NullDebugContext {
  public:
    std::optional<FunctionSym>
    resolvePrototype(llvm::StringRef Name) const override {
      if (Name != "library_word")
        return std::nullopt;
      FunctionSym F;
      F.Name = Name.str();
      F.CallConv = DebugCallConv::Cdecl;
      F.PrototypeFromCLibrary = true;
      F.PrototypeFromHeader = true;
      F.ReturnType = NdType::makeInt(4, true);
      F.Params = {{"value", F.ReturnType}};
      return F;
    }
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      if (Address != TextVA && Address != CallSlot)
        return std::nullopt;
      auto F = resolvePrototype("library_word");
      F->Addr = Address;
      return F;
    }
  } Debug;
  auto Image = objectImage();
  Image.Imports.push_back({"libtest.so", "library_word", 0, CallSlot});
  ASSERT_TRUE(Image.recordImportStub(TextVA, 0));
  auto Stub = function("library_word", NdType::makeInt(4, true), TextVA);
  auto Call =
      HighExpr::makeCall(Stub.Name, CallSlot, {HighExpr::makeConst(7, 4)});
  Call->Type = Stub.ReturnType;
  Stub.Body = {returnStatement(Call)};
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  Options.Image = &Image;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit({Stub}, OS, Options, &Debug));
  EXPECT_EQ(Source.find("library_word_1000_4020"), NotFound) << Source;
  EXPECT_NE(Source.find("library_word("), NotFound) << Source;
  source_call_execution_test::compileAndRun(Source + R"C(
int32_t library_word(int32_t value) { return value + 1; }
int main(void) { return library_word_1000(0) != 8; }
)C");
}

TEST(CImageObjects, LinkedMachOCallPreservesTheImportedSymbol) {
  auto Image = objectImage();
  Image.Format = BinaryFormat::MachO;
  Section Stubs;
  Stubs.Name = "__stubs";
  Stubs.VA = TextVA;
  Stubs.Size = Stubs.FileSz = 6;
  Stubs.Flags = Image.Segments.front().Flags;
  Stubs.Type = static_cast<uint32_t>(llvm::MachO::S_SYMBOL_STUBS) |
               llvm::MachO::S_ATTR_PURE_INSTRUCTIONS;
  Image.Sections.push_back(Stubs);
  Image.Imports.push_back(
      {"libexample.dylib", "__Z11linked_wordm", 0, CallSlot});
  ASSERT_TRUE(Image.recordImportStub(TextVA, 0));
  const auto Body = [&](const char *Name, va_t Entry, va_t Target) {
    auto Func = function(Name, NdType::makeInt(8, true), Entry);
    auto Call = HighExpr::makeCall("__Z11linked_wordm", Target,
                                   {HighExpr::makeConst(37, 8)});
    Call->Type = Func.ReturnType;
    Func.Body = {returnStatement(Call)};
    return Func;
  };
  auto Caller = Body("_use_word", TextVA + 8, TextVA);
  auto Stub = Body("__Z11linked_wordm", TextVA, CallSlot);
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  Options.Image = &Image;
  Options.WholeProgram = true;
  const auto Emit = [&](std::vector<HighFunc> Functions) {
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    EXPECT_TRUE(HighCEmitter().emit(Functions, OS, Options));
    return Source;
  };
  const auto Source = Emit({Caller, Stub});
  EXPECT_NE(Source.find("__asm__(\"__Z11linked_wordm\")"), NotFound) << Source;
  EXPECT_EQ(Source.find("linked_word_4020"), NotFound) << Source;
  const auto HasStub = [&](const std::string &Text) {
    return Text.find("neverd.entry: 0x1000") != NotFound;
  };
  EXPECT_FALSE(HasStub(Source)) << Source;
  EXPECT_TRUE(HasStub(Emit({Stub})));
  Image.Exports.push_back({Stub.Name, 0, Stub.Entry});
  EXPECT_TRUE(HasStub(Emit({Caller, Stub})));
  Image.Exports.clear();
  Image.ImportStubIndices.clear();
  EXPECT_TRUE(HasStub(Emit({Caller, Stub})));
}

TEST(CImageObjects, DarwinRelativeWaitUsesHeaderPointerParameters) {
  auto Image = objectImage();
  Image.Format = BinaryFormat::MachO;
  const char *Symbol = "_pthread_cond_timedwait_relative_np";
  Image.Imports.push_back({"libSystem.B.dylib", Symbol, 0, CallSlot});
  auto Caller = function("_wait_relative", NdType::makeInt(4, true), TextVA);
  auto Call =
      HighExpr::makeCall(Symbol, CallSlot,
                         {HighExpr::makeConst(1, 8), HighExpr::makeConst(2, 8),
                          HighExpr::makeConst(3, 8)});
  Call->Type = Caller.ReturnType;
  Caller.Body = {returnStatement(Call)};
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  Options.Image = &Image;
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  ASSERT_TRUE(HighCEmitter().emit({Caller}, OS, Options));
  EXPECT_NE(Source.find("#include <pthread.h>"), NotFound) << Source;
  const std::string Routine = "pthread_cond_timedwait_relative_np(";
  const auto First = Source.find(Routine);
  ASSERT_NE(First, NotFound) << Source;
  EXPECT_EQ(First, Source.rfind(Routine)) << Source;
  EXPECT_EQ(Source.find(Routine + "(void *"), First) << Source;
}

TEST(CImageObjects, MachOVariantUsesTheOriginalRoutinesHeader) {
  const auto Emit = [&](const char *Name) {
    auto Image = objectImage();
    Image.Format = BinaryFormat::MachO;
    Image.Imports.push_back({"libSystem.B.dylib", Name, 0, CallSlot});
    auto Caller = function("_read_status", NdType::makeInt(4, true), TextVA);
    auto Call = HighExpr::makeCall(
        Name, CallSlot, {HighExpr::makeConst(1, 4), HighExpr::makeConst(0, 8)});
    Call->Type = Caller.ReturnType;
    Caller.Body = {returnStatement(Call)};
    CEmitterOptions Options;
    Options.TheArch = Image.Arch;
    Options.Format = Image.Format;
    Options.Image = &Image;
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    EXPECT_TRUE(HighCEmitter().emit({Caller}, OS, Options));
    return Source;
  };
  // The header supplies the file-scope tag for the output buffer. Only
  // the exact variant links as _fstat$INODE64.
  const auto Variant = Emit("_fstat$INODE64");
  EXPECT_NE(Variant.find("#include <sys/stat.h>"), NotFound) << Variant;
  EXPECT_NE(Variant.find("__asm__(\"_fstat$INODE64\")"), NotFound) << Variant;
  EXPECT_EQ(Emit("_fstat_INODE64").find("<sys/stat.h>"), NotFound);
  EXPECT_EQ(Emit("_fstat$other").find("<sys/stat.h>"), NotFound);
}

TEST(CImageObjects, MachOSelectorsAndConstantStringsHaveRuntimeIdentity) {
  constexpr va_t Record = DataVA + 0x1000;
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::MachO;
  const auto Add = [&](const char *Name, Segment Seg, uint32_t Type) {
    Section S;
    S.Name = Name;
    S.SegmentName = Seg.Name;
    S.VA = Seg.VA;
    S.Flags = Seg.Flags;
    S.Type = Type;
    S.FileOff = Seg.FileOff = Seg.VA;
    S.Size = S.FileSz = Seg.FileSz = Seg.Size;
    Img.Sections.push_back(S);
    Img.Segments.push_back(std::move(Seg));
  };
  std::vector<uint8_t> Names(32), Slots(16), String(64);
  putText(Names, 0, "length");
  putText(Names, 16, "%ld");
  putPointer(Slots, 0, RodataVA);
  putPointer(Slots, 8, RodataVA);
  putPointer(String, 0, 0x8020000000000017ull);
  putPointer(String, 8, 0x7c8);
  putPointer(String, 16, RodataVA + 16);
  putPointer(String, 24, 3);
  // A UTF-16 payload with an interior zero in a non-chained image.
  // The object ABI proves its content pointer even without a rebase.
  constexpr va_t WideText = RodataVA + 0x100;
  putPointer(String, 40, 0x7d0);
  putPointer(String, 48, WideText);
  putPointer(String, 56, 3);
  Add("__ustring",
      segment("__TEXT", WideText, {0x41, 0, 0, 0, 0x34, 0x12, 0, 0},
              SegmentFlags::Readable),
      llvm::MachO::S_REGULAR);
  Add("__cstring",
      segment("__TEXT", RodataVA, std::move(Names), SegmentFlags::Readable),
      llvm::MachO::S_CSTRING_LITERALS);
  Add("__objc_selrefs",
      segment("__DATA", DataVA, std::move(Slots),
              SegmentFlags::Readable | SegmentFlags::Writable),
      llvm::MachO::S_REGULAR);
  Add("__cfstring",
      segment("__DATA_CONST", Record, std::move(String),
              SegmentFlags::Readable),
      llvm::MachO::S_REGULAR);
  for (va_t Addr : {DataVA, DataVA + 8, Record + 16}) {
    Img.DataPtrRelocSlots.insert(Addr);
    Img.DataPtrRelocTargetOwners[Addr] = RodataVA;
  }
  ASSERT_TRUE(Img.recordDyldBindSlot(
      Record, "___CFConstantStringClassReference", 0, "CoreFoundation", false));
  ASSERT_TRUE(Img.recordDyldBindSlot(Record + 32,
                                     "___CFConstantStringClassReference", 0,
                                     "CoreFoundation", false));
  Img.ObjCSourceReferences[DataVA] = {ObjCSourceReference::Kind::Selector,
                                      DataVA, 8, "length"};
  const auto U64 = NdType::makeInt(8, false);
  HighFunc Read = function("read_selector", U64, TextVA);
  Read.Body = {returnStatement(load(DataVA, U64))};
  HighFunc Raw = function("read_text", U64, TextVA + 4);
  Raw.Body = {returnStatement(load(DataVA + 8, U64))};
  HighFunc FormatString = function("format_string", U64, TextVA + 8);
  FormatString.Body = {returnStatement(
      HighExpr::makeConst(Record, 8, ConstantAddressProvenance::DataAddress))};
  HighFunc Unicode = function("wide_string", U64, TextVA + 12);
  Unicode.Body = {returnStatement(HighExpr::makeConst(
      Record + 32, 8, ConstantAddressProvenance::DataAddress))};
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  Options.EmitIncludes = false;
  auto Emit = [&] {
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    EXPECT_TRUE(
        HighCEmitter().emit({Read, Raw, FormatString, Unicode}, OS, Options));
    OS.flush();
    return Source;
  };
  const std::string Source = Emit();
  EXPECT_NE(Source.find("sel_registerName(\"length\")"), NotFound) << Source;
  EXPECT_NE(Source.find("___CFConstantStringClassReference"), NotFound);
  EXPECT_EQ(Source.find("8020000000000017"), NotFound);
  EXPECT_NE(Source.find("\"%ld\""), NotFound);
  Img.ObjCSourceReferences[DataVA].Name = "hash";
  EXPECT_EQ(Emit().find("sel_registerName"), NotFound);
  source_call_execution_test::compileAndRun(R"(
#include <stdint.h>
#include <string.h>
typedef void *SEL;
static int token;
static SEL sel_registerName(const char *s) {
  return strcmp(s, "length") ? 0 : &token;
}
unsigned char isa[1] __asm__("___CFConstantStringClassReference");
)" + Source + R"(
int main(void) {
  if (read_selector() != (uintptr_t)&token) return 1;
  if (strcmp((const char *)read_text(), "length")) return 2;
  const uintptr_t *s = (const uintptr_t *)format_string();
  if (s[0] != (uintptr_t)isa || s[1] != 0x7c8 || s[3] != 3) return 3;
  if (strcmp((const char *)s[2], "%ld")) return 4;
  const uintptr_t *u = (const uintptr_t *)wide_string();
  if (u[0] != (uintptr_t)isa || u[1] != 0x7d0 || u[3] != 3) return 5;
  if (u[2] == 0x2100) return 6;
  const uint16_t units[] = {0x41, 0, 0x1234, 0};
  return memcmp((const void *)u[2], units, sizeof units) != 0;
}
)");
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

TEST(CImageObjects, ELFSectionBoundsRequireAnUnambiguousLinkedSet) {
  auto Img = objectImage();
  constexpr va_t End = RodataVA + 24;
  Section Data;
  Data.Name = "measures";
  Data.Flags = SegmentFlags::Readable;
  Data.VA = RodataVA;
  Data.Size = Data.FileSz = End - RodataVA;
  Img.Sections = {Data};
  Img.Symbols = {dataSymbol("__start_measures", RodataVA, 0),
                 dataSymbol("__stop_measures", End, 0)};
  const auto Bounds = [&] {
    return collectImageDataObjects(Img).LinkerSectionEnds;
  };
  ASSERT_EQ(Bounds().size(), 1u);
  EXPECT_EQ(Bounds().at(End), RodataVA);

  Img.IsRelocatable = true;
  EXPECT_TRUE(Bounds().empty());
  Img.IsRelocatable = false;
  Img.Format = BinaryFormat::MachO;
  EXPECT_TRUE(Bounds().empty());
  Img.Format = BinaryFormat::ELF;
  Img.Sections.front().Flags = Data.Flags | SegmentFlags::Executable;
  EXPECT_TRUE(Bounds().empty());
  Img.Sections.front() = Data;
  Img.Sections.front().Name = "other";
  EXPECT_TRUE(Bounds().empty());
  Img.Sections.front() = Data;
  Img.Symbols.back().Addr = End - 1;
  EXPECT_TRUE(Bounds().empty());
  Img.Symbols.back().Addr = End;
  Img.Symbols.push_back(dataSymbol("__stop_measures", End + 1, 0));
  EXPECT_TRUE(Bounds().empty());
  Img.Symbols.back() = dataSymbol("another_object", End, 8);
  EXPECT_TRUE(Bounds().empty());
  Img.Symbols.back() = Symbol::makeFunc(End);
  EXPECT_TRUE(Bounds().empty());
  Img.Symbols.pop_back();
  Section Next = Data;
  Next.Name = ".bss";
  Next.VA = End;
  Img.Sections.push_back(Next);
  EXPECT_TRUE(Bounds().empty());
  Img.Sections.pop_back();
  Img.Symbols.erase(Img.Symbols.begin());
  EXPECT_TRUE(Bounds().empty());
}

TEST(CImageObjects, ELFSectionBoundsKeepOneArrayAndItsEnd) {
  // Three separately sized symbols form a linker set. The last address
  // has no mapped byte. It appears directly and through a relocated slot.
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::ELF;
  constexpr va_t End = RodataVA + 24;
  std::vector<uint8_t> Words(24), Slot(8);
  putPointer(Words, 0, 5);
  putPointer(Words, 8, 11);
  putPointer(Words, 16, 19);
  putPointer(Slot, 0, End);
  Img.Segments.push_back(
      segment("measures", RodataVA, std::move(Words), SegmentFlags::Readable));
  Img.Segments.push_back(
      segment(".data", DataVA, std::move(Slot),
              SegmentFlags::Readable | SegmentFlags::Writable));
  for (const Segment &Seg : Img.Segments) {
    Section &Sec = Img.Sections.emplace_back();
    Sec.Name = Seg.Name;
    Sec.Flags = Seg.Flags;
    Sec.VA = Seg.VA;
    Sec.Size = Sec.FileSz = Seg.Size;
  }
  Img.Symbols = {dataSymbol("first", RodataVA, 8),
                 dataSymbol("second", RodataVA + 8, 8),
                 dataSymbol("last", RodataVA + 16, 8),
                 dataSymbol("__start_measures", RodataVA, 0),
                 dataSymbol("__stop_measures", End, 0)};
  Img.DataPtrRelocSlots.insert(DataVA);
  Img.DataPtrRelocTargetOwners[DataVA] = RodataVA;
  const auto U64 = NdType::makeInt(8, false);
  const auto Address = [&](const char *Name, va_t Entry, va_t Value) {
    HighFunc F = function(Name, U64, Entry);
    F.Body = {returnStatement(
        HighExpr::makeConst(Value, 8, ConstantAddressProvenance::DataAddress))};
    return F;
  };
  HighFunc Start = Address("begin_set", TextVA, RodataVA);
  HighFunc Stop = Address("end_set", TextVA + 4, End);
  HighFunc Interior = Address("second_item", TextVA + 8, RodataVA + 8);
  HighFunc Read = function("read_end", U64, TextVA + 12);
  Read.Body = {returnStatement(load(DataVA, U64))};
  HighFunc Number = function("number", U64, TextVA + 16);
  Number.Body = {returnStatement(HighExpr::makeConst(End, 8))};
  const auto Source = emitWithImage({Stop, Interior, Read, Start, Number}, Img);
  source_call_execution_test::compileAndRun(Source + R"(
int main(void) {
  if (number() != 0x2018 || end_set() - begin_set() != 24 ||
      second_item() != begin_set() + 8 || read_end() != end_set())
    return 1;
  uint64_t sum = 0;
  for (uintptr_t p = begin_set(); p < end_set(); p += 8)
    sum += *(uint64_t *)p;
  return sum != 35;
}
)");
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
