//===- CSourcePresentationTests.cpp - Source text and variable metadata ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Source presentation retains storage widths and decodes image text.
//===----------------------------------------------------------------------===//

#include "../../../lib/backend/c/OriginalImageSlotNotes.h"
#include "SourceCallExecution.h"
#include "gtest/gtest.h"

#include "neverd/backend/LLVMOriginalImageStorage.h"
#include "neverd/backend/Limits.h"
#include "neverd/backend/RewriteSourceIdentity.h"
#include "neverd/backend/c/CSourceMap.h"
#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/backend/c/LLVMC/LLVMCEmitter.h"
#include "neverd/backend/c/dialect/SourceDialect.h"
#include "neverd/backend/c/render/CTypeFormat.h"
#include "neverd/backend/llvm/LLVMSourceMap.h"
#include "neverd/backend/llvm/SourceFrameBytes.h"
#include "neverd/backend/llvm/SourceImageBytes.h"
#include "neverd/debug/DebugContext.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/RelocationProvenance.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

using namespace neverd;

TEST(CSourcePresentation, CatalogCNamesDoNotChangeSourceTypes) {
  const std::string Original = "sample::Box<sample::Pair<int, long>, 3>";
  auto Record = NdType::makeNamedRecord(Original, 16);
  auto Pointer = NdType::makePtr(Record);
  Pointer->Size = 4;
  const auto Spell = [&](llvm::StringRef Name) -> std::string {
    return Name == Original ? "sample_Box_Pair_3" : std::string();
  };
  {
    CRecordNameSpelling Scope(Spell);
    EXPECT_EQ(typeToC(Pointer), "sample_Box_Pair_3*");
    EXPECT_EQ(declarationToC(Pointer, "", true), Original + "*");
    EXPECT_EQ(Pointer->Size, 4u);
    EXPECT_EQ(Record->SourceName, Original);
    const auto Nested = [](llvm::StringRef) { return std::string("nested"); };
    {
      CRecordNameSpelling Inner(Nested);
      EXPECT_EQ(typeToC(Pointer), "nested*");
    }
    EXPECT_EQ(typeToC(Pointer), "sample_Box_Pair_3*");
  }
  EXPECT_TRUE(mappedCRecordName(Original).empty());
}

TEST(CSourcePresentation, ThunkCalleeRetainsItsQualifiedSymbolIdentity) {
  class MethodDebug final : public NullDebugContext {
  public:
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      if (Address != 0x2000)
        return std::nullopt;
      FunctionSym Function;
      Function.Addr = Address;
      Function.Name = "draw";
      Function.ReturnType = NdType::makeVoid();
      Function.Params = {{"self", NdType::makeInt(8)}};
      return Function;
    }
  } Debug;
  const std::string Target = "_ZN6Widget4drawEv";
  const std::string Thunk = "_ZThn24_N6Widget4drawEv";
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::ELF;
  Image.Bits = Bitness::Bits64;
  Symbol Method = Symbol::makeFunc(0x2000);
  Method.Name = Target;
  Image.Symbols.push_back(Method);
  for (const std::string Name : {std::string("sub_2000"), std::string("draw"),
                                 Target, std::string("user_draw")}) {
    SCOPED_TRACE(Name);
    HighFunc Function;
    Function.Name = Thunk;
    Function.Entry = 0x1000;
    Function.ReturnType = NdType::makeVoid();
    Function.Params.push_back({"self", NdType::makeInt(8)});
    MedVar Self;
    Self.Kind = MedVar::Param;
    Self.Id = 0;
    Self.Size = 8;
    Self.TheArch = Arch::AArch64;
    HighStmt Call;
    Call.Kind = StmtKind::Call;
    Call.CallExpr = HighExpr::makeCall(
        Name, 0x2000,
        {HighExpr::makeBinop(NdOp::INT_SUB,
                             HighExpr::makeVar(Self, NdType::makeInt(8)),
                             HighExpr::makeConst(24, 8))});
    Function.Body.push_back(Call);
    CSourceMap SourceMap;
    CEmitterOptions Options;
    Options.TheArch = Image.Arch;
    Options.Format = Image.Format;
    Options.Image = &Image;
    Options.SourceMap = &SourceMap;
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    ASSERT_TRUE(HighCEmitter().emit({Function}, Out, Options, &Debug));
    const bool Renamed = Name == "user_draw";
    bool LinkedTarget = false, LinkedThunk = false;
    for (const CSourceName &Source : SourceMap.Names) {
      LinkedTarget |= Source.Symbol == (Renamed ? Name : Target) &&
                      Source.Address == 0x2000;
      LinkedThunk |= Source.Symbol == Thunk && Source.Address == 0x1000;
    }
    EXPECT_TRUE(LinkedTarget) << Text;
    EXPECT_TRUE(LinkedThunk) << Text;
    SourceDialectOptions Dialect;
    Dialect.Dialect = SourceDialect::Cpp;
    Dialect.Names = SourceMap.Names;
    const auto Cpp = spellInDialect(Text, Dialect);
    EXPECT_NE(Cpp.Text.find(Renamed ? "user_draw(" : "Widget::draw("),
              std::string::npos)
        << Cpp.Text;
    EXPECT_NE(Cpp.Text.find("0x18"), std::string::npos) << Cpp.Text;
  }
}

TEST(CSourcePresentation, CCallsKeepTheirNamesAcrossImplementationVeneers) {
  class RoutineDebug final : public NullDebugContext {
  public:
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      if (Address != 0x2000)
        return std::nullopt;
      FunctionSym Function;
      Function.Addr = Address;
      Function.Name = "consume";
      Function.ReturnType = NdType::makeVoid();
      Function.Params = {{"value", NdType::makeInt(8)}};
      return Function;
    }
  } Debug;
  BinaryImage Image;
  Image.Arch = Arch::AArch64;
  Image.Format = BinaryFormat::ELF;
  Symbol Veneer = Symbol::makeFunc(0x2000);
  Veneer.Name = "__AArch64ADRPThunk_consume";
  Image.Symbols.push_back(Veneer);
  for (const char *Name : {"sub_2000", "consume"}) {
    HighFunc Function;
    Function.Name = "caller";
    Function.Entry = 0x1000;
    Function.ReturnType = NdType::makeVoid();
    HighStmt Call;
    Call.Kind = StmtKind::Call;
    Call.CallExpr =
        HighExpr::makeCall(Name, 0x2000, {HighExpr::makeConst(7, 8)});
    Function.Body.push_back(Call);
    CEmitterOptions Options;
    Options.TheArch = Image.Arch;
    Options.Format = Image.Format;
    Options.Image = &Image;
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    ASSERT_TRUE(HighCEmitter().emit({Function}, Out, Options, &Debug));
    EXPECT_NE(Text.find("consume(7)"), std::string::npos) << Text;
    EXPECT_EQ(Text.find(Veneer.Name), std::string::npos) << Text;
  }
}

TEST(CSourcePresentation, LibraryHeadersKeepTheOriginalMessageLookups) {
  BinaryImage Image;
  Image.Arch = Arch::MIPS64EL;
  Image.Format = BinaryFormat::ELF;
  Image.Bits = Bitness::Bits64;
  HighFunc F;
  F.Entry = 0x1000;
  F.Name = "translate";
  F.ReturnType = NdType::makeVoid();
  HighStmt Call;
  Call.Kind = StmtKind::Call;
  Call.CallExpr =
      HighExpr::makeCall("gettext", 0x3000, {HighExpr::makeConst(0x2000, 8)});
  F.Body.push_back(std::move(Call));
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
    target datalayout = "e-p:64:64"
    declare ptr @gettext(ptr)
    define void @translate() {
      call ptr @gettext(ptr inttoptr (i64 8192 to ptr))
      ret void
    }
  )",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module);
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    CEmitterOptions Options;
    Options.TheArch = Image.Arch;
    Options.Format = Image.Format;
    Options.Image = &Image;
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    ASSERT_TRUE(
        LLVM ? LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image)
             : HighCEmitter().emit({F}, Out, Options));
    const auto Include = Text.find("#include <libintl.h>");
    const auto Use = Text.find("gettext(");
    ASSERT_NE(Include, std::string::npos) << Text;
    ASSERT_NE(Use, std::string::npos) << Text;
    // With optimization the header redirects these four calls to
    // dcgettext or dcngettext, changing the symbol and argument list.
    for (const char *Name : {"gettext", "dgettext", "ngettext", "dngettext"}) {
      const auto Undef = Text.find(std::string("#undef ") + Name + "\n");
      EXPECT_GT(Undef, Include) << Text;
      EXPECT_LT(Undef, Use) << Text;
    }
  }
}

TEST(CSourcePresentation, AnImportSlotsPrototypeDeclaresItsRecords) {
  // A unit that reads an import's slot declares the slot a pointer to the
  // routine its prototype gives.  Go's Windows syscalls read
  // `__imp_GetThreadContext`, whose prototype names `_CONTEXT`: the unit
  // spelled the record with no declaration, an unknown type to C.
  constexpr va_t Slot = 0x3000;
  constexpr va_t CounterSlot = Slot + 16;
  class SlotDebug final : public NullDebugContext {
  public:
    std::optional<FunctionSym> resolveFunction(va_t Address) const override {
      if (Address == CounterSlot) {
        auto Counter = NdType::makeNamedRecord("_LARGE_INTEGER", 8);
        Counter->IsUnion = true;
        FunctionSym Function;
        Function.Addr = Address;
        Function.Name = "QueryPerformanceCounter";
        Function.ReturnType = NdType::makeInt(4, true);
        Function.Params = {{"counter", NdType::makePtr(Counter)}};
        return Function;
      }
      if (Address != Slot)
        return std::nullopt;
      auto Context = std::make_shared<NdType>();
      Context->Kind = NdTypeKind::Struct;
      Context->SourceName = "_CONTEXT";
      FunctionSym Function;
      Function.Addr = Address;
      Function.Name = "GetThreadContext";
      Function.ReturnType = NdType::makeInt(4, true);
      Function.Params = {{"hThread", NdType::makePtr()},
                         {"lpContext", NdType::makePtr(Context)}};
      return Function;
    }
  } Debug;
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits64;
  Import GetThreadContext;
  GetThreadContext.Module = "KERNEL32.dll";
  GetThreadContext.Name = "GetThreadContext";
  GetThreadContext.IATAddr = Slot;
  Image.Imports.push_back(GetThreadContext);
  // keep(void **out): *out = __imp_GetThreadContext.
  MedVar Out;
  Out.Kind = MedVar::Param;
  Out.Id = 0;
  Out.Size = 8;
  Out.TheArch = Arch::X64;
  HighFunc Function;
  Function.Name = "keep";
  Function.Entry = 0x1000;
  Function.ReturnType = NdType::makeVoid();
  Function.Params = {{"arg0", NdType::makeInt(8, false)}};
  HighStmt Store;
  Store.Kind = StmtKind::Store;
  Store.StoreAddr = HighExpr::makeVar(Out, NdType::makeInt(8, false));
  Store.StoreVal = HighExpr::makeLoad(HighExpr::makeConst(Slot, 8),
                                      NdType::makeInt(8, false));
  Function.Body.push_back(Store);
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  Options.Image = &Image;
  std::string Text;
  llvm::raw_string_ostream Out2(Text);
  ASSERT_TRUE(HighCEmitter().emit({Function}, Out2, Options, &Debug));
  const size_t Slots = Text.find("__imp_GetThreadContext");
  ASSERT_NE(Slots, std::string::npos) << Text;
  const size_t Record = Text.find("typedef struct _CONTEXT _CONTEXT;");
  EXPECT_LT(Record, Slots) << Text;
  source_call_execution_test::checkSyntax(Text);

  // Another object can require a backing for the entire section. The IAT
  // word is a loader binding even then. Its on-disk value is only an RVA.
  Segment Data;
  Data.VA = Slot;
  Data.Data = {0x50, 0x31, 0, 0, 0, 0, 0, 0, 'a', 'b', 0, 0, 5, 0, 0, 0};
  Data.Size = Data.FileSz = Data.Data.size();
  Data.Flags = SegmentFlags::Readable;
  Section Storage;
  Storage.VA = Data.VA;
  Storage.Flags = Data.Flags;
  Storage.Size = Storage.FileSz = Data.Size;
  Image.Sections.push_back(Storage);
  Image.Segments.push_back(std::move(Data));
  Options.WholeProgram = true;
  HighStmt Escape;
  Escape.Kind = StmtKind::Call;
  Escape.CallExpr = HighExpr::makeCall(
      "consume_records", 0x1500,
      {HighExpr::makeConst(Slot + 8, 8, ConstantAddressProvenance::DataAddress,
                           Slot + 8)});
  Function.Body.push_back(Escape);
  std::string Backed;
  llvm::raw_string_ostream WithBacking(Backed);
  ASSERT_TRUE(HighCEmitter().emit({Function}, WithBacking, Options, &Debug));
  EXPECT_NE(Backed.find("g_3000_bytes"), std::string::npos) << Backed;
  EXPECT_NE(Backed.find("(uint64_t)__imp_GetThreadContext"), std::string::npos)
      << Backed;
  source_call_execution_test::checkSyntax(Backed);

  // MSVC ARM64 can use LDAR to fetch the function pointer, even in startup
  // code. The acquire must read the linker-provided slot itself.
  Image.Arch = Options.TheArch = Arch::AArch64;
  Function.Body.front().StoreAddr->Var.TheArch = Image.Arch;
  auto &Read = Function.Body.front().StoreVal;
  Read->MemoryOrdering = NdMemoryOrdering::Acquire;
  for (bool Backing : {false, true}) {
    Options.WholeProgram = Backing;
    std::string Ordered;
    llvm::raw_string_ostream Output(Ordered);
    ASSERT_TRUE(HighCEmitter().emit({Function}, Output, Options, &Debug));
    EXPECT_NE(Ordered.find("__imp_GetThreadContext"), std::string::npos)
        << Ordered;
    EXPECT_NE(
        Ordered.find("load_acquire_u64((uintptr_t)(&__imp_GetThreadContext))"),
        std::string::npos)
        << Ordered;
    source_call_execution_test::checkSyntax(Ordered);
  }

  Read->Type = NdType::makeInt(4, false);
  std::string Partial;
  llvm::raw_string_ostream Output(Partial);
  ASSERT_TRUE(HighCEmitter().emit({Function}, Output, Options, &Debug));
  EXPECT_EQ(Partial.find("__imp_GetThreadContext"), std::string::npos)
      << Partial;

  // The only declaration of this opaque union comes from the IAT slot's
  // signature. Its forward declaration must agree with the prototype.
  Import Counter;
  Counter.Module = "KERNEL32.dll";
  Counter.Name = "QueryPerformanceCounter";
  Counter.IATAddr = CounterSlot;
  Image.Imports.push_back(Counter);
  Read = HighExpr::makeLoad(HighExpr::makeConst(CounterSlot, 8),
                            NdType::makeInt(8, false));
  Read->MemoryOrdering = NdMemoryOrdering::Acquire;
  std::string Union;
  llvm::raw_string_ostream WithUnion(Union);
  ASSERT_TRUE(HighCEmitter().emit({Function}, WithUnion, Options, &Debug));
  EXPECT_NE(Union.find("typedef union _LARGE_INTEGER _LARGE_INTEGER;"),
            std::string::npos)
      << Union;
  EXPECT_NE(Union.find("__imp_QueryPerformanceCounter"), std::string::npos)
      << Union;
  source_call_execution_test::checkSyntax(Union);
}

TEST(CSourcePresentation, ExternalCallAddressesSurviveCProjection) {
  for (const bool Ambiguous : {false, true}) {
    HighFunc Function;
    Function.Name = "caller";
    Function.Entry = 0x1000;
    Function.ReturnType = NdType::makeVoid();
    // No image symbol is needed: the call already owns its exact target.
    // Repeating a conflicting name must never restore an ambiguous address.
    for (va_t Address : {va_t(0x2000), Ambiguous ? va_t(0x3000) : va_t(0x2000),
                         va_t(0x2000)}) {
      HighStmt Call;
      Call.Kind = StmtKind::Call;
      Call.CallExpr = HighExpr::makeCall("Widget::flush", Address, {});
      Function.Body.push_back(Call);
    }
    CSourceMap Map;
    CEmitterOptions Options;
    Options.SourceMap = &Map;
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    ASSERT_TRUE(HighCEmitter().emit({Function}, Out, Options));
    bool Found = false;
    for (const auto &Name : Map.Names)
      if (Name.Symbol == "Widget::flush") {
        Found = true;
        EXPECT_EQ(Name.Address,
                  Ambiguous ? std::nullopt : std::optional<va_t>(0x2000));
      }
    EXPECT_TRUE(Found) << Text;
  }
}

TEST(CSourcePresentation, LLVMOffsetsUseSubtractionWithinTheSignedRange) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
    target datalayout = "e-p:64:64"
    declare void @use_offsets(i64, i64, i32)
    define i64 @parent_frame(i64 %frame, i32 %index) {
      %shared = add i64 %frame, -496
      %local = add i64 %frame, -400
      %earlier = add i32 %index, -24
      call void @use_offsets(i64 %shared, i64 %local, i32 %earlier)
      ret i64 %shared
    }
    define i32 @half_range(i32 %value) {
      %next = add i32 %value, -2147483648
      ret i32 %next
    }
    define i64 @wide_half_range(i64 %value) {
      %next = add i64 %value, -9223372036854775808
      ret i64 %next
    }
  )",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module);
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, Out, CEmitterOptions{}));
  const llvm::StringRef Code(Source);
  EXPECT_TRUE(Code.contains(" = frame - 0x1F0;")) << Source;
  EXPECT_TRUE(Code.contains("(frame - 400)")) << Source;
  EXPECT_TRUE(Code.contains("(index - 0x18)")) << Source;
  EXPECT_TRUE(Code.contains(" + (-2147483647 - 1)")) << Source;
  EXPECT_TRUE(Code.contains(" + (-9223372036854775807LL - 1)")) << Source;
}

TEST(CSourcePresentation, IndexedDataSizesPreserveEveryContainingSymbol) {
  BinaryImage Image;
  const auto Add = [&](va_t Start, uint64_t Size) {
    Symbol S;
    S.Addr = Start;
    S.Size = Size;
    S.IsFunc = false;
    Image.Symbols.push_back(S);
  };
  // Unsorted, with nested, adjacent, repeated and differently sized aliases.
  Add(31, 1);
  Add(24, 3);
  Add(8, 8);
  Add(24, 5);
  Add(20, 4);
  Add(12, 1);
  Add(20, 4);
  Add(21, 0);
  Add(InvalidVA - 3, 8);
  Image.Symbols.push_back(Symbol::makeFunc(19, 8));
  CDataSymbolSizes Sizes;
  const auto Check = [&](va_t Address) {
    SCOPED_TRACE(Address);
    EXPECT_EQ(Sizes.largestAt(Image, Address), Image.dataObjectSizeAt(Address));
    for (uint64_t Size = 1; Size <= 10; ++Size) {
      const bool Allowed = llvm::all_of(Image.Symbols, [&](const Symbol &S) {
        return S.IsFunc || Address < S.Addr || Address - S.Addr >= S.Size ||
               (Address == S.Addr && Size == S.Size);
      });
      EXPECT_EQ(Sizes.permitsLiteral(Image, Address, Size), Allowed);
    }
  };
  for (va_t Address = 0; Address <= 32; ++Address)
    Check(Address);
  for (va_t Delta = 0; Delta <= 8; ++Delta)
    Check(InvalidVA - Delta);
  BinaryImage Empty;
  EXPECT_TRUE(Sizes.permitsLiteral(Empty, 25, 3));
  EXPECT_EQ(Sizes.largestAt(Empty, 24), 0u);
  EXPECT_FALSE(Sizes.permitsLiteral(Image, 25, 3));
}

TEST(CSourcePresentation, MappedELFHeadersCannotSupplyText) {
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Arch::ARM;
  Image.Bits = Bitness::Bits32;
  auto &ELF = Image.ELFMetadata.emplace();
  ELF.HeaderSize = 52;
  ELF.ProgramHeaderFileOffset = 64;
  ELF.ProgramHeaderEntrySize = 32;
  ELF.ProgramHeaders.resize(2);
  Segment Data;
  Data.Flags = SegmentFlags::Readable;
  Data.VA = 0x2000;
  Data.FileOff = 16;
  Data.Size = Data.FileSz = 128;
  Data.Data.resize(Data.Size);
  auto Put = [&](unsigned FileOffset, const char *Text) {
    auto *Dest = Data.Data.data() + (FileOffset - Data.FileOff);
    while (*Text)
      *Dest++ = *Text++;
  };
  Put(32, "file");
  Put(52, "safe");
  Put(60, "ends");
  Put(68, "4");
  Put(96, "header");
  Put(128, "after");
  Image.Segments.push_back(std::move(Data));
  // A separate text mapping gives the image sections, yet none cover
  // the segment containing just the headers and a few unnamed bytes.
  Section Text;
  Text.VA = 0x10000;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.FileSz = Text.Size = 16;
  Image.Sections.push_back(Text);
  auto VA = [](unsigned Offset) { return 0x2000 + Offset - 16; };
  for (bool Sections : {true, false}) {
    SCOPED_TRACE(Sections);
    if (!Sections)
      Image.Sections.clear();
    for (unsigned Off : {32u, 68u, 96u}) {
      SCOPED_TRACE(Off);
      EXPECT_FALSE(Image.hasObjectDataProvenance(VA(Off)));
      EXPECT_FALSE(imageStringLiteral(&Image, VA(Off)));
      EXPECT_FALSE(imageStringComment(&Image, VA(Off)));
    }
    EXPECT_EQ(imageStringLiteral(&Image, VA(52)), "\"safe\"");
    EXPECT_EQ(imageStringLiteral(&Image, VA(128)), "\"after\"");
    // The terminator itself is a byte of the program header table.
    EXPECT_FALSE(imageStringLiteral(&Image, VA(60)));
    EXPECT_FALSE(imageStringComment(&Image, VA(60)));
  }
}

TEST(CSourcePresentation, IndexedLiteralsKeepTheWholeObjectAndTheTerminator) {
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Segment Data;
  Data.VA = 0x2000;
  Data.Flags = SegmentFlags::Readable;
  Data.Data = {'a', 'b', 'c', 0, 0, 0, 'd', 0, 'e', 0, 0, 0};
  Data.Size = Data.FileSz = Data.Data.size();
  Section DataSection;
  DataSection.VA = Data.VA;
  DataSection.Flags = Data.Flags;
  DataSection.Size = DataSection.FileSz = Data.Size;
  Image.Sections.push_back(DataSection);
  Image.Segments.push_back(std::move(Data));
  for (unsigned Extent : {0u, 4u, 4u, 6u}) {
    Symbol S;
    S.Addr = 0x2000;
    S.Size = Extent;
    S.IsFunc = false;
    Image.Symbols.push_back(S);
    CDataSymbolSizes Sizes;
    for (bool Empty : {false, true})
      for (bool Narrow : {false, true})
        for (va_t Address = 0x2000; Address < 0x200c; ++Address)
          EXPECT_EQ(imageStringLiteral(&Image, Address, Empty, Narrow),
                    imageStringLiteral(&Image, Address, Empty, Narrow, nullptr,
                                       &Sizes));
    EXPECT_EQ(
        bool(stringLiteralAt(&Image, nullptr, 0x2000, false, nullptr, &Sizes)),
        Extent != 6);
    EXPECT_FALSE(
        imageStringLiteral(&Image, 0x2004, false, false, nullptr, &Sizes));
    EXPECT_EQ(
        bool(imageStringLiteral(&Image, 0x2004, true, true, nullptr, &Sizes)),
        Extent != 6);
  }
}

TEST(CSourcePresentation, IndexedRelocationsPreserveStringStorageProofs) {
  for (BinaryFormat Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
    BinaryImage Image;
    Image.Format = Format;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Segment Data;
    Data.VA = 0x2000;
    Data.Flags = SegmentFlags::Readable;
    Data.Size = Data.FileSz = 0x100;
    Data.Data.resize(Data.Size, 0);
    const std::string Text = "indexed text";
    std::copy(Text.begin(), Text.end(), Data.Data.begin() + 0x20);
    Image.Segments.push_back(std::move(Data));
    Section DataSection;
    DataSection.VA = 0x2000;
    DataSection.Size = DataSection.FileSz = 0x100;
    DataSection.Flags = SegmentFlags::Readable;
    Image.Sections.push_back(DataSection);
    Image.BaseRelocations.push_back(BaseRelocation{0x2080, 3});
    RelocationEntry Reloc;
    Reloc.Address = 0x2070;
    Image.Relocations.push_back(Reloc);
    Reloc.Address = 0x2060;
    Image.Relocations.push_back(Reloc);
    Image.Relocations.push_back(Reloc);
    Image.CodePtrRelocSlots.insert(0x2090);
    Image.DataPtrRelocSlots.insert(0x2098);
    Image.RelDataPtrRelocSlots.insert(0x20a0);
    Image.RelCodeRelocSlots.insert(0x20a8);
    Image.ImportPtrSlots[0x20b0] = "imported";
    Image.ImportPtrSlots[0x20b9] = "unaligned";
    Image.DyldBindSlots[0x20c0] = ImportBindSlot{"bound"};
    for (bool Relocated : {false, true}) {
      if (Relocated) {
        // A slot beginning before the text still changes its first bytes.
        Reloc.Address = 0x201f;
        Image.Relocations.push_back(Reloc);
      }
      const RelocationProvenanceIndex Index(Image);
      for (va_t First = 0x1ff8; First < 0x2110; ++First)
        for (va_t Width : {va_t{0}, va_t{1}, va_t{7}, va_t{20}}) {
          bool Expected = false;
          for (va_t Byte = First; Byte < First + Width; ++Byte)
            Expected |= Image.hasRelocationProvenanceAt(Byte);
          EXPECT_EQ(
              hasRelocationProvenanceIn(Image, First, First + Width, &Index),
              Expected);
        }
      const auto Plain = imageStringLiteral(&Image, 0x2020);
      const auto Indexed =
          imageStringLiteral(&Image, 0x2020, false, false, &Index);
      EXPECT_EQ(Plain, Indexed);
      EXPECT_EQ(Indexed.has_value(), !Relocated);
      EXPECT_EQ(imageCString(&Image, 0x2020, &Index).has_value(), !Relocated);
    }
  }
}

namespace {

TEST(CSourcePresentation, KnownNarrowStringCallsDoNotRequireAWideLiteral) {
  for (Arch Architecture : {Arch::AArch64, Arch::X64}) {
    BinaryImage Image;
    Image.Arch = Architecture;
    Image.Format = BinaryFormat::ELF;
    Image.Bits = Bitness::Bits64;
    Image.LoadsAtLinkAddress = true;
    Segment Data;
    Data.VA = 0x2000;
    // A one-character C string followed immediately by another string.
    Data.Data = {'C', 0, 'n', 'e', 'x', 't', 0};
    Data.Size = Data.FileSz = Data.Data.size();
    Data.Flags = SegmentFlags::Readable;
    Image.Segments.push_back(std::move(Data));
    HighFunc Function;
    Function.Entry = 0x1000;
    Function.Name = "print_message";
    Function.ReturnType = NdType::makeVoid();
    HighStmt Call;
    Call.Kind = StmtKind::Call;
    Call.CallExpr =
        HighExpr::makeCall("puts", 0x3000, {HighExpr::makeConst(0x2000, 8)});
    Function.Body.push_back(std::move(Call));
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Diagnostic;
    auto Module = llvm::parseAssemblyString(R"(
      target datalayout = "e-p:64:64"
      declare i32 @puts(ptr)
      define void @print_message() {
        call i32 @puts(ptr inttoptr (i64 8192 to ptr))
        ret void
      }
    )",
                                            Diagnostic, Context);
    ASSERT_TRUE(Module);
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      CEmitterOptions Options;
      Options.TheArch = Architecture;
      Options.Format = Image.Format;
      Options.Image = &Image;
      std::string Text;
      llvm::raw_string_ostream Out(Text);
      ASSERT_TRUE(
          LLVM ? LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image)
               : HighCEmitter().emit({Function}, Out, Options));
      EXPECT_NE(Text.find("puts(\"C\")"), std::string::npos) << Text;
    }
    // Without a narrow consumer, a non-ASCII wide string must not become
    // its one-byte prefix. The typed call above supplies the missing width.
    EXPECT_FALSE(imageStringLiteral(&Image, 0x2000));
  }
}

// Only the two pointer slots reach the writable bytes. An identical word
// without a relocation remains an integer, even after the array is named.
TEST(CSourcePresentation, RelocatedSlotsShareAnUnnamedWritableArray) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits64;
  Segment Table;
  Table.VA = 0x2000;
  Table.Flags = SegmentFlags::Readable;
  Table.Data.resize(24);
  writePtr(Table.Data.data(), 0x3004, true);
  writePtr(Table.Data.data() + 8, 0x3005, true);
  writePtr(Table.Data.data() + 16, 0x3005, true);
  Table.Size = Table.FileSz = Table.Data.size();
  Image.Segments.push_back(Table);
  Image.DataPtrRelocSlots = {0x2000, 0x2008};
  Segment Bytes;
  Bytes.VA = 0x3000;
  Bytes.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Bytes.Data = {'o', 'n', 'e', 0, 't', 'w', 'o', 0};
  Bytes.Size = Bytes.FileSz = Bytes.Data.size();
  Image.Segments.push_back(Bytes);

  const auto Read = [](const char *Name, va_t Slot) {
    HighFunc F;
    F.Entry = Slot - 0x1000;
    F.Name = Name;
    F.ReturnType = NdType::makeInt(8, false);
    HighStmt Exit;
    Exit.Kind = StmtKind::Return;
    Exit.RetVal = HighExpr::makeLoad(
        HighExpr::makeConst(Slot, 8, ConstantAddressProvenance::DataAddress,
                            Slot),
        F.ReturnType);
    F.Body.push_back(Exit);
    return F;
  };
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  Options.Image = &Image;
  Options.WholeProgram = true;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(HighCEmitter().emit(
      {Read("first", 0x2000), Read("second", 0x2008), Read("number", 0x2010)},
      Out, Options));
  source_call_execution_test::compileAndRun(Source + R"(
int main(void) {
  if (number() != 0x3005 || first() == 0x3004 || second() != first() + 1)
    return 1;
  unsigned char *a = (unsigned char *)(uintptr_t)first();
  unsigned char *b = (unsigned char *)(uintptr_t)second();
  if (a[-4] != 'o' || a[0] != 't' || b[0] != 'w')
    return 2;
  *b = 'X';
  return a[1] != 'X';
}
)");
}

TEST(CSourcePresentation, OnlyTheEntireExtentCanBackAnUnnamedLiteral) {
  for (const std::vector<uint8_t> &Text : std::vector<std::vector<uint8_t>>{
           {'o', 'k', 0}, {'S', 0, 'A', 0, 0, 0}, {0, 0}}) {
    for (bool Sectioned : {false, true})
      for (unsigned Surround : {0u, 1u, 2u}) {
        BinaryImage Image;
        Image.Arch = Arch::X64;
        Image.Format = BinaryFormat::COFF;
        Image.Bits = Bitness::Bits64;
        Segment S;
        S.VA = 0x2000;
        S.Flags = SegmentFlags::Readable;
        if (Surround == 1)
          S.Data.push_back(5);
        const va_t Address = S.VA + S.Data.size();
        S.Data.insert(S.Data.end(), Text.begin(), Text.end());
        if (Surround == 2)
          S.Data.push_back(7);
        S.Size = S.FileSz = S.Data.size();
        if (Sectioned) {
          Section Sec;
          Sec.VA = S.VA;
          Sec.Flags = S.Flags;
          Sec.Size = Sec.FileSz = S.Size;
          Image.Sections.push_back(Sec);
        }
        Image.Segments.push_back(std::move(S));
        CDataSymbolSizes Sizes;
        ASSERT_TRUE(
            stringLiteralAt(&Image, nullptr, Address, true, nullptr, &Sizes));
        EXPECT_EQ(Sizes.identifiesLiteral(Image, nullptr, Address),
                  Surround == 0);
      }
  }
}

TEST(CSourcePresentation, LiteralNamesStillRequireTheImageBytes) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits64;
  Segment S;
  S.VA = 0x2000;
  S.Flags = SegmentFlags::Readable;
  S.Data = {'S', 0, 'A', 0, 0, 0, 'S', 0, 'B', 0, 0, 0};
  S.Size = S.FileSz = S.Data.size();
  Image.Segments.push_back(std::move(S));
  constexpr auto Name = "??_C@_15OHIPBLFN@?$AAS?$AAA@";
  for (va_t Address : {0x2006, 0x2000}) {
    Symbol Sym;
    Sym.Name = Name;
    Sym.Addr = Address;
    Sym.IsFunc = false;
    Image.Symbols.push_back(Sym);
  }
  Symbol Alias = Image.Symbols.back();
  Alias.Name = "??_C@_00CNPNBAHC@@";
  Image.Symbols.push_back(Alias);
  CDataSymbolSizes Sizes;
  EXPECT_EQ(Sizes.literalNameAt(Image, 0x2000), Name);
  EXPECT_TRUE(Sizes.literalNameAt(Image, 0x2002).empty());
  EXPECT_TRUE(Sizes.identifiesLiteral(Image, nullptr, 0x2000));
  EXPECT_FALSE(Sizes.identifiesLiteral(Image, nullptr, 0x2006));

  struct TableDebug : NullDebugContext {
    std::optional<DataObjectSym> resolveDataObject(va_t Addr) const override {
      return DataObjectSym{"records", Addr, 12, false};
    }
  } Debug;
  EXPECT_FALSE(Sizes.identifiesLiteral(Image, &Debug, 0x2000));
}

TEST(CSourcePresentation, AnEscapingTableAndTextCanShareOneAddressExpression) {
  for (BinaryFormat Format :
       {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
    SCOPED_TRACE(static_cast<int>(Format));
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Format = Format;
    Image.Bits = Bitness::Bits64;
    Segment Data;
    Data.VA = 0x2000;
    Data.Data = {'a', 'b', 0, 0, 5, 0, 0, 0, 'c', 'd', 0, 0, 7, 'e', 'f', 0};
    Data.Size = Data.FileSz = Data.Data.size();
    Data.Flags = SegmentFlags::Readable;
    Section Storage;
    Storage.VA = Data.VA;
    Storage.Flags = Data.Flags;
    Storage.Size = Storage.FileSz = Data.Size;
    Image.Sections.push_back(Storage);
    Image.Segments.push_back(std::move(Data));
    CEmitterOptions Options;
    Options.TheArch = Image.Arch;
    Options.Format = Format;
    Options.Image = &Image;
    Options.WholeProgram = true;

    for (unsigned Offset : {0u, 8u, 13u}) {
      SCOPED_TRACE(Offset);
      const auto Shared = HighExpr::makeConst(
          0x2000 + Offset, 8, ConstantAddressProvenance::DataAddress, 0x2000);
      const auto Call = [&](const char *Name, va_t Callee) {
        HighStmt S;
        S.Kind = StmtKind::Call;
        S.CallExpr = HighExpr::makeCall(Name, Callee, {Shared});
        return S;
      };
      const HighStmt Text = Call("puts", 0x3000);
      const HighStmt Escape = Call("consume_records", 0x4000);
      HighFunc Function;
      Function.Entry = 0x1000;
      Function.Name = "render_table";
      Function.ReturnType = NdType::makeVoid();
      for (unsigned Order : {0u, 1u, 2u}) {
        SCOPED_TRACE(Order);
        Function.Body = {Text};
        if (Order == 1)
          Function.Body.push_back(Escape);
        if (Order == 2)
          Function.Body.insert(Function.Body.begin(), Escape);
        std::string Source;
        llvm::raw_string_ostream Out(Source);
        ASSERT_TRUE(HighCEmitter().emit({Function}, Out, Options));
        if (!Order) {
          EXPECT_NE(Source.find(Offset == 13 ? "puts(\"ef\")"
                                : Offset     ? "puts(\"cd\")"
                                             : "puts(\"ab\")"),
                    std::string::npos)
              << Source;
          EXPECT_EQ(Source.find("_bytes["), std::string::npos) << Source;
          continue;
        }
        EXPECT_NE(Source.find("const unsigned char g_2000_bytes[16]"),
                  std::string::npos)
            << Source;
        EXPECT_NE(Source.find("_bytes[" + std::to_string(Offset) + "]"),
                  std::string::npos)
            << Source;
        EXPECT_EQ(Source.find("consume_records(\""), std::string::npos)
            << Source;
      }
    }
  }
}

TEST(CSourcePresentation, SelectedFunctionsShareAnImmutableTable) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::ELF;
  Image.Bits = Bitness::Bits64;
  Segment Data;
  Data.VA = 0x2000;
  Data.Data = {'a', 'b', 0, 5, 'c', 'd', 0, 7};
  Data.Size = Data.FileSz = Data.Data.size();
  Data.Flags = SegmentFlags::Readable;
  Section Storage;
  Storage.VA = Data.VA;
  Storage.Flags = Data.Flags;
  Storage.Size = Storage.FileSz = Data.Size;
  Image.Sections.push_back(Storage);
  Image.Segments.push_back(std::move(Data));
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  Options.Image = &Image;
  const auto Unit = [&](const char *Name, unsigned Offset) {
    HighFunc F;
    F.Name = Name;
    F.Entry = 0x1000 + Offset;
    F.ReturnType = NdType::makeInt(8, false);
    HighStmt &S = F.Body.emplace_back();
    S.Kind = StmtKind::Return;
    S.RetVal =
        HighExpr::makeConst(Storage.VA + Offset, 8,
                            ConstantAddressProvenance::DataAddress, Storage.VA);
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    EXPECT_TRUE(HighCEmitter().emit({F}, Out, Options));
    return Source;
  };
  const std::string First = Unit("table_begin", 0);
  const std::string Next = Unit("table_next", 4);
  for (const std::string *Source : {&First, &Next})
    EXPECT_NE(Source->find("const unsigned char g_2000_bytes[8] = "),
              std::string::npos)
        << *Source;
  EXPECT_NE(First.find("weak"), std::string::npos);
#if defined(__ELF__)
  // A private copy in each unit would link but change pointer identity.
  llvm::SmallString<128> Other;
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-table", "c", Other));
  llvm::FileRemover Remove(Other);
  {
    std::error_code EC;
    llvm::raw_fd_ostream File(Other, EC);
    ASSERT_FALSE(EC);
    File << Next;
  }
  source_call_execution_test::compileAndRun(First + R"C(
extern uint64_t table_next(void);
int main(void) {
  const unsigned char *p = (const unsigned char *)(uintptr_t)table_begin();
  return (uintptr_t)(p + 4) != table_next() || p[3] != 5 || p[7] != 7;
}
)C",
                                            {"-O2", Other.str()});
#endif
  Options.WholeProgram = true;
  EXPECT_EQ(Unit("table_begin", 0).find("weak"), std::string::npos);
  Options.WholeProgram = false;
  Image.IsRelocatable = true;
  EXPECT_EQ(Unit("table_begin", 0).find("weak"), std::string::npos);
  Image.IsRelocatable = false;
  Image.RelDataPtrRelocSlots.insert(Storage.VA + 4);
  EXPECT_EQ(Unit("table_begin", 0).find("weak"), std::string::npos);
  Image.RelDataPtrRelocSlots.clear();
  Symbol Named;
  Named.Name = "external_table";
  Named.Addr = Storage.VA;
  Named.IsFunc = false;
  Image.Symbols.push_back(Named);
  EXPECT_EQ(Unit("table_begin", 0).find("weak"), std::string::npos);
  Image.Symbols.clear();
  Image.Sections.front().Flags = Storage.Flags | SegmentFlags::Writable;
  Image.Segments.front().Flags = Image.Sections.front().Flags;
  EXPECT_EQ(Unit("table_begin", 0).find("weak"), std::string::npos);
}

TEST(CSourcePresentation, OnlyAStringParameterCanShortenAnUnnamedTable) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits64;
  Segment Data;
  Data.VA = 0x2000;
  Data.Data = {'a', 'b', 0, 0, 5, 0, 0, 0, 'c', 'd', 0, 0, 7, 0, 0, 0};
  Data.Size = Data.FileSz = Data.Data.size();
  Data.Flags = SegmentFlags::Readable;
  Section Storage;
  Storage.VA = Data.VA;
  Storage.Flags = Data.Flags;
  Storage.Size = Storage.FileSz = Data.Size;
  Image.Sections.push_back(Storage);
  Image.Segments.push_back(std::move(Data));
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
    target datalayout = "e-p:64:64"
    declare i32 @puts(ptr)
    declare void @consume_records(ptr)
    define void @render_table() {
      call i32 @puts(ptr inttoptr (i64 8192 to ptr))
      call void @consume_records(ptr inttoptr (i64 8192 to ptr))
      call void @consume_records(ptr inttoptr (i64 8200 to ptr))
      ret void
    }
  )",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module);
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  Options.Image = &Image;
  std::string Source;
  llvm::raw_string_ostream Out(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image));
  EXPECT_NE(Source.find("puts(\"ab\")"), std::string::npos) << Source;
  EXPECT_EQ(Source.find("consume_records(\"ab\")"), std::string::npos)
      << Source;
  source_call_execution_test::compileAndRun(Source + R"(
static const unsigned char *first;
static int seen;
void consume_records(void *p) {
  const unsigned char *bytes = p;
  if (!first)
    first = bytes;
  if (bytes == first + 8 * seen && bytes[4] == 5 + 2 * seen)
    ++seen;
}
int main(void) {
  render_table();
  return seen != 2;
}
)");

  // A fixup after both text prefixes can still change the table.
  Image.DataPtrRelocSlots.insert(0x200c);
  std::string External;
  llvm::raw_string_ostream Declarations(External);
  ASSERT_TRUE(
      LLVMCEmitter().emit(*Module, Declarations, Options, nullptr, &Image));
  EXPECT_EQ(External.find("static const uint8_t"), std::string::npos)
      << External;
  EXPECT_NE(External.find("consume_records(&"), std::string::npos) << External;
  source_call_execution_test::checkSyntax(External);
}

TEST(CSourcePresentation, FixedImageStringsBelongOnlyToTheirReadingArgument) {
  enum class Case {
    String,
    Buffer,
    Movable,
    Object,
    Writable,
    WritableBuffer,
    Fragment,
    Relocation,
    TooLong,
    Wrap,
    Code
  };
  for (Case C : {Case::String, Case::Buffer, Case::Movable, Case::Object,
                 Case::Writable, Case::WritableBuffer, Case::Fragment,
                 Case::Relocation, Case::TooLong, Case::Wrap, Case::Code}) {
    SCOPED_TRACE(int(C));
    constexpr va_t Text = 0x204000;
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Format = BinaryFormat::ELF;
    Image.Bits = Bitness::Bits64;
    Image.LoadsAtLinkAddress = C != Case::Movable;
    Image.IsRelocatable = C == Case::Object;
    Segment Data;
    Data.VA = Text;
    Data.Data = {'d', 'o', 'n', 'e', '\n', 0, 'x', 0};
    Data.Size = Data.FileSz = Data.Data.size();
    Data.Flags = SegmentFlags::Readable;
    if (C == Case::Writable || C == Case::WritableBuffer)
      Data.Flags = Data.Flags | SegmentFlags::Writable;
    if (C == Case::Code)
      Data.Flags = Data.Flags | SegmentFlags::Executable;
    if (C == Case::Relocation)
      Image.DataPtrRelocSlots.insert(Text);
    Image.Segments.push_back(std::move(Data));

    HighFunc Function;
    Function.Entry = 0x1000;
    Function.Name = "print_number";
    Function.ReturnType = NdType::makeInt(8, false);
    const auto Value = HighExpr::makeConst(
        Text, 8,
        C == Case::Fragment ? ConstantAddressProvenance::AddressFragment
                            : ConstantAddressProvenance::Scalar);
    HighStmt Call;
    Call.Kind = StmtKind::Call;
    const bool Buffer = C == Case::Buffer || C == Case::TooLong ||
                        C == Case::Wrap || C == Case::WritableBuffer;
    if (Buffer) {
      const auto Size = C == Case::Wrap ? UINT64_MAX : 1;
      const auto Count = C == Case::TooLong ? 7 : 5;
      Call.CallExpr = HighExpr::makeCall("fwrite", 0x3000,
                                         {Value, HighExpr::makeConst(Size, 8),
                                          HighExpr::makeConst(Count, 8),
                                          HighExpr::makeConst(0, 8)});
    } else
      Call.CallExpr = HighExpr::makeCall("puts", 0x3000, {Value});
    Function.Body.push_back(std::move(Call));
    auto &Return = Function.Body.emplace_back();
    Return.Kind = StmtKind::Return;
    Return.RetVal = Value;
    CEmitterOptions Options;
    Options.TheArch = Image.Arch;
    Options.Format = Image.Format;
    Options.Image = &Image;
    Options.EmitComments = false;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(HighCEmitter().emit({Function}, Out, Options));
    EXPECT_EQ(Source.find(Buffer ? "fwrite(\"done\\n\"" : "puts(\"done\\n\"") !=
                  std::string::npos,
              C == Case::String || C == Case::Buffer)
        << Source;
    EXPECT_NE(Source.find("return 0x204000"), std::string::npos) << Source;
  }
}

TEST(CSourcePresentation, WindowsFormatsInCodeKeepTheirAddressesOnBothRoutes) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits64;
  Segment Code;
  Code.VA = 0x2000;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Code.Data = {'%', 'd', 0, 0};
  for (char16_t Ch : u"\\编号*/%d") {
    Code.Data.push_back(static_cast<uint8_t>(Ch));
    Code.Data.push_back(static_cast<uint8_t>(Ch >> 8));
  }
  Code.Size = Code.FileSz = Code.Data.size();
  Section Text;
  Text.VA = Code.VA;
  Text.Flags = Code.Flags;
  Text.Size = Text.FileSz = Code.Size;
  Image.Sections.push_back(Text);
  Image.Segments.push_back(std::move(Code));
  EXPECT_FALSE(imageStringComment(&Image, 0x2004));
  EXPECT_FALSE(imageStringLiteral(&Image, 0x2004));

  HighFunc Function;
  Function.Entry = 0x1000;
  Function.Name = "render";
  Function.ReturnType = NdType::makeVoid();
  // The capacity and a variadic integer have the same bits as the format
  // address. Neither is a second string. A name suffix is not a contract.
  auto Call = [&](const char *Name, va_t Entry, va_t Format) {
    HighStmt Statement;
    Statement.Kind = StmtKind::Call;
    Statement.CallExpr = HighExpr::makeCall(
        Name, Entry,
        {HighExpr::makeConst(0, 8), HighExpr::makeConst(0x2004, 8),
         HighExpr::makeConst(Format, 8, ConstantAddressProvenance::Address),
         HighExpr::makeConst(0x2004, 8)});
    Function.Body.push_back(std::move(Statement));
  };
  Call("_snwprintf", 0x3000, 0x2004);
  Call("_snprintf", 0x3010, 0x2000);
  Call("custom_snwprintf", 0x3020, 0x2004);
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
    target datalayout = "e-p:64:64"
    declare i32 @_snwprintf(i64, i64, i64, ...)
    declare i32 @_snprintf(i64, i64, ptr, ...)
    declare void @custom_snwprintf(i64, i64, i64, i64)
    define void @render() {
      call i32 (i64, i64, i64, ...) @_snwprintf(i64 0, i64 8196, i64 8196, i64 8196)
      call i32 (i64, i64, ptr, ...) @_snprintf(i64 0, i64 8196, ptr inttoptr (i64 8192 to ptr), i64 8196)
      call void @custom_snwprintf(i64 0, i64 8196, i64 8196, i64 8196)
      ret void
    }
  )",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  for (bool LLVM : {false, true})
    for (bool Comments : {false, true}) {
      SCOPED_TRACE(LLVM);
      SCOPED_TRACE(Comments);
      CEmitterOptions Options;
      Options.TheArch = Image.Arch;
      Options.Format = Image.Format;
      Options.Image = &Image;
      Options.EmitComments = Comments;
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      ASSERT_TRUE(
          LLVM ? LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image)
               : HighCEmitter().emit({Function}, Out, Options));
      EXPECT_NE(
          Source.find("#if !defined(__MINGW32__) || !defined(_WSTDIO_DEFINED)\n"
                      "extern int32_t _snwprintf(wchar_t *, size_t, const "
                      "wchar_t *, ...);\n"
                      "#endif"),
          std::string::npos)
          << Source;
      const auto Start = Source.rfind("render(");
      ASSERT_NE(Start, std::string::npos);
      const llvm::StringRef Body = llvm::StringRef(Source).drop_front(Start);
      EXPECT_TRUE(Body.contains("0x2004")) << Source;
      EXPECT_TRUE(Body.contains("0x2000")) << Source;
      EXPECT_EQ(Body.count(R"(/* UTF-16LE "\\编号* /%d" */)"),
                Comments ? 1u : 0u)
          << Source;
      EXPECT_EQ(Body.count(R"(/* "%d" */)"), Comments ? 1u : 0u) << Source;
    }

  // Only the exact format slice, including its terminator, must be
  // immutable. A zero from padding or a neighboring section cannot finish it.
  const auto Preview = [&] {
    return codeFormatStringComment(Image, 0x2004, "_vsnwprintf", 2);
  };
  ASSERT_TRUE(Preview());
  EXPECT_FALSE(codeFormatStringComment(Image, 0x2004, "_snwprintf", 1));
  EXPECT_FALSE(codeFormatStringComment(Image, 0x2004, "swprintf", 2));
  Image.Sections.front().Size--;
  EXPECT_FALSE(Preview());
  Image.Sections.front() = Text;
  Image.Sections.front().FileSz--;
  EXPECT_FALSE(Preview());
  Image.Sections.front() = Text;
  Image.Sections.front().Flags = Text.Flags | SegmentFlags::Writable;
  EXPECT_FALSE(Preview());
  Image.Sections.front() = Text;
  Image.DataPtrRelocSlots.insert(0x2008);
  EXPECT_FALSE(Preview());
  EXPECT_EQ(codeFormatStringComment(Image, 0x2000, "_snprintf", 2),
            std::optional<std::string>("\"%d\""));
}

static BinaryImage windowsPrintfImage(std::u16string_view Format, bool Wide,
                                      SegmentFlags Extra) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits64;
  Segment Data;
  Data.VA = 0x2000;
  Data.Flags = SegmentFlags::Readable | Extra;
  for (char16_t C : Format) {
    Data.Data.push_back(static_cast<uint8_t>(C));
    if (Wide)
      Data.Data.push_back(static_cast<uint8_t>(C >> 8));
  }
  Data.Data.insert(Data.Data.end(), Wide ? 2 : 1, 0);
  Data.Size = Data.FileSz = Data.Data.size();
  Section Sec;
  Sec.VA = Data.VA;
  Sec.Flags = Data.Flags;
  Sec.Size = Sec.FileSz = Data.Size;
  Image.Sections.push_back(Sec);
  Image.Segments.push_back(std::move(Data));
  return Image;
}

TEST(CSourcePresentation, WindowsPrintfSeparatesTextFromPointerArguments) {
  for (const unsigned Width : {4u, 8u}) {
    SCOPED_TRACE(Width);
    auto Image = windowsPrintfImage(u"%d %s %p", false, SegmentFlags::None);
    if (Width == 4) {
      Image.Arch = Arch::X86;
      Image.Bits = Bitness::Bits32;
    }
    for (va_t VA : {0x3000, 0x4000}) {
      auto Data = Image.Segments.front();
      Data.VA = VA;
      Data.Data = {'t', 'e', 'x', 't', 0, 1, 2, 3};
      Data.Size = Data.FileSz = Data.Data.size();
      Image.Segments.push_back(Data);
      auto Sec = Image.Sections.front();
      Sec.VA = VA;
      Sec.Size = Sec.FileSz = Data.Size;
      Image.Sections.push_back(Sec);
    }
    const auto Address = [&](va_t VA) {
      return HighExpr::makeConst(VA, Width,
                                 ConstantAddressProvenance::DataAddress, VA);
    };
    HighFunc Function;
    Function.Entry = 0x1000;
    Function.Name = "render";
    Function.ReturnType = NdType::makeVoid();
    HighStmt Statement;
    Statement.Kind = StmtKind::Call;
    Statement.CallExpr =
        HighExpr::makeCall("printf", 0x5000,
                           {Address(0x2000), HighExpr::makeConst(7, 4),
                            Address(0x3000), Address(0x4000)});
    Function.Body.push_back(std::move(Statement));
    const std::string Bits = std::to_string(Width * 8);
    const std::string IR = "target datalayout = \"e-p:" + Bits + ":" + Bits +
                           "\"\n"
                           "declare i32 @printf(ptr, ...)\n"
                           "define void @render() {\n"
                           "call i32 (ptr, ...) @printf(ptr inttoptr (i" +
                           Bits + " 8192 to ptr), i32 7, ptr inttoptr (i" +
                           Bits + " 12288 to ptr), ptr inttoptr (i" + Bits +
                           " 16384 to ptr))\n ret void\n}";
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Diagnostic;
    auto Module = llvm::parseAssemblyString(IR, Diagnostic, Context);
    ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      CEmitterOptions Options;
      Options.TheArch = Image.Arch;
      Options.Format = Image.Format;
      Options.Image = &Image;
      Options.EmitComments = false;
      Options.WholeProgram = true;
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      ASSERT_TRUE(
          LLVM ? LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image)
               : HighCEmitter().emit({Function}, Out, Options));
      const auto Start = Source.rfind("printf(");
      ASSERT_NE(Start, std::string::npos) << Source;
      auto Call = llvm::StringRef(Source).drop_front(Start).split(';').first;
      ASSERT_EQ(Call.count(','), 3u) << Call.str();
      Call = Call.split(',').second.split(',').second;
      EXPECT_TRUE(Call.split(',').first.contains("\"text\"")) << Call.str();
      EXPECT_TRUE(Call.split(',').second.contains("g_4000_bytes"))
          << Call.str();
      EXPECT_EQ(Source.find("g_3000_bytes"), std::string::npos) << Source;

      if (Width == 4) {
        // Here the first two words together are one integer. A partial
        // proof would mark its upper half as a string.
        auto &Bytes = Image.Segments.front().Data;
        const auto Saved = Bytes;
        Bytes = {'%', 'I', '6', '4', 'u', ' ', '%', 's', 0};
        std::string Rejected;
        llvm::raw_string_ostream RejectedOut(Rejected);
        ASSERT_TRUE(
            LLVM ? LLVMCEmitter().emit(*Module, RejectedOut, Options, nullptr,
                                       &Image)
                 : HighCEmitter().emit({Function}, RejectedOut, Options));
        EXPECT_NE(Rejected.find("g_3000_bytes"), std::string::npos) << Rejected;
        Bytes = Saved;
      }
    }
  }
}

TEST(CSourcePresentation, WindowsPrintfCanAlsoPrintTheFormatAddress) {
  // A short format shares storage with other bytes. The first operand
  // reads to NUL. The second one still observes the original address.
  auto Image = windowsPrintfImage(std::u16string(u"%p\n") + u'\0' + u"more",
                                  false, SegmentFlags::None);
  auto Address = HighExpr::makeConst(
      0x2000, 8, ConstantAddressProvenance::DataAddress, 0x2000);
  HighFunc Function;
  Function.Entry = 0x1000;
  Function.Name = "render";
  Function.ReturnType = NdType::makeVoid();
  HighStmt Statement;
  Statement.Kind = StmtKind::Call;
  Statement.CallExpr = HighExpr::makeCall("printf", 0x5000, {Address, Address});
  Function.Body.push_back(std::move(Statement));

  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
    target datalayout = "e-p:64:64"
    declare i32 @printf(ptr, ...)
    define void @render() {
      call i32 (ptr, ...) @printf(ptr inttoptr (i64 8192 to ptr),
                                  ptr inttoptr (i64 8192 to ptr))
      ret void
    })",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    CEmitterOptions Options;
    Options.TheArch = Image.Arch;
    Options.Format = Image.Format;
    Options.Image = &Image;
    Options.EmitComments = false;
    Options.WholeProgram = true;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(
        LLVM ? LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image)
             : HighCEmitter().emit({Function}, Out, Options));
    const auto Start = Source.rfind("printf(");
    ASSERT_NE(Start, std::string::npos) << Source;
    auto Call = llvm::StringRef(Source).drop_front(Start).split(';').first;
    EXPECT_EQ(Call.split(',').first, "printf(\"%p\\n\"") << Call.str();
    EXPECT_TRUE(Call.split(',').second.contains("g_2000_bytes")) << Call.str();
    EXPECT_NE(Source.find("g_2000_bytes[9]"), std::string::npos) << Source;
  }
}

TEST(CSourcePresentation, Win32PrintfCanUseTheWholeReturnValue) {
  enum Change {
    Same,
    DifferentResult,
    DifferentVersion,
    WrongShift,
    Swapped,
    Signed,
    ExactShift,
    LowNoWrap,
    HighNoWrap,
    Count
  };
  for (int Edit = Same; Edit != Count; ++Edit) {
    SCOPED_TRACE(Edit);
    auto Image = windowsPrintfImage(Edit == Signed ? u"%lld %u" : u"%llx %u",
                                    false, SegmentFlags::None);
    Image.Arch = Arch::X86;
    Image.Bits = Bitness::Bits32;
    HighFunc Function;
    Function.Entry = 0x1000;
    Function.Name = "render";
    Function.ReturnType = NdType::makeVoid();
    const auto Wide = NdType::makeInt(8, true);
    const auto Result = [&](int Id) {
      MedVar V;
      V.Kind = MedVar::Temp;
      V.TheArch = Arch::X86;
      V.Id = Edit == DifferentVersion ? 1 : Id;
      V.SSAVer = Edit == DifferentVersion ? Id : 0;
      V.Size = 8;
      return HighExpr::makeVar(V, Wide);
    };
    for (int Id : {1, 2}) {
      HighStmt Read;
      Read.Kind = StmtKind::Assign;
      Read.KeepsName = true;
      Read.Dst = Result(Id);
      Read.Val = HighExpr::makeCall("read_pair", 0x4000, {});
      Read.Val->Type = Wide;
      Function.Body.push_back(std::move(Read));
    }
    const auto Part = [&](int Id, unsigned At) {
      auto Word = HighExpr::makeBinop(NdOp::SUBBYTES, Result(Id),
                                      HighExpr::makeConst(At, 4));
      Word->Type = NdType::makeInt(4, true);
      return Word;
    };
    const bool Other = Edit == DifferentResult || Edit == DifferentVersion;
    auto Low = Part(1, 0);
    auto High = Part(Other ? 2 : 1, Edit == WrongShift ? 3 : 4);
    if (Edit == Swapped)
      std::swap(Low, High);
    HighStmt Call;
    Call.Kind = StmtKind::Call;
    Call.CallExpr = HighExpr::makeCall(
        "printf", 0x5000,
        {HighExpr::makeConst(0x2000, 4, ConstantAddressProvenance::DataAddress,
                             0x2000),
         Low, High, HighExpr::makeConst(19, 4)});
    Function.Body.push_back(std::move(Call));

    std::string IR = R"(
      target datalayout = "e-p:32:32"
      declare i32 @printf(ptr, ...)
      declare i64 @read_pair()
      define void @render() {
        %first = call i64 @read_pair()
        %second = call i64 @read_pair()
        %low = trunc )";
    if (Edit == LowNoWrap)
      IR += "nsw ";
    IR += "i64 %first to i32\n %shift = lshr ";
    if (Edit == ExactShift)
      IR += "exact ";
    IR += Other ? "i64 %second, " : "i64 %first, ";
    IR += Edit == WrongShift ? "24" : "32";
    IR += "\n %high = trunc ";
    if (Edit == HighNoWrap)
      IR += "nuw ";
    IR += R"(i64 %shift to i32
        call i32 (ptr, ...) @printf(ptr inttoptr (i32 8192 to ptr), )";
    IR += Edit == Swapped ? "i32 %high, i32 %low" : "i32 %low, i32 %high";
    IR += ", i32 19)\n ret void\n}";
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Diagnostic;
    auto Module = llvm::parseAssemblyString(IR, Diagnostic, Context);
    ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
    for (bool LLVM : {false, true}) {
      if (!LLVM && Edit >= ExactShift)
        continue;
      SCOPED_TRACE(LLVM);
      CEmitterOptions Options;
      Options.TheArch = Image.Arch;
      Options.Format = Image.Format;
      Options.Image = &Image;
      Options.EmitComments = false;
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      ASSERT_TRUE(
          LLVM ? LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image)
               : HighCEmitter().emit({Function}, Out, Options));
      const auto Start = Source.rfind("printf(");
      ASSERT_NE(Start, std::string::npos);
      const auto Line =
          llvm::StringRef(Source).drop_front(Start).split(';').first;
      SCOPED_TRACE(Line.str());
      EXPECT_EQ(Line.count(','), 2u);
      EXPECT_FALSE(Line.contains("read_pair("));
      const auto Integer = Line.split(',').second.split(',').first;
      EXPECT_EQ(Integer.contains("<< 32"), Edit != Same && Edit != Signed);
      EXPECT_TRUE(
          Integer.contains(Edit == Signed ? "(int64_t)" : "(uint64_t)"));
      if (Edit == Same || Edit == Signed) {
        EXPECT_FALSE(Integer.contains(">>"));
        EXPECT_FALSE(Integer.contains("32_t"));
      }
    }
  }
}

TEST(CSourcePresentation, Win32PrintfConsumesBothWordsBeforeTheNextArgument) {
  auto Check = [](std::u16string_view Format, llvm::ArrayRef<unsigned> Widths,
                  unsigned Pairs, bool Typed,
                  SegmentFlags Extra = SegmentFlags::None) {
    auto Image = windowsPrintfImage(Format, false, Extra);
    Image.Arch = Arch::X86;
    Image.Bits = Bitness::Bits32;
    HighFunc Function;
    Function.Entry = 0x1000;
    Function.Name = "render";
    Function.ReturnType = NdType::makeVoid();
    HighStmt Statement;
    Statement.Kind = StmtKind::Call;
    Statement.CallExpr = HighExpr::makeCall(
        "printf", 0x5000,
        {HighExpr::makeConst(0x2000, 4, ConstantAddressProvenance::DataAddress,
                             0x2000)});
    std::string IR = R"(
      target datalayout = "e-p:32:32"
      declare i32 @printf(ptr, ...)
      define void @render() {
        call i32 (ptr, ...) @printf(ptr inttoptr (i32 8192 to ptr))";
    // A zero width denotes a pointer passed in place of a word.
    for (const auto &[Index, Width] : llvm::enumerate(Widths)) {
      const auto Value = Width && Index + 1 < Widths.size() ? Index + 1 : 0;
      auto Arg = HighExpr::makeConst(Value, Width ? Width : 4);
      if (!Width) {
        Arg->Type = NdType::makePtr();
        Arg->Type->Size = 4;
        IR += ", ptr null";
      } else
        IR += ", i" + std::to_string(Width * 8) + " " + std::to_string(Value);
      Statement.CallExpr->Operands.push_back(std::move(Arg));
    }
    IR += ")\n ret void\n}";
    Function.Body.push_back(std::move(Statement));
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Diagnostic;
    auto Module = llvm::parseAssemblyString(IR, Diagnostic, Context);
    ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
    for (bool LLVM : {false, true}) {
      SCOPED_TRACE(LLVM);
      CEmitterOptions Options;
      Options.TheArch = Image.Arch;
      Options.Format = Image.Format;
      Options.Image = &Image;
      Options.EmitComments = false;
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      ASSERT_TRUE(
          LLVM ? LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image)
               : HighCEmitter().emit({Function}, Out, Options));
      const auto Start = Source.rfind("printf(");
      ASSERT_NE(Start, std::string::npos);
      const auto Call =
          llvm::StringRef(Source).drop_front(Start).split(';').first;
      SCOPED_TRACE(Call.str());
      EXPECT_EQ(Call.count(','), Widths.size() - Pairs);
      EXPECT_EQ(Call.count("<< 32"), Pairs);
      EXPECT_EQ(Call.split(',').second.contains("(void *)"), Typed);
      if (Pairs) {
        EXPECT_TRUE(Call.contains("(int64_t)"));
        EXPECT_TRUE(Call.contains("(uint64_t)"));
      }
    }
  };
  Check(u"%*lld %I64x %zu %p", {4, 4, 4, 4, 4, 4, 4}, 2, true);
  // Even an extra zero remains in a Win32 call.
  Check(u"%lld %p", {4, 4, 4, 4}, 1, true);
  Check(u"%lld %p", {8, 4}, 0, true);
  // Never project even the first conversion of an incomplete contract.
  Check(u"%lld %p", {4, 4}, 0, false);
  Check(u"%lld %p", {4, 2, 4}, 0, false);
  Check(u"%lld %p", {4, 8, 4}, 0, false);
  Check(u"%lld %p", {4, 0, 4}, 0, false);
  Check(u"%lld %p %n", {4, 4, 4, 4}, 0, false);
  Check(u"%lld %p", {4, 4, 4}, 0, false, SegmentFlags::Writable);
}

TEST(CSourcePresentation, WindowsPrintfRecoversOnlyTheConsumedScalarTail) {
  auto Check = [](std::u16string_view Format, llvm::ArrayRef<uint64_t> Tail,
                  unsigned Printed, llvm::ArrayRef<llvm::StringRef> Casts,
                  SegmentFlags Extra = SegmentFlags::Executable,
                  std::string Name = "_snwprintf") {
    const bool Wide = Name == "_snwprintf";
    auto Image = windowsPrintfImage(Format, Wide, Extra);

    HighFunc Function;
    Function.Entry = 0x1000;
    Function.Name = "render";
    Function.ReturnType = NdType::makeVoid();
    HighStmt Statement;
    Statement.Kind = StmtKind::Call;
    Statement.CallExpr = HighExpr::makeCall(
        Name, 0x3000,
        {HighExpr::makeConst(0, 8), HighExpr::makeConst(40, 8),
         HighExpr::makeConst(0x2000, 8, ConstantAddressProvenance::Address)});
    std::string IR = R"(
      target datalayout = "e-p:64:64"
      declare i32 @_snwprintf(i64, i64, ptr, ...)
      define void @render() {
        call i32 (i64, i64, ptr, ...) @_snwprintf(i64 0, i64 40, ptr inttoptr (i64 8192 to ptr))";
    for (uint64_t Value : Tail) {
      Statement.CallExpr->Operands.push_back(HighExpr::makeConst(Value, 8));
      IR += ", i64 " + std::to_string(Value);
    }
    IR += ")\n ret void\n}";
    Function.Body.push_back(std::move(Statement));
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Diagnostic;
    auto Module = llvm::parseAssemblyString(IR, Diagnostic, Context);
    ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
    Module->getFunction("_snwprintf")->setName(Name);
    for (bool LLVM : {false, true})
      for (bool Comments : {false, true}) {
        SCOPED_TRACE(LLVM);
        SCOPED_TRACE(Comments);
        CEmitterOptions Options;
        Options.TheArch = Image.Arch;
        Options.Format = Image.Format;
        Options.Image = &Image;
        Options.EmitComments = Comments;
        std::string Source;
        llvm::raw_string_ostream Out(Source);
        ASSERT_TRUE(
            LLVM ? LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image)
                 : HighCEmitter().emit({Function}, Out, Options));
        const auto Start = Source.rfind(Name + "(");
        ASSERT_NE(Start, std::string::npos);
        if (!Wide)
          EXPECT_NE(Source.find("#include <stddef.h>"), std::string::npos);
        auto Call = llvm::StringRef(Source).drop_front(Start).split(';').first;
        EXPECT_EQ(Call.count(','), 2u + Printed) << Call.str();
        for (unsigned I = 0; I < 3; ++I)
          Call = Call.split(',').second;
        if (Casts.empty())
          EXPECT_FALSE(Call.contains("(int32_t)")) << Call.str();
        for (const auto Cast : Casts) {
          EXPECT_TRUE(Call.split(',').first.contains(Cast)) << Call.str();
          Call = Call.split(',').second;
        }
      }
  };
  Check(u"\\test%d", {9, 0, 0}, 1, {"(int32_t)"});
  Check(u"%d", {0, 0, 0}, 1, {"(int32_t)"}, SegmentFlags::None);
  Check(u"%ls", {9, 0, 0}, 1, {"(const wchar_t *)"}, SegmentFlags::Executable,
        "snprintf");
  Check(u"%% %*.*ls", {8, 0, 0}, 3,
        {"(int32_t)", "(int32_t)", "(const wchar_t *)"});
  Check(u"%s %S %p", {9, 8, 7}, 3,
        {"(const wchar_t *)", "(const char *)", "(void *)"});
  Check(u"%ld %lx %lu", {9, 4, 7}, 3,
        {"(long)", "(unsigned long)", "(unsigned long)"});
  Check(u"%ld %I64u %u", {9, 0, 0}, 3,
        {"(int32_t)", "(uint64_t)", "(uint32_t)"});
  Check(u"%d", {9, 7, 0}, 3, {"(int32_t)"});
  Check(u"%d %d", {9}, 1, {});
  Check(u"%d %n", {9, 0, 0}, 3, {});
  Check(u"%d", {9, 0, 0}, 3, {}, SegmentFlags::Writable);
  Check(u"%d\x01", {9, 0, 0}, 3, {});
  // The preview stops before the final directive. The parser cannot.
  Check(std::u16string(80, u'x') + u"%d%d", {9, 0, 0}, 2,
        {"(int32_t)", "(int32_t)"});
}

TEST(CSourcePresentation, APairOfRegistersPromisesNoAlignment) {
  // Compilers of 32-bit targets move eight bytes in halves, and take the first
  // half of one access for apart from the second of another where both types
  // promise eight aligned bytes. Here they are the same four bytes.
  enum class Unit { Words, Halves };
  const auto Printed = [](Arch TheArch, BinaryFormat Format, bool LLVM,
                          Unit Has, bool Classic = false) {
    CEmitterOptions Options;
    Options.TheArch = TheArch;
    Options.Format = Format;
    if (Classic)
      Options.ScalarPointers =
          CEmitterOptions::ScalarPointerSpelling::AliasTypes;
    const uint16_t PointerBytes = getTargetRegInfo(TheArch).PointerSize;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    if (LLVM) {
      const std::string Bits = std::to_string(8 * PointerBytes);
      const std::string Word = Has == Unit::Words ? "i64" : "i32";
      llvm::LLVMContext Context;
      llvm::SMDiagnostic Diagnostic;
      auto Module = llvm::parseAssemblyString(
          "target datalayout = \"e-p:" + Bits + ":" + Bits + R"("
        define void @move(ptr %to) {
          %from = getelementptr i8, ptr %to, i32 4
          %small = getelementptr i8, ptr %to, i32 16
          %first = load )" +
              Word + ", ptr %from, align 4\n  store " + Word +
              R"( %first, ptr %to, align 4
          %count = load i32, ptr %small, align 4
          %more = xor i32 %count, 3
          store i32 %more, ptr %small, align 4
          ret void
        })",
          Diagnostic, Context);
      EXPECT_TRUE(Module) << Diagnostic.getMessage().str();
      EXPECT_TRUE(Module && LLVMCEmitter().emit(*Module, Out, Options));
      return Source;
    }
    HighFunc Function;
    Function.Entry = 0x1000;
    Function.Name = "move";
    Function.ReturnType = NdType::makeVoid();
    const TypeRef Word = NdType::makeInt(Has == Unit::Words ? 8 : 4, false);
    const TypeRef Half = NdType::makeInt(4, false);
    const TypeRef Address = NdType::makeInt(PointerBytes, false);
    Function.Params = {{"to", Address}};
    MedVar To;
    To.Kind = MedVar::Param;
    To.Id = 0;
    To.Size = PointerBytes;
    To.TheArch = TheArch;
    const auto At = [&](uint64_t Offset) {
      const auto Base = HighExpr::makeVar(To, Address);
      if (!Offset)
        return Base;
      auto Sum = HighExpr::makeBinop(NdOp::INT_ADD, Base,
                                     HighExpr::makeConst(Offset, PointerBytes));
      Sum->Type = Address;
      return Sum;
    };
    const auto Store = [&](uint64_t Offset, std::shared_ptr<HighExpr> Value) {
      HighStmt Statement;
      Statement.Kind = StmtKind::Store;
      Statement.StoreAddr = At(Offset);
      Statement.StoreVal = std::move(Value);
      Function.Body.push_back(std::move(Statement));
    };
    Store(0, HighExpr::makeLoad(At(4), Word));
    auto More =
        HighExpr::makeBinop(NdOp::INT_XOR, HighExpr::makeLoad(At(16), Half),
                            HighExpr::makeConst(3, 4));
    More->Type = Half;
    Store(16, std::move(More));
    // An address that has a type, and an update in place.
    const auto Typed = At(8);
    Typed->Type = NdType::makePtr(Word);
    Store(24, HighExpr::makeLoad(Typed, Word));
    auto Sum =
        HighExpr::makeBinop(NdOp::INT_ADD, HighExpr::makeLoad(At(32), Word),
                            HighExpr::makeConst(5, Word->Size));
    Sum->Type = Word;
    Store(32, std::move(Sum));
    EXPECT_TRUE(HighCEmitter().emit({Function}, Out, Options));
    return Source;
  };
  const std::pair<std::pair<Arch, BinaryFormat>, bool> Targets[] = {
      {{Arch::ARM, BinaryFormat::ELF}, true},
      {{Arch::ARM, BinaryFormat::COFF}, true},
      // Apple's 32-bit ARM and the i386 System V ABI align them to four.
      {{Arch::ARM, BinaryFormat::MachO}, false},
      {{Arch::X86, BinaryFormat::COFF}, true},
      {{Arch::X86, BinaryFormat::ELF}, false},
      {{Arch::PPC32, BinaryFormat::ELF}, true},
      {{Arch::RISCV32, BinaryFormat::ELF}, true},
      {{Arch::X64, BinaryFormat::COFF}, false},
      {{Arch::AArch64, BinaryFormat::ELF}, false},
  };
  for (const auto &[Target, Pairs] : Targets)
    for (const bool LLVM : {false, true}) {
      const auto [TheArch, Format] = Target;
      SCOPED_TRACE(static_cast<int>(TheArch));
      SCOPED_TRACE(static_cast<int>(Format));
      const std::string Words = Printed(TheArch, Format, LLVM, Unit::Words);
      const auto Has = [&](llvm::StringRef Text) {
        return llvm::StringRef(Words).contains(Text);
      };
      EXPECT_EQ(Has("typedef uint64_t _QWORD "), Pairs) << Words;
      EXPECT_EQ(Has("*(_QWORD *)"), Pairs) << Words;
      EXPECT_EQ(Has("*(uint64_t *)"), !Pairs) << Words;
      EXPECT_TRUE(Has("*(uint32_t *)")) << Words;
      EXPECT_FALSE(llvm::StringRef(Printed(TheArch, Format, LLVM, Unit::Halves))
                       .contains("_QWORD"));
      // Who asked for those types of every size has them.
      const std::string Classic =
          Printed(TheArch, Format, LLVM, Unit::Words, /*Classic=*/true);
      EXPECT_TRUE(llvm::StringRef(Classic).contains("*(_QWORD *)")) << Classic;
      EXPECT_TRUE(llvm::StringRef(Classic).contains("*(_DWORD *)")) << Classic;
    }
}

TEST(CSourcePresentation, WindowsPrintfTypesAnExactWidthLoadAtItsRead) {
  auto Check = [](std::u16string_view Format, unsigned Bytes,
                  llvm::StringRef Expected, bool Alias, bool Shared) {
    auto Image = windowsPrintfImage(Format, true, SegmentFlags::Executable);
    CEmitterOptions Options;
    Options.TheArch = Image.Arch;
    Options.Format = Image.Format;
    Options.Image = &Image;
    Options.EmitComments = false;
    if (Alias)
      Options.ScalarPointers =
          CEmitterOptions::ScalarPointerSpelling::AliasTypes;
    const auto Type = NdType::makeInt(Bytes, false);
    HighFunc Function;
    Function.Entry = 0x1000;
    Function.Name = "render";
    Function.ReturnType = NdType::makeVoid();
    Function.Params = {{"arg0", NdType::makePtr()}};
    MedVar Pointer;
    Pointer.Kind = MedVar::Param;
    Pointer.Id = 0;
    Pointer.Size = 8;
    Pointer.TheArch = Arch::X64;
    auto Load =
        HighExpr::makeLoad(HighExpr::makeVar(Pointer, NdType::makePtr()), Type);
    auto Arg = Load;
    std::string T = "i" + std::to_string(8 * Bytes);
    std::string IR = R"(
      target datalayout = "e-p:64:64"
      declare i32 @_snwprintf(i64, i64, ptr, ...)
      declare void @observe(i32)
      define void @render(ptr %arg0) {
        %word = load )" +
                     T + ", ptr %arg0, align 1\n";
    std::string Value = "%word";
    if (Bytes == 4) {
      Arg = HighExpr::makeUnary(NdOp::INT_ZEXT, Load);
      Arg->Type = NdType::makeInt(8, false);
      IR += "%ext = zext i32 %word to i64\n";
      Value = "%ext";
    }
    HighStmt Call;
    Call.Kind = StmtKind::Call;
    Call.CallExpr = HighExpr::makeCall(
        "_snwprintf", 0x3000,
        {HighExpr::makeConst(0, 8), HighExpr::makeConst(40, 8),
         HighExpr::makeConst(0x2000, 8, ConstantAddressProvenance::Address),
         Arg});
    Function.Body.push_back(Call);
    IR += "call i32 (i64, i64, ptr, ...) @_snwprintf(i64 0, i64 40, ptr "
          "inttoptr (i64 8192 to ptr), i64 " +
          Value + ")\n";
    if (Shared)
      IR += "call void @observe(i32 %word)\n";
    IR += "ret void\n}";
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Diagnostic;
    auto Module = llvm::parseAssemblyString(IR, Diagnostic, Context);
    ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
    enum class Route { Inline, Local, LLVM };
    for (auto Mode : {Route::Inline, Route::Local, Route::LLVM}) {
      if (Mode == Route::Inline && Shared)
        continue;
      if (Mode == Route::Local) {
        MedVar Temporary;
        Temporary.Kind = MedVar::Temp;
        Temporary.Id = 7;
        Temporary.Size = Bytes;
        HighStmt Read;
        Read.Kind = StmtKind::Assign;
        Read.KeepsName = true;
        Read.Dst = HighExpr::makeVar(Temporary, Type);
        Read.Val = Load;
        auto Word = HighExpr::makeVar(Temporary, Type);
        if (Arg == Load)
          Call.CallExpr->Operands.back() = Word;
        else
          Arg->Operands[0] = Word;
        Function.Body = {Read, Call};
        if (Shared) {
          HighStmt Other;
          Other.Kind = StmtKind::Call;
          Other.CallExpr = HighExpr::makeCall("observe", 0x4000, {Word});
          Function.Body.push_back(Other);
        }
      }
      SCOPED_TRACE(static_cast<int>(Mode));
      SCOPED_TRACE(Format.size());
      std::string Source;
      llvm::raw_string_ostream Out(Source);
      ASSERT_TRUE(
          Mode == Route::LLVM
              ? LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image)
              : HighCEmitter().emit({Function}, Out, Options));
      const auto Pos = Source.rfind("_snwprintf(");
      ASSERT_NE(Pos, std::string::npos);
      const auto Last = llvm::StringRef(Source)
                            .drop_front(Pos)
                            .split(';')
                            .first.rsplit(", ")
                            .second;
      if (Expected.empty()) {
        EXPECT_TRUE(Last.starts_with("(int32_t)")) << Source;
        EXPECT_NE(Source.find(Bytes == 4 ? "*(uint32_t *)" : "*(uint64_t *)"),
                  std::string::npos)
            << Source;
        continue;
      }
      const std::string Access =
          "*(" + (Alias ? "_SDWORD" : Expected.str()) + " *)";
      if (Mode != Route::Inline) {
        ASSERT_TRUE(!Last.empty() && !Last.contains('(') && Last.ends_with(")"))
            << Source;
        const auto Local = Last.drop_back().str();
        EXPECT_NE(Source.find("    " + Expected.str() + " " + Local + ";"),
                  std::string::npos)
            << Source;
        EXPECT_NE(Source.find(Local + " = " + Access), std::string::npos)
            << Source;
      } else {
        EXPECT_TRUE(Last.starts_with(Access)) << Source;
      }
    }
  };
  Check(u"%d", 4, "int32_t", false, false);
  Check(u"%d", 4, "int32_t", true, false);
  Check(u"%08x", 4, "uint32_t", false, false);
  Check(u"%I64d", 8, "int64_t", false, false);
  // A wider read and a second consumer must keep their original views.
  Check(u"%d", 8, "", false, false);
  Check(u"%d", 4, "", false, true);
}

static void checkWindowsCall(
    std::string Name, llvm::ArrayRef<uint64_t> Arguments,
    llvm::function_ref<void(llvm::StringRef, llvm::StringRef)> Check,
    BinaryFormat Format = BinaryFormat::COFF, DebugContext *Debug = nullptr) {
  SCOPED_TRACE(Name);
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = Format;
  Image.Bits = Bitness::Bits64;
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Format;
  Options.Image = &Image;
  Options.EmitComments = false;
  HighFunc Function;
  Function.Entry = 0x1000;
  Function.Name = "render";
  Function.ReturnType = NdType::makeVoid();
  HighStmt Call;
  Call.Kind = StmtKind::Call;
  Call.CallExpr = HighExpr::makeCall(Name, 0x3000, {});
  std::string Types, Values;
  for (unsigned I = 0; I < Arguments.size(); ++I) {
    if (I) {
      Types += ", ";
      Values += ", ";
    }
    const auto Value = Arguments[I];
    Call.CallExpr->Operands.push_back(
        HighExpr::makeConst(Value, 8, ConstantAddressProvenance::Scalar));
    Types += "i64";
    Values += "i64 " + std::to_string(Value);
  }
  Function.Body.push_back(Call);
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(
      "target datalayout = \"e-p:64:64\"\ndeclare void @" + Name + "(" + Types +
          ")\ndefine void @render() {\n call void @" + Name + "(" + Values +
          ")\n ret void\n}",
      Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  if (Debug)
    rewrite_source::setOriginalVA(*Module->getFunction(Name), 0x3000);
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(LLVM ? LLVMCEmitter().emit(*Module, Out, Options, Debug, &Image)
                     : HighCEmitter().emit({Function}, Out, Options, Debug));
    auto Pos = Source.rfind(Name + "(");
    ASSERT_NE(Pos, std::string::npos);
    // A by-value record can contain its own calls to memcpy.
    auto Args = llvm::StringRef(Source)
                    .drop_front(Pos + Name.size() + 1)
                    .split('\n')
                    .first.rsplit(");")
                    .first;
    Check(Source, Args);
  }
}

TEST(CSourcePresentation, OnlyExactIntrinsicNamesReplaceCallees) {
  EXPECT_EQ(llvmIntrinsicToCName(nullptr), nullptr);
  EXPECT_EQ(llvmIntrinsicToCName(""), nullptr);
  EXPECT_EQ(llvmIntrinsicToCName("ExAllocatePool2"), nullptr);
  EXPECT_EQ(llvmIntrinsicToCName("llvm.ctpop.i32.other"), nullptr);
  EXPECT_STREQ(llvmIntrinsicToCName("llvm.ctpop.i32"), "__builtin_popcount");
}

TEST(CSourcePresentation, WindowsTagLiteralsBelongToOneParameter) {
  auto Check = [](std::string Name, unsigned Count, unsigned Index,
                  uint64_t Value, llvm::StringRef Literal,
                  BinaryFormat Format = BinaryFormat::COFF) {
    // The same bits in a size, flag or pointer slot are not a tag.
    checkWindowsCall(
        Name, std::vector<uint64_t>(Count, Value),
        [&](llvm::StringRef Source, llvm::StringRef Args) {
          EXPECT_EQ(
              Source.find("#pragma GCC diagnostic ignored \"-Wmultichar\"") !=
                  std::string::npos,
              !Literal.empty());
          for (unsigned I = 0; I < Count; ++I) {
            auto [Arg, Rest] = Args.split(", ");
            if (I == Index && !Literal.empty())
              EXPECT_EQ(Arg, Literal) << Source.str();
            else
              EXPECT_FALSE(Arg.contains('\'')) << Source.str();
            Args = Rest;
          }
        },
        Format);
  };
  Check("ExAllocatePoolWithTag", 3, 2, 0x206B6444, "' kdD'");
  Check("ExAllocatePool3", 5, 2, 0x31676154, "'1gaT'");
  Check("ExFreePoolWithTag", 2, 1, 0x41275C42, "'A\\'\\\\B'");
  Check("ExInitializeLookasideListEx", 8, 6, 0x41424344, "'ABCD'");
  Check("ObReferenceObjectByHandleWithTag", 7, 4, 0x54616731, "'Tag1'");
  Check("FltAllocatePoolAlignedWithTag", 4, 3, 0x414243, "'ABC'");
  Check("NdisAllocateMemoryWithTagPriority", 4, 2, 0x41424344, "'ABCD'");
  Check("NdisFreeMemoryWithTagPriority", 3, 2, 0x6D61444E, "'maDN'");
  Check("VideoPortAllocatePool", 4, 3, 0x41, "'A'");
  Check("FsRtlAllocateAePushLock", 2, 1, 0x413F, "'A\\?'");
  Check("_RxAllocatePoolWithTag", 5, 2, 0x41424344, "'ABCD'");
  Check("WdfLookasideListCreate", 6, 4, 0x41424344, "'ABCD'");
  Check("StorPortAllocatePool", 4, 2, 0x41424344, "'ABCD'");
  Check("ExFreePoolWithTag", 2, 1, 0, "");
  Check("ExFreePoolWithTag", 2, 1, 0x41004243, "");
  Check("ExFreePoolWithTag", 2, 1, 0x141424344, "");
  Check("ExFreePoolWithTag", 2, 1, 0x7F424344, "");
  Check("customAllocateWithTag", 3, 2, 0x206B6444, "");
  Check("WdfObjectReferenceWithTag", 2, 1, 0x206B6444, ""); // PVOID
  Check("WdfMemoryCreate", 7, 3, 0x206B6444, "");           // hidden globals
  Check("ExAllocatePoolWithTag", 3, 2, 0x206B6444, "", BinaryFormat::ELF);
}

namespace {
class WindowsCallDebug final : public NullDebugContext {
public:
  FunctionSym FS;
  WindowsCallDebug() {
    FS.Addr = 0x3000;
    FS.ReturnType = NdType::makeVoid();
    FS.PrototypeFromHeader = true;
    FS.PrototypeLibrary = "test-header";
    FS.PlatformConvention = true;
  }
  std::optional<FunctionSym>
  resolvePrototype(llvm::StringRef Name) const override {
    return Name == FS.Name ? std::optional(FS) : std::nullopt;
  }
  std::optional<FunctionSym> resolveFunction(va_t Address) const override {
    return Address == FS.Addr ? std::optional(FS) : std::nullopt;
  }
  bool hasInfo() const override { return true; }
};
} // namespace

namespace {
ExprPtr flowWord(unsigned Id, unsigned Bytes = 8, bool Parameter = false) {
  MedVar V;
  V.Kind = Parameter ? MedVar::Param : MedVar::Temp;
  V.Id = Id;
  V.Size = Bytes;
  V.TheArch = Arch::X64;
  return HighExpr::makeVar(V, NdType::makeInt(Bytes, false));
}

HighStmt flowAssign(ExprPtr Destination, ExprPtr Value) {
  HighStmt S;
  S.Kind = StmtKind::Assign;
  S.KeepsName = true;
  S.Dst = Destination;
  S.Val = Value;
  return S;
}

TEST(CSourcePresentation, AHiddenChoiceStillSuppliesItsFrameAddress) {
  const auto Word = NdType::makeInt(8, false);
  MedVar SP;
  SP.Kind = MedVar::Reg;
  SP.Size = 8;
  SP.TheArch = Arch::X64;
  SP.RegOff = getTargetRegInfo(Arch::X64).StackPointer;
  const auto Base = HighExpr::makeVar(SP, Word);
  auto Slot = [](ExprPtr From, unsigned Offset) {
    return HighExpr::makeBinop(NdOp::INT_SUB, From,
                               HighExpr::makeConst(Offset, 8));
  };
  auto Copy = [&](unsigned Offset) {
    HighStmt S = flowAssign(flowWord(12), Slot(Base, Offset));
    S.IsPhiCopy = true;
    S.KeepsName = false;
    return S;
  };
  auto Emit = [&](bool Split, bool Distinct) {
    HighFunc F;
    F.Entry = 0x1000;
    F.Name = "slot";
    F.FrameSize = 64;
    F.ReturnType = Word;
    F.Params = {{"choose", Word}, {"value", Word}};
    if (Split) {
      HighStmt Branch;
      Branch.Kind = StmtKind::IfElse;
      Branch.Cond = flowWord(0, 8, true);
      Branch.Body = {Copy(24)};
      Branch.ElseBody = {Copy(Distinct ? 8 : 24)};
      F.Body.push_back(std::move(Branch));
    } else {
      F.Body.push_back(Copy(24));
    }
    HighStmt Store, Return;
    Store.Kind = StmtKind::Store;
    Store.StoreAddr = Slot(flowWord(12), 8);
    Store.StoreVal = flowWord(1, 8, true);
    Return.Kind = StmtKind::Return;
    Return.RetVal = HighExpr::makeLoad(Slot(flowWord(12), 8), Word);
    F.Body.push_back(std::move(Store));
    F.Body.push_back(std::move(Return));
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    EXPECT_TRUE(HighCEmitter().emit({F}, OS, Options));
    return Text;
  };
  const auto Simple = Emit(false, false);
  const auto Same = Emit(true, false);
  const auto Different = Emit(true, true);
  EXPECT_EQ(Simple, Same);
  EXPECT_EQ(Same.find("t12"), std::string::npos) << Same;
  EXPECT_NE(Different.find("if ("), std::string::npos) << Different;
  EXPECT_NE(Different.find("t12 ="), std::string::npos) << Different;
}

TEST(CSourcePresentation, ALoopLatchGuardKeepsTheWorkAtBodyDepth) {
  const auto Word = NdType::makeInt(8, false);
  HighFunc F;
  F.Name = "pump";
  F.Entry = 0x1000;
  F.ReturnType = Word;
  F.Params = {{"finished", Word}, {"ready", Word}};
  HighStmt Loop, Choose, Next, Work, Again, Stop, Done;
  Loop.Kind = StmtKind::For;
  Choose.Kind = Next.Kind = StmtKind::If;
  Choose.Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, flowWord(0, 8, true));
  Choose.Addr = 0x1010;
  Next.Cond = flowWord(1, 8, true);
  Work.Kind = StmtKind::Call;
  Work.CallExpr = HighExpr::makeCall("observe", 0x3000, {});
  Next.Body = {Work};
  Again.Kind = StmtKind::Continue;
  Again.Addr = 0x1020;
  Stop.Kind = StmtKind::Break;
  Stop.Addr = 0x1030;
  Done.Kind = StmtKind::Return;
  Done.RetVal = HighExpr::makeConst(8, 8);
  Choose.Body = {Work, Next, Again};
  Loop.Body = {Choose, Stop};
  F.Body = {Loop, Done};
  auto Emit = [&](CSourceMap *Map = nullptr) {
    CEmitterOptions Options;
    Options.SourceMap = Map;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    EXPECT_TRUE(HighCEmitter().emit({F}, OS, Options));
    return Text;
  };
  auto &Tail = F.Body.front().Body.front();
  HighSourceMap Origins = {
      observeHighStatement(F.Entry, {Again.Addr, 0}, Tail.Body.back())};
  CSourceMap Map;
  Map.HighSources = &Origins;
  const auto Text = Emit(&Map);
  EXPECT_EQ(Text, Emit());
  const auto Head = Text.find("if (finished)");
  const auto Exit = Text.find("break;");
  const auto Nested = Text.find("if (ready)");
  ASSERT_NE(Head, std::string::npos) << Text;
  ASSERT_NE(Nested, std::string::npos) << Text;
  EXPECT_LT(Head, Exit);
  EXPECT_LT(Exit, Nested);
  EXPECT_EQ(Text.find("continue;"), std::string::npos) << Text;
  EXPECT_EQ(Head - Text.rfind('\n', Head), Nested - Text.rfind('\n', Nested));
  ASSERT_EQ(Map.Anchors.size(), 1u);
  const auto &Span = Map.Anchors.front().Span;
  EXPECT_EQ(Text.find_first_not_of(" \t", Span.Begin), Head);

  // A continue still has work to skip if this is not the actual latch.
  F.Body.front().Body.back() = Work;
  F.Body.front().Body.push_back(Stop);
  const auto Interior = Emit();
  EXPECT_LT(Interior.find("continue;"), Interior.find("break;")) << Interior;
  // With no continue the exit must execute on either outcome.
  F.Body = {Loop, Done};
  F.Body.front().Body.front().Body.pop_back();
  const auto Both = Emit();
  EXPECT_LT(Both.find("if (ready)"), Both.find("break;")) << Both;
}

TEST(CSourcePresentation, DistinctJumpEdgesKeepTheirOwnCopies) {
  const auto Word = NdType::makeInt(8, false);
  HighFunc F;
  F.Entry = 0x4000;
  F.Name = "route";
  F.ReturnType = Word;
  F.Params = {{"ready", Word}, {"left", Word}, {"right", Word}};
  HighStmt Test, A, B, First, Second;
  Test.Kind = StmtKind::IfElse;
  Test.Cond = flowWord(0, 8, true);
  auto Yes = flowAssign(flowWord(12), flowWord(1, 8, true));
  auto No = flowAssign(flowWord(13), flowWord(2, 8, true));
  Yes.IsPhiCopy = true;
  Yes.Addr = 0x4020;
  No.Addr = 0x4030;
  A.Kind = B.Kind = StmtKind::Goto;
  First.Kind = Second.Kind = StmtKind::Return;
  First.Addr = A.GotoTarget = 0x4080;
  Second.Addr = B.GotoTarget = 0x4090;
  First.RetVal = flowWord(12);
  Second.RetVal = flowWord(13);
  Test.Body = {Yes, A};
  Test.ElseBody = {No, B};
  auto Emit = [&](CSourceMap *Map = nullptr) {
    CEmitterOptions Options;
    Options.SourceMap = Map;
    F.Body = {Test, First, Second};
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    EXPECT_TRUE(HighCEmitter().emit({F}, OS, Options));
    return Text;
  };
  HighSourceMap Origins = {observeHighStatement(F.Entry, {No.Addr, 0}, No)};
  CSourceMap Map;
  Map.HighSources = &Origins;
  const auto C = Emit(&Map);
  EXPECT_EQ(C, Emit());
  const auto Head = C.find("if (ready)");
  const auto Left = C.find(" = left;");
  const auto Right = C.find(" = right;");
  const auto Jump = C.find("goto L_4080;");
  const auto Other = C.find("goto L_4090;");
  ASSERT_NE(Other, std::string::npos) << C;
  EXPECT_LT(Head, Left) << C;
  EXPECT_LT(Left, Jump) << C;
  EXPECT_LT(Jump, Right) << C;
  EXPECT_LT(Right, Other) << C;
  EXPECT_EQ(C.find("else"), std::string::npos) << C;
  EXPECT_EQ(Head - C.rfind('\n', Head), Other - C.rfind('\n', Other)) << C;
  ASSERT_EQ(Map.Anchors.size(), 1u) << C;
  EXPECT_LE(Map.Anchors.back().Span.Begin, Right);
  EXPECT_LT(Right, Map.Anchors.back().Span.End);

  // If only one arm copies a value, guard the other jump.
  Test.ElseBody = {B};
  Second.RetVal = flowWord(2, 8, true);
  const auto Reverse = Emit();
  EXPECT_EQ(Reverse.find("else"), std::string::npos) << Reverse;
  EXPECT_LT(Reverse.find("goto L_4090;"), Reverse.find(" = left;")) << Reverse;
  EXPECT_LT(Reverse.find(" = left;"), Reverse.find("goto L_4080;")) << Reverse;
  Test.ElseBody = {No, B};
  Second.RetVal = flowWord(13);

  // An entry from the first edge is not a private pair of copies.
  Test.Body.back().GotoTarget = No.Addr;
  const auto Shared = Emit();
  EXPECT_LT(Shared.find("else"), Shared.find("L_4030:")) << Shared;
  EXPECT_LT(Shared.find("L_4030:"), Shared.find(" = right;")) << Shared;
}

TEST(CSourcePresentation, AResultCopyCanStayInsideTheShortExitGuard) {
  const auto Word = NdType::makeInt(8, false);
  HighFunc F;
  F.Entry = 0x4000;
  F.Name = "select_value";
  F.ReturnType = Word;
  F.Params = {{"done", Word}, {"ready", Word}, {"fallback", Word}};
  HighStmt Choose, Next, Work, Value, Result;
  Choose.Kind = Next.Kind = StmtKind::If;
  Choose.Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, flowWord(0, 8, true));
  Next.Cond = flowWord(1, 8, true);
  Work.Kind = StmtKind::Call;
  Work.CallExpr = HighExpr::makeCall("observe", 0x6000, {});
  Next.Body = {Work};
  Value.Kind = Result.Kind = StmtKind::Return;
  Value.RetVal = HighExpr::makeConst(7, 8);
  Choose.Body = {Next, Value};
  auto Copy = flowAssign(flowWord(12), flowWord(2, 8, true));
  Copy.Addr = 0x4040;
  Result.RetVal = flowWord(12);
  Result.Addr = 0x4044;
  F.Body = {Choose, Copy, Result};
  auto Emit = [&](CSourceMap *Map = nullptr) {
    CEmitterOptions Options;
    Options.SourceMap = Map;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    EXPECT_TRUE(HighCEmitter().emit({F}, OS, Options));
    return Text;
  };
  HighSourceMap Origins = {
      observeHighStatement(F.Entry, {Copy.Addr, 0}, Copy),
      observeHighStatement(F.Entry, {Result.Addr, 0}, Result)};
  CSourceMap Map;
  Map.HighSources = &Origins;
  const auto C = Emit(&Map);
  EXPECT_EQ(Emit(), C);
  const auto Head = C.find("if (done)");
  const auto Saved = C.find(" = fallback;");
  const auto Guarded = C.find("return ", Head);
  const auto Check = C.find("if (ready)");
  ASSERT_NE(Check, std::string::npos) << C;
  EXPECT_LT(Head, Saved) << C;
  EXPECT_LT(Saved, Guarded) << C;
  EXPECT_LT(Guarded, Check) << C;
  EXPECT_EQ(Head - C.rfind('\n', Head), Check - C.rfind('\n', Check)) << C;
  ASSERT_EQ(Map.Anchors.size(), 2u) << C;
  const auto &First = Map.Anchors[0].Span;
  const auto &Last = Map.Anchors[1].Span;
  EXPECT_LE(First.Begin, Saved);
  EXPECT_LT(Saved, First.End);
  EXPECT_EQ(C.find_first_not_of(" \t", Last.Begin), Guarded);

  // Without the other return the fallback must also run on success.
  F.Body.front().Body.pop_back();
  const auto Both = Emit();
  ASSERT_NE(Both.find(" = fallback;"), std::string::npos) << Both;
  EXPECT_LT(Both.find("observe();"), Both.find(" = fallback;")) << Both;
  // Another path can enter at the copy. Preserve that entry.
  HighStmt Jump;
  Jump.Kind = StmtKind::Goto;
  Jump.GotoTarget = Copy.Addr;
  F.Body = {Choose, Copy, Result};
  F.Body.front().Body.front().Body = {Jump};
  const auto Shared = Emit();
  EXPECT_LT(Shared.find("if (ready)"), Shared.find("L_4040:")) << Shared;
  EXPECT_LT(Shared.find("L_4040:"), Shared.find(" = fallback;")) << Shared;

  // Only a real child inherits the test's site. An unlocated sibling
  // is still a top-level return after it moves inside the new guard.
  Choose.Addr = 0x4050;
  Choose.Body.back().RetVal = HighExpr::makeBinop(
      NdOp::INT_ADD, flowWord(2, 8, true), HighExpr::makeUndef(8));
  Result.Addr = 0;
  Result.RetVal = HighExpr::makeBinop(NdOp::INT_ADD, flowWord(2, 8, true),
                                      HighExpr::makeUndef(8));
  F.Body = {Choose, Result};
  const auto Sites = Emit();
  auto Parent = Sites.find("no recovered semantics at 0x0 ");
  auto Inside = Sites.find("no recovered semantics at 0x4050 ");
  ASSERT_NE(Inside, std::string::npos) << Sites;
  EXPECT_LT(Parent, Sites.find("if (ready)")) << Sites;
  EXPECT_LT(Sites.find("if (ready)"), Inside) << Sites;
}

TEST(CSourcePresentation, ALeafReturnStaysWithItsGuardAndKeepsItsOwnSpan) {
  const auto Word = NdType::makeInt(8, false);
  HighFunc F;
  F.Entry = 0x7000;
  F.Name = "take";
  F.ReturnType = Word;
  F.Params = {{"ready", Word}, {"result", Word}};
  HighStmt Guard, Yes, No;
  Yes.Addr = 0x7004;
  Yes.Kind = No.Kind = StmtKind::Return;
  Yes.RetVal = flowWord(1, 8, true);
  No.RetVal = HighExpr::makeConst(0, 8);
  Guard.Kind = StmtKind::If;
  Guard.Cond = flowWord(0, 8, true);
  Guard.Body = {Yes};
  F.Body = {Guard, No};
  auto Emit = [&](CSourceMap *Map = nullptr) {
    CEmitterOptions Options;
    Options.SourceMap = Map;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    EXPECT_TRUE(HighCEmitter().emit({F}, OS, Options));
    return Text;
  };
  for (bool Wide : {false, true}) {
    const std::string Name = Wide ? std::string(96, 'x') : "result";
    F.Params[1].Name = Name;
    HighSourceMap Origins = {observeHighStatement(F.Entry, {Yes.Addr, 0}, Yes)};
    CSourceMap Map;
    Map.HighSources = &Origins;
    const auto C = Emit(&Map);
    EXPECT_EQ(Emit(), C);
    const std::string Ret = "return " + Name + ";";
    EXPECT_NE(
        C.find(Wide ? "if (ready) {\n        " + Ret : "if (ready) " + Ret),
        std::string::npos)
        << C;
    ASSERT_EQ(Map.Anchors.size(), 1u) << C;
    const auto &Span = Map.Anchors.front().Span;
    EXPECT_EQ(Span.Begin, C.find(Ret)) << C;
    EXPECT_GE(Span.End, Span.Begin + Ret.size());
  }
  F.Params[1].Name = "result";
  F.Body.front().Body.front().RetVal = HighExpr::makeUndef(8);
  const auto Unknown = Emit();
  EXPECT_NE(Unknown.find("if (ready) {"), std::string::npos) << Unknown;
  EXPECT_NE(Unknown.find("__builtin_trap()"), std::string::npos) << Unknown;
  F.Body.front().Body.front() = Yes;
  HighStmt Before;
  Before.Kind = StmtKind::Call;
  Before.CallExpr = HighExpr::makeCall("observe", 0x9000, {});
  F.Body.front().Body.insert(F.Body.front().Body.begin(), Before);
  const auto Busy = Emit();
  EXPECT_NE(Busy.find("if (ready) {"), std::string::npos) << Busy;
  EXPECT_LT(Busy.find("observe(", Busy.find("if (ready)")),
            Busy.find("return result;"))
      << Busy;
}

TEST(CSourcePresentation, ShortLoopTransfersKeepTheirOwnSourceSpans) {
  const auto Word = NdType::makeInt(8, false);
  HighFunc F;
  F.Name = "feed";
  F.Entry = 0x1000;
  F.ReturnType = Word;
  F.Params = {{"finished", Word}, {"skip", Word}};
  HighStmt Loop, IfDone, IfSkip, Work, Again, Stop, Done;
  Loop.Kind = StmtKind::For;
  IfDone.Kind = IfSkip.Kind = StmtKind::If;
  IfDone.Cond = flowWord(0, 8, true);
  IfSkip.Cond = flowWord(1, 8, true);
  Again.Kind = StmtKind::Continue;
  Stop.Kind = StmtKind::Break;
  Stop.Addr = 0x1020;
  IfDone.Body = {Stop};
  IfSkip.Body = {Again};
  Work.Kind = StmtKind::Call;
  Work.CallExpr = HighExpr::makeCall("observe", 0x3000, {});
  Done.Kind = StmtKind::Return;
  Done.RetVal = HighExpr::makeConst(8, 8);
  Loop.Body = {IfDone, IfSkip, Work};
  F.Body = {Loop, Done};
  auto Emit = [&](CSourceMap *Map = nullptr) {
    CEmitterOptions Options;
    Options.SourceMap = Map;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    EXPECT_TRUE(HighCEmitter().emit({F}, OS, Options));
    return Text;
  };
  HighSourceMap Origins = {observeHighStatement(F.Entry, {Stop.Addr, 0}, Stop)};
  CSourceMap Map;
  Map.HighSources = &Origins;
  const auto Text = Emit(&Map);
  EXPECT_EQ(Emit(), Text);
  EXPECT_NE(Text.find("if (finished) break;"), std::string::npos) << Text;
  EXPECT_NE(Text.find("if (skip) continue;"), std::string::npos) << Text;
  ASSERT_EQ(Map.Anchors.size(), 1u);
  const auto &Span = Map.Anchors.front().Span;
  EXPECT_EQ(Span.Begin, Text.find("break;"));
  EXPECT_GE(Span.End, Span.Begin + 6);

  const std::string LongName(96, 'x');
  F.Params.front().Name = LongName;
  const auto Wide = Emit();
  EXPECT_NE(Wide.find("if (" + LongName + ") {"), std::string::npos) << Wide;
  EXPECT_NE(Wide.find("if (skip) continue;"), std::string::npos) << Wide;
  F.Params.front().Name = "finished";

  // Do not lose an assignment, call or a distinct entry on that edge.
  F.Body.front().Body.front().Body = {Work, Stop};
  const auto Busy = Emit();
  EXPECT_NE(Busy.find("if (finished) {"), std::string::npos) << Busy;
  EXPECT_LT(Busy.find("observe(", Busy.find("if (finished)")),
            Busy.find("break;"))
      << Busy;
}

TEST(CSourcePresentation, NumericAliasesWrapWithoutCrossingTheirArm) {
  const auto Word = NdType::makeInt(8, false);
  HighFunc F;
  F.Entry = 0x1000;
  F.Name = "select";
  F.ReturnType = Word;
  F.Params = {{"key", Word}};
  HighStmt Switch, First, Other;
  Switch.Kind = StmtKind::Switch;
  Switch.SwitchExpr = flowWord(0, 8, true);
  First.Kind = Other.Kind = StmtKind::Return;
  First.Addr = 0x1004;
  First.RetVal = HighExpr::makeConst(7, 8);
  Other.RetVal = HighExpr::makeConst(3, 8);
  for (unsigned I = 1; I < 24; ++I)
    Switch.Cases.push_back({I, {}, true});
  Switch.Cases.push_back({24, {First}});
  Switch.Cases.push_back({25, {Other}});
  Switch.DefaultBody = {Other};
  F.Body = {Switch};
  HighSourceMap Sources = {
      observeHighStatement(F.Entry, {First.Addr, 0}, First)};
  CSourceMap Map;
  Map.HighSources = &Sources;
  for (bool Record : {false, true}) {
    SCOPED_TRACE(Record);
    CEmitterOptions Options;
    Options.SourceMap = Record ? &Map : nullptr;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    ASSERT_TRUE(HighCEmitter().emit({F}, OS, Options));
    llvm::StringRef Lines(Text);
    EXPECT_EQ(Lines.count("case "), 25u) << Text;
    EXPECT_NE(Text.find("case 1: case 2:"), std::string::npos) << Text;
    EXPECT_LT(Text.find("return 7;"), Text.find("case 0x19:")) << Text;
    EXPECT_NE(Text.find("case 0x18:\n"), std::string::npos) << Text;
    EXPECT_NE(Text.find("case 0x19:\n"), std::string::npos) << Text;
    if (Record) {
      ASSERT_EQ(Map.Anchors.size(), 1u);
      const auto &Span = Map.Anchors.front().Span;
      ASSERT_LT(Span.Begin, Span.End);
      ASSERT_LE(Span.End, Text.find("case 0x19:"));
      EXPECT_EQ(llvm::StringRef(Text).slice(Span.Begin, Span.End).trim(),
                "return 7;");
    }
    while (!Lines.empty()) {
      auto [Line, Rest] = Lines.split('\n');
      if (Line.contains("case "))
        EXPECT_LE(Line.size(), 100u) << Line.str();
      Lines = Rest;
    }
  }
}

TEST(CSourcePresentation, NamedCasesStaySeparateFromNumericAliases) {
  const auto Word = NdType::makeInt(4, false);
  const auto Mode = NdType::makeNamedRecord("Mode", 4);
  Mode->IsEnum = true;
  Mode->FieldDisplayNames = {"Strict"};
  Mode->FieldDisplayOffsets = {3};
  HighFunc F;
  F.Entry = 0x1000;
  F.Name = "by_mode";
  F.ReturnType = Word;
  F.Params = {{"mode", Mode}};
  HighStmt Switch, Done;
  Switch.Kind = StmtKind::Switch;
  Switch.SwitchExpr = flowWord(0, 4, true);
  Switch.SwitchExpr->Type = Mode;
  Done.Kind = StmtKind::Return;
  Done.RetVal = HighExpr::makeConst(1, 4);
  Switch.Cases = {
      {1, {}, true}, {2, {}, true}, {3, {}, true}, {4, {}, true}, {5, {Done}}};
  F.Body = {Switch, Done};
  std::string Text;
  llvm::raw_string_ostream OS(Text);
  ASSERT_TRUE(HighCEmitter().emit({F}, OS));
  EXPECT_NE(Text.find("case 1: case 2:\n"), std::string::npos) << Text;
  EXPECT_NE(Text.find("case Strict:\n"), std::string::npos) << Text;
  EXPECT_NE(Text.find("case 4: case 5:\n"), std::string::npos) << Text;
}

TEST(CSourcePresentation, OnlyTheFallthroughArmPublishesItsCopies) {
  const auto Word = NdType::makeInt(8, false);
  HighFunc F;
  F.Entry = 0x1000;
  F.Name = "take";
  F.ReturnType = Word;
  F.Params = {{"ready", Word}, {"value", Word}};
  HighStmt Choose, Yes, Done;
  Choose.Kind = StmtKind::IfElse;
  Choose.Cond = flowWord(0, 8, true);
  Yes.Addr = 0x1004;
  Yes.Kind = Done.Kind = StmtKind::Return;
  Yes.RetVal = HighExpr::makeConst(7, 8);
  auto Copy = flowAssign(flowWord(2), flowWord(1, 8, true));
  Copy.Addr = 0x1008;
  Done.RetVal = flowWord(2);
  Choose.Body = {Yes};
  Choose.ElseBody = {Copy};
  HighSourceMap Origins = {observeHighStatement(F.Entry, {Yes.Addr, 0}, Yes),
                           observeHighStatement(F.Entry, {Copy.Addr, 0}, Copy)};
  auto Emit = [&](CSourceMap *Map = nullptr) {
    CEmitterOptions Options;
    Options.SourceMap = Map;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    EXPECT_TRUE(HighCEmitter().emit({F}, OS, Options));
    return Text;
  };
  for (bool Reverse : {false, true}) {
    SCOPED_TRACE(Reverse);
    F.Body = {Choose, Done};
    if (Reverse) {
      F.Body.front().Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, Choose.Cond);
      F.Body.front().Body.swap(F.Body.front().ElseBody);
    }
    CSourceMap Map;
    Map.HighSources = &Origins;
    const auto Text = Emit(&Map);
    EXPECT_EQ(Text, Emit());
    const auto Guard = Text.find("if (ready) return 7;");
    const auto Set = Text.find(" = value;", Guard);
    ASSERT_NE(Guard, std::string::npos) << Text;
    ASSERT_NE(Set, std::string::npos) << Text;
    EXPECT_EQ(Text.find("else"), std::string::npos) << Text;
    EXPECT_GT(Text.rfind("return "), Set);
    ASSERT_EQ(Map.Anchors.size(), 2u) << Text;
    const auto &Exit = Map.Anchors[0].Span;
    const auto &Write = Map.Anchors[1].Span;
    EXPECT_EQ(Exit.Begin, Text.find("return 7;"));
    EXPECT_LE(Exit.End, Write.Begin);
    EXPECT_LE(Write.Begin, Set);
    EXPECT_GT(Write.End, Set);
  }
  // Work before the return still belongs to that branch, not the
  // fallthrough. It cannot be part of a one-line return.
  HighStmt Before;
  Before.Kind = StmtKind::Call;
  Before.CallExpr = HighExpr::makeCall("observe", 0x3000, {});
  Choose.Body = {Before, Yes};
  F.Body = {Choose, Done};
  const auto Together = Emit();
  EXPECT_EQ(Together.find("if (ready) return 7;"), std::string::npos);
  const auto At = Together.find("if (ready) {");
  ASSERT_NE(At, std::string::npos) << Together;
  EXPECT_LT(Together.find("observe(", At), Together.find("return 7;", At));
  EXPECT_LT(Together.find("return 7;", At), Together.find(" = value;", At));
}

TEST(CSourcePresentation, ALocalExitKeepsItsOwnWorkBeforeTheReturn) {
  const auto Word = NdType::makeInt(8, false);
  HighFunc F;
  F.Entry = 0x1000;
  F.Name = "choose";
  F.ReturnType = Word;
  F.Params = {{"failed", Word}, {"report", Word}, {"ready", Word}};
  auto Call = [](const char *Name, va_t Addr) {
    HighStmt S;
    S.Kind = StmtKind::Call;
    S.CallExpr = HighExpr::makeCall(Name, Addr, {});
    return S;
  };
  HighStmt Branch, Check, Stop, Done;
  Branch.Kind = StmtKind::IfElse;
  Branch.Cond = flowWord(0, 8, true);
  Check.Kind = StmtKind::If;
  Check.Cond = flowWord(1, 8, true);
  Check.Body = {Call("warn", 0x3000)};
  Stop.Kind = Done.Kind = StmtKind::Return;
  Stop.RetVal = HighExpr::makeConst(3, 8);
  Done.RetVal = HighExpr::makeConst(8, 8);
  auto Next = Check;
  Next.Addr = 0x1020;
  Next.Cond = flowWord(2, 8, true);
  Next.Body = {Call("commit", 0x3010)};
  Branch.Body = {Check, Call("cancel", 0x3020), Stop};
  Branch.ElseBody = {Call("begin_work", 0x3030), Call("prepare", 0x3040), Next,
                     Call("finish", 0x3050)};
  HighSourceMap Origins = {observeHighStatement(F.Entry, {Next.Addr, 0}, Next)};
  auto Emit = [&](CSourceMap *Map = nullptr) {
    CEmitterOptions Options;
    Options.SourceMap = Map;
    std::string C;
    llvm::raw_string_ostream OS(C);
    EXPECT_TRUE(HighCEmitter().emit({F}, OS, Options));
    return C;
  };
  for (bool Reverse : {false, true}) {
    SCOPED_TRACE(Reverse);
    F.Body = {Branch, Done};
    if (Reverse) {
      F.Body.front().Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, Branch.Cond);
      F.Body.front().Body.swap(F.Body.front().ElseBody);
    }
    CSourceMap Map;
    Map.HighSources = &Origins;
    const auto Text = Emit(&Map);
    EXPECT_EQ(Text, Emit());
    const auto Guard = Text.find("\n    if (failed)");
    ASSERT_NE(Guard, std::string::npos) << Text;
    const llvm::StringRef Body = llvm::StringRef(Text).drop_front(Guard);
    EXPECT_TRUE(Body.contains("\n        if (report)")) << Text;
    EXPECT_EQ(Body.count("cancel("), 1u);
    EXPECT_EQ(Body.count("warn("), 1u);
    EXPECT_EQ(Body.count("begin_work("), 1u);
    EXPECT_LT(Body.find("warn("), Body.find("cancel("));
    EXPECT_LT(Body.find("cancel("), Body.find("return 3"));
    EXPECT_LT(Body.find("return 3"), Body.find("\n    begin_work("));
    EXPECT_LT(Body.find("\n    begin_work("), Body.find("\n    if (ready)"));
    EXPECT_LT(Body.find("\n    if (ready)"), Body.find("commit("));
    EXPECT_LT(Body.find("commit("), Body.find("finish("));
    EXPECT_LT(Body.find("finish("), Body.find("return 8"));
    EXPECT_FALSE(Body.contains("else")) << Text;
    ASSERT_EQ(Map.Anchors.size(), 1u);
    const auto &Span = Map.Anchors.front().Span;
    const auto At = Text.find("if (ready)");
    EXPECT_EQ(Text.find_first_not_of(" \t", Span.Begin), At);
    EXPECT_GT(Span.End, At);
  }

  // The condition on the local path also contributes work. Do not
  // turn an equally large arm into a guard just because it ends first.
  Branch.Body.front().Body.push_back(Call("record", 0x3060));
  F.Body = {Branch, Done};
  EXPECT_NE(Emit().find("} else {"), std::string::npos);
  Branch.Body.pop_back();
  F.Body = {Branch, Done};
  EXPECT_NE(Emit().find("} else {"), std::string::npos);
}

TEST(CSourcePresentation, AShortExitGuardsTheNestedWorkButNotAnElseIf) {
  const auto Word = NdType::makeInt(8, false);
  HighFunc F;
  F.Name = "guard";
  F.Entry = 0x1000;
  F.ReturnType = Word;
  F.Params = {{"failed", Word}, {"ready", Word}, {"skip", Word}};
  HighStmt Choose, Next, Work, Stop, Done;
  Choose.Kind = StmtKind::IfElse;
  Choose.Cond = flowWord(0, 8, true);
  Next.Kind = StmtKind::If;
  Next.Cond = flowWord(1, 8, true);
  Next.Addr = 0x1020;
  Work.Kind = StmtKind::Call;
  Work.CallExpr = HighExpr::makeCall("observe", 0x3000, {});
  Next.Body = {Work};
  Stop.Kind = Done.Kind = StmtKind::Return;
  Stop.RetVal = HighExpr::makeConst(3, 8);
  Done.RetVal = HighExpr::makeConst(8, 8);
  Choose.Body = {Stop};
  Choose.ElseBody = {Work, Next};
  HighSourceMap Origins = {observeHighStatement(F.Entry, {Next.Addr, 0}, Next)};
  auto Emit = [&](CSourceMap *Map = nullptr) {
    CEmitterOptions Options;
    Options.SourceMap = Map;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    EXPECT_TRUE(HighCEmitter().emit({F}, OS, Options));
    return Text;
  };
  for (bool Reverse : {false, true}) {
    SCOPED_TRACE(Reverse);
    F.Body = {Choose, Done};
    if (Reverse) {
      F.Body.front().Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, Choose.Cond);
      F.Body.front().Body.swap(F.Body.front().ElseBody);
    }
    CSourceMap Map;
    Map.HighSources = &Origins;
    const auto Text = Emit(&Map);
    EXPECT_EQ(Text, Emit());
    EXPECT_EQ(Text.find("else"), std::string::npos) << Text;
    const auto Guard = Text.find("if (failed)");
    const auto Nested = Text.find("if (ready)");
    ASSERT_NE(Guard, std::string::npos) << Text;
    ASSERT_NE(Nested, std::string::npos) << Text;
    const auto Exit = Text.find("return 3", Guard);
    const auto Call = Text.find("observe(", Guard);
    EXPECT_LT(Exit, Call);
    EXPECT_LT(Call, Nested);
    EXPECT_EQ(Guard - Text.rfind('\n', Guard),
              Nested - Text.rfind('\n', Nested));
    ASSERT_EQ(Map.Anchors.size(), 1u);
    const auto &Span = Map.Anchors.front().Span;
    EXPECT_EQ(Text.find_first_not_of(" \t", Span.Begin), Nested);
    EXPECT_GT(Span.End, Nested);
  }

  // Keep the write and the jump on the failure edge. The common return
  // still has a label, and the nested test is not part of that edge.
  HighStmt Jump;
  Jump.Kind = StmtKind::Goto;
  Jump.GotoTarget = Done.Addr = 0x1040;
  HighStmt Store;
  Store.Kind = StmtKind::Store;
  Store.StoreAddr = flowWord(2, 8, true);
  Store.StoreVal = HighExpr::makeConst(5, 8);
  F.Body = {Choose, Done};
  F.Body.front().Body = {Store, Jump};
  const auto Joined = Emit();
  const auto Go = Joined.find("goto L_1040;");
  ASSERT_NE(Go, std::string::npos) << Joined;
  EXPECT_LT(Joined.find(" = 5;"), Go) << Joined;
  EXPECT_LT(Go, Joined.find("if (ready)")) << Joined;
  EXPECT_LT(Joined.find("if (ready)"), Joined.find("L_1040:")) << Joined;
  EXPECT_EQ(Joined.find("else"), std::string::npos) << Joined;

  // The two writes and jump have the same cost as the two calls
  // and nested test, even though only two statements own that work.
  HighStmt Second = Store;
  Second.StoreAddr = flowWord(1, 8, true);
  Second.StoreVal = HighExpr::makeConst(6, 8);
  F.Body.front().Body = {Store, Second, Jump};
  const auto Copies = Emit();
  const auto FirstWrite = Copies.find(" = 5;");
  const auto SecondWrite = Copies.find(" = 6;");
  const auto End = Copies.find("goto L_1040;");
  EXPECT_LT(FirstWrite, SecondWrite) << Copies;
  EXPECT_LT(SecondWrite, End) << Copies;
  EXPECT_LT(End, Copies.find("if (ready)")) << Copies;
  EXPECT_EQ(Copies.find("else"), std::string::npos) << Copies;

  // Joining a lone test costs no indentation. Keep the else-if
  // unless splitting it lets the inner choice release more work.
  HighStmt Child = Next;
  Child.Body = {Work, Work};
  F.Body.front().ElseBody = {Child};
  const auto Chain = Emit();
  EXPECT_NE(Chain.find("} else if (ready)"), std::string::npos) << Chain;

  Child.Kind = StmtKind::IfElse;
  Child.Body = {Stop};
  HighStmt Deep = Next;
  Deep.Addr = 0x1024;
  Deep.Cond = flowWord(2, 8, true);
  Child.ElseBody = {Work, Deep};
  F.Body.front().ElseBody = {Child};
  const auto Released = Emit();
  EXPECT_EQ(Released.find("else"), std::string::npos) << Released;
  EXPECT_LT(Released.find("goto L_1040;"), Released.find("if (ready)"))
      << Released;
  EXPECT_LT(Released.find("if (ready)"), Released.find("return 3")) << Released;
  EXPECT_LT(Released.find("return 3"), Released.find("if (skip)")) << Released;
  EXPECT_NE(Released.find("if (skip)"), std::string::npos) << Released;

  // An unbraced else-if cannot release its continuation into the parent.
  HighStmt Outer;
  Outer.Kind = StmtKind::IfElse;
  Outer.Cond = flowWord(2, 8, true);
  Outer.Body = {Work};
  Outer.ElseBody = {Choose};
  F.Body = {Outer, Done};
  const auto Text = Emit();
  const auto Inner = Text.find("} else if (failed)");
  ASSERT_NE(Inner, std::string::npos) << Text;
  EXPECT_LT(Text.find("} else {", Inner), Text.find("if (ready)", Inner))
      << Text;
}

TEST(CSourcePresentation, PairedGuardsKeepBothTestsOnTheHeader) {
  HighFunc F;
  F.Name = "paired";
  F.Entry = 0x1000;
  F.ReturnType = NdType::makeVoid();
  F.Params = {{"first", NdType::makeInt(8, false)},
              {"second", NdType::makeInt(8, false)}};
  HighStmt Outer, Inner, Call;
  Outer.Kind = Inner.Kind = StmtKind::If;
  Outer.Addr = 0x1004;
  Inner.Addr = 0x1008;
  Outer.Cond = flowWord(0, 8, true);
  Inner.Cond = flowWord(1, 8, true);
  Call.Kind = StmtKind::Call;
  Call.Addr = 0x100c;
  Call.CallExpr = HighExpr::makeCall("observe", 0x3000, {});
  Inner.Body = {Call};
  Outer.Body = {Inner};
  F.Body = {Outer};
  F.Body.emplace_back().Kind = StmtKind::Return;
  auto Emit = [&](CSourceMap *Map = nullptr) {
    CEmitterOptions Options;
    Options.SourceMap = Map;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    EXPECT_TRUE(HighCEmitter().emit({F}, OS, Options));
    return Text;
  };
  const auto Text = Emit();
  HighSourceMap Origins = {
      observeHighStatement(F.Entry, {Inner.Addr, 0}, Inner)};
  CSourceMap Map;
  Map.HighSources = &Origins;
  EXPECT_EQ(Text, Emit(&Map));
  const auto Line = Text.find("if (first && second)");
  ASSERT_NE(Line, std::string::npos) << Text;
  ASSERT_EQ(Map.Anchors.size(), 1u);
  EXPECT_EQ(Map.Anchors.front().Span.Begin, Text.find("second", Line));
  ASSERT_EQ(Map.Anchors.front().Occurrences.size(), 1u);
  EXPECT_EQ(Map.Anchors.front().Occurrences.front().Address, Inner.Addr);

  // Two named operands are just as short as a comparison with a literal.
  Inner.Cond = HighExpr::makeBinop(NdOp::INT_LESS, flowWord(1, 8, true),
                                   flowWord(0, 8, true));
  F.Body.front().Body.front() = Inner;
  HighSourceMap Names = {observeHighStatement(F.Entry, {Inner.Addr, 0}, Inner)};
  CSourceMap NewMap;
  NewMap.HighSources = &Names;
  const auto Compare = Emit(&NewMap);
  EXPECT_EQ(Compare, Emit());
  const auto Join = Compare.find("if (first && ");
  ASSERT_NE(Join, std::string::npos) << Compare;
  ASSERT_EQ(NewMap.Anchors.size(), 1u);
  EXPECT_EQ(NewMap.Anchors.front().Span.Begin,
            Join + llvm::StringRef("if (first && ").size());
  EXPECT_LT(Compare.find("second", Join), Compare.find('{', Join)) << Compare;

  // Either test may bypass the action on its true edge. Keep
  // the original order and the span of the short-circuited test.
  for (bool SkipFirst : {false, true}) {
    for (bool SkipSecond : {false, true}) {
      auto Next = Outer.Body.front();
      Next.Kind = StmtKind::IfElse;
      if (SkipSecond)
        Next.ElseBody.swap(Next.Body);
      auto Choice = Outer;
      Choice.Kind = StmtKind::IfElse;
      Choice.Body = {Next};
      if (SkipFirst)
        Choice.ElseBody.swap(Choice.Body);
      F.Body.front() = Choice;
      HighSourceMap Tests = {
          observeHighStatement(F.Entry, {Next.Addr, 0}, Next)};
      CSourceMap Locations;
      Locations.HighSources = &Tests;
      const auto Code = Emit(&Locations);
      EXPECT_EQ(Code, Emit());
      const auto Start = Code.find("if (");
      const auto And = Code.find(" && ", Start);
      const auto End = Code.find(") {", And);
      ASSERT_NE(End, std::string::npos) << Code;
      EXPECT_LT(Code.find("first", Start), And);
      EXPECT_LT(Code.find("second", And), End);
      EXPECT_EQ(Code.find('!', Start) < And, SkipFirst);
      EXPECT_EQ(Code.find('!', And) < End, SkipSecond);
      EXPECT_NE(Code.find("observe(", End), std::string::npos);
      EXPECT_EQ(Code.find("if (", Start + 1), std::string::npos) << Code;
      ASSERT_EQ(Locations.Anchors.size(), 1u);
      EXPECT_EQ(Locations.Anchors.front().Span.Begin, And + 4);
      ASSERT_EQ(Locations.Anchors.front().Occurrences.size(), 1u);
      EXPECT_EQ(Locations.Anchors.front().Occurrences.front().Address,
                Next.Addr);
    }
  }

  // If the inner true and false edges both do work, neither is
  // a bypass, even if the outer test has an empty true arm.
  auto Both = Outer.Body.front();
  Both.Kind = StmtKind::IfElse;
  Both.ElseBody = {Call};
  Both.ElseBody.front().CallExpr = HighExpr::makeCall("other", 0x4000, {});
  F.Body.front() = Outer;
  F.Body.front().Kind = StmtKind::IfElse;
  F.Body.front().Body.clear();
  F.Body.front().ElseBody = {Both};
  const auto Split = Emit();
  EXPECT_EQ(Split.find(" && "), std::string::npos) << Split;
  EXPECT_NE(Split.find("observe("), std::string::npos);
  EXPECT_NE(Split.find("other("), std::string::npos);
  F.Body.front() = Outer;
  F.Body.front().Body.front() = Inner;
  // Both a real action and a jump into the second test require a new line.
  F.Body.front().Body.insert(F.Body.front().Body.begin(), Call);
  EXPECT_EQ(Emit().find(" && "), std::string::npos);
  F.Body.front() = Outer;
  HighStmt Jump;
  Jump.Kind = StmtKind::Goto;
  Jump.GotoTarget = Inner.Addr;
  F.Body.insert(F.Body.begin(), Jump);
  const auto Entered = Emit();
  EXPECT_EQ(Entered.find(" && "), std::string::npos) << Entered;
  EXPECT_NE(Entered.find("L_1008:"), std::string::npos) << Entered;
}

TEST(CSourcePresentation, ElseIfKeepsTheSecondTestOnItsOwnPath) {
  HighFunc F;
  F.Name = "decisions";
  F.Entry = 0x1000;
  F.ReturnType = NdType::makeVoid();
  F.Params = {{"first", NdType::makeInt(8, false)},
              {"second", NdType::makeInt(8, false)}};
  auto Call = [](unsigned Id) {
    HighStmt S;
    S.Kind = StmtKind::Call;
    S.Addr = 0x1020 + Id * 4;
    S.CallExpr =
        HighExpr::makeCall("observe", 0x3000, {HighExpr::makeConst(Id, 8)});
    return S;
  };
  HighStmt A, B;
  A.Kind = B.Kind = StmtKind::IfElse;
  A.Cond = flowWord(0, 8, true);
  B.Cond = flowWord(1, 8, true);
  A.Addr = 0x1004;
  B.Addr = 0x1010;
  A.Body = {Call(1)};
  B.Body = {Call(2)};
  B.ElseBody = {Call(3)};
  A.ElseBody = {B};
  F.Body = {A, Call(4)};
  F.Body.emplace_back().Kind = StmtKind::Return;
  auto Emit = [&](CSourceMap *Map = nullptr) {
    CEmitterOptions Options;
    Options.SourceMap = Map;
    std::string Text;
    llvm::raw_string_ostream OS(Text);
    EXPECT_TRUE(HighCEmitter().emit({F}, OS, Options));
    return Text;
  };
  HighSourceMap Origins = {observeHighStatement(F.Entry, {B.Addr, 0}, B)};
  for (bool Reversed : {false, true}) {
    SCOPED_TRACE(Reversed);
    F.Body.front() = A;
    if (Reversed) {
      F.Body.front().Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, A.Cond);
      F.Body.front().Body.swap(F.Body.front().ElseBody);
    }
    const auto Text = Emit();
    EXPECT_NE(Text.find("if (first)"), std::string::npos) << Text;
    CSourceMap Map;
    Map.HighSources = &Origins;
    EXPECT_EQ(Text, Emit(&Map));
    const auto Joined = Text.find("} else if (");
    ASSERT_NE(Joined, std::string::npos) << Text;
    ASSERT_EQ(Map.Anchors.size(), 1u);
    const auto &Anchor = Map.Anchors.front();
    ASSERT_EQ(Anchor.Occurrences.size(), 1u);
    EXPECT_EQ(Anchor.Occurrences.front().Address, B.Addr);
    EXPECT_EQ(Anchor.Span.Begin, Joined + llvm::StringRef("} else ").size());
    EXPECT_TRUE(llvm::StringRef(Text)
                    .slice(Anchor.Span.Begin, Anchor.Span.End)
                    .starts_with("if ("));
  }
  F.Body.front() = A;
  // Neither a real preceding operation nor a label can be moved to the
  // end of an if line. A direct jump must still enter the second test.
  F.Body.front().ElseBody.insert(F.Body.front().ElseBody.begin(), Call(5));
  EXPECT_EQ(Emit().find("} else if ("), std::string::npos);
  F.Body.front() = A;
  HighStmt Jump;
  Jump.Kind = StmtKind::Goto;
  Jump.GotoTarget = B.Addr;
  F.Body.front().Body.push_back(Jump);
  CSourceMap EnteredMap;
  EnteredMap.HighSources = &Origins;
  const auto Entered = Emit(&EnteredMap);
  EXPECT_NE(Entered.find("L_1010:"), std::string::npos) << Entered;
  EXPECT_EQ(Entered.find("} else if ("), std::string::npos) << Entered;
}

TEST(CSourcePresentation, AtomicRetryTestsOnlyTheOriginalExpectedWord) {
  const auto Word = NdType::makeInt(8, false);
  const auto Pointer = NdType::makePtr(Word);
  // A strong CAS compares all bits with the expected word. Never use its
  // success bit if the program tests its result against some other value.
  for (bool Same : {false, true}) {
    for (bool Equal : {false, true}) {
      SCOPED_TRACE(Same);
      SCOPED_TRACE(Equal);
      HighFunc F;
      F.Name = "attempt";
      F.Entry = 0x1000;
      F.ReturnType = Word;
      F.Params = {{"arg0", Pointer}, {"arg1", Word}};
      auto Address = flowWord(0, 8, true);
      Address->Type = Pointer;
      F.Body.push_back(flowAssign(flowWord(4), flowWord(1, 8, true)));
      auto CAS =
          HighExpr::makeBinop(NdOp::ATOMIC_CMPXCHG, Address, flowWord(4));
      CAS->Operands.push_back(HighExpr::makeConst(0, 8));
      CAS->MemoryOrdering = NdMemoryOrdering::AcquireRelease;
      CAS->Type = Word;
      auto Return = [&](uint64_t Value) {
        HighStmt S;
        S.Kind = StmtKind::Return;
        S.RetVal = HighExpr::makeConst(Value, 8);
        return S;
      };
      HighStmt Test;
      Test.Kind = StmtKind::If;
      Test.Cond =
          HighExpr::makeBinop(Equal ? NdOp::INT_EQUAL : NdOp::INT_NOTEQUAL, CAS,
                              Same ? flowWord(4) : HighExpr::makeConst(42, 8));
      Test.Body = {Return(1)};
      F.Body.push_back(Test);
      F.Body.push_back(Return(0));

      std::string Text;
      llvm::raw_string_ostream Out(Text);
      ASSERT_TRUE(HighCEmitter().emit({F}, Out, {}));
      EXPECT_EQ(llvm::StringRef(Text).count("__atomic_compare_exchange_n("), 1u)
          << Text;
      EXPECT_NE(Text.find("__ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE"),
                std::string::npos)
          << Text;
      EXPECT_EQ(Text.find("neverd_expected") == std::string::npos, Same)
          << Text;
      if (Same)
        EXPECT_NE(Text.find(Equal ? "if (__atomic_compare_exchange_n("
                                  : "if (!__atomic_compare_exchange_n("),
                  std::string::npos)
            << Text;
      Text += "\n#define SAME " + std::to_string(Same);
      Text += "\n#define EQUAL " + std::to_string(Equal);
      source_call_execution_test::compileAndRun(Text + R"(
int main(void) {
  uint64_t words[] = {0, 42, 0x100, 0x10000002aULL, UINT64_MAX};
  for (unsigned i = 0; i < 5; ++i)
    for (unsigned j = 0; j < 5; ++j) {
      uint64_t value = words[i], expected = words[j];
      int match = value == (SAME ? expected : 42);
      if (attempt(&value, expected) != (match == EQUAL)) return 1;
      if (value != (words[i] == expected ? 0 : words[i])) return 2;
    }
  return 0;
}
)");
    }
  }
}

static void checkArgumentFlow(
    HighFunc Function, llvm::StringRef IR,
    llvm::function_ref<void(llvm::StringRef, llvm::StringRef)> Check,
    WindowsCallDebug *Debug = nullptr, llvm::ArrayRef<HighFunc> Wrappers = {}) {
  Function.Entry = 0x1000;
  Function.Name = "render";
  Function.ReturnType = NdType::makeVoid();
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits64;
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  Options.Image = &Image;
  Options.EmitComments = false;
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(
      ("target datalayout = \"e-p:64:64\"\n" + IR).str(), Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  if (Debug)
    rewrite_source::setOriginalVA(*Module->getFunction(Debug->FS.Name), 0x3000);
  std::vector<HighFunc> Functions{Function};
  Functions.insert(Functions.end(), Wrappers.begin(), Wrappers.end());
  for (bool LLVM : {false, true}) {
    SCOPED_TRACE(LLVM);
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(LLVM ? LLVMCEmitter().emit(*Module, Out, Options, Debug, &Image)
                     : HighCEmitter().emit(Functions, Out, Options, Debug));
    SCOPED_TRACE(Source);
    const auto Start = Source.rfind("render(");
    ASSERT_NE(Start, std::string::npos);
    Check(Source, llvm::StringRef(Source).drop_front(Start).rsplit('}').first);
  }
}
} // namespace

namespace {
HighStmt flowIf(ExprPtr Condition) {
  HighStmt Hit;
  Hit.Kind = StmtKind::Call;
  Hit.CallExpr = HighExpr::makeCall("hit", 0x4000, {});
  HighStmt S;
  S.Kind = StmtKind::IfElse;
  S.Cond = Condition;
  S.Body = {Hit};
  return S;
}
} // namespace

TEST(CSourcePresentation, WindowsChoiceTestsAndSwitchFollowTheLocal) {
  HighFunc F;
  F.Params = {{"arg0", NdType::makeInt(4, false)}};
  const auto Zero = HighExpr::makeConst(0, 4);
  HighStmt Call;
  Call.Kind = StmtKind::Call;
  Call.CallExpr =
      HighExpr::makeCall("ExAllocatePoolWithTag", 0x3000,
                         {flowWord(2, 4), HighExpr::makeConst(64, 8), Zero});
  HighStmt Switch;
  Switch.Kind = StmtKind::Switch;
  // The jump table can read a saved register through a same-width view.
  Switch.SwitchExpr = HighExpr::makeBinop(NdOp::SUBBYTES, flowWord(3, 4), Zero);
  Switch.Cases = {{0, {}, true}, {512, {Call}}, {12345, {}}};
  F.Body = {
      flowAssign(flowWord(2, 4), flowWord(0, 4, true)),
      flowAssign(flowWord(3, 4), flowWord(2, 4)),
      flowIf(HighExpr::makeBinop(NdOp::INT_LESS, HighExpr::makeConst(12345, 4),
                                 Switch.SwitchExpr)),
      flowIf(HighExpr::makeBinop(NdOp::INT_EQUAL, flowWord(2, 4), Zero)),
      Call,
      flowIf(HighExpr::makeBinop(NdOp::INT_NOTEQUAL, Zero, flowWord(2, 4))),
      Switch};
  checkArgumentFlow(F, R"(
      declare void @ExAllocatePoolWithTag(i32, i64, i32)
      declare void @hit()
      define void @render(i32 %arg0) {
        %slot = alloca i32
        store i32 %arg0, ptr %slot
        %first = load i32, ptr %slot
        %eq = icmp eq i32 %first, 0
        br i1 %eq, label %a, label %b
      a:
        call void @hit()
        br label %b
      b:
        %v = load i32, ptr %slot
        call void @ExAllocatePoolWithTag(i32 %v, i64 64, i32 0)
        %ne = icmp ne i32 0, %v
        br i1 %ne, label %c, label %d
      c:
        call void @hit()
        br label %d
      d:
        %selector = load i32, ptr %slot
        switch i32 %selector, label %end [ i32 0, label %more
            i32 512, label %more i32 12345, label %unknown ]
      unknown:
        call void @hit()
        br label %end
      more:
        call void @ExAllocatePoolWithTag(i32 %v, i64 64, i32 0)
        br label %end
      end:
        ret void
      })",
                    [](llvm::StringRef Source, llvm::StringRef Body) {
                      EXPECT_TRUE(Body.contains("== NonPagedPool"));
                      EXPECT_TRUE(Body.contains("NonPagedPool !=") ||
                                  Body.contains("!= NonPagedPool"));
                      EXPECT_TRUE(Body.contains("case NonPagedPool:"));
                      EXPECT_TRUE(Body.contains("case NonPagedPoolNx:"));
                      EXPECT_EQ(Body.count("case "), 3u);
                      EXPECT_EQ(Source.count("#define NonPagedPool "), 1u);
                      EXPECT_EQ(Source.count("pop_macro(\"NonPagedPool\")"),
                                1u);
                    });
}

TEST(CSourcePresentation, WindowsFlagTestsAreUsesNotNewEvidence) {
  HighFunc F;
  F.Params = {{"arg0", NdType::makeInt(8, false)},
              {"arg1", NdType::makeInt(8, false)}};
  auto Flags = [] { return flowWord(0, 8, true); };
  const auto Bit = HighExpr::makeConst(64, 8);
  HighStmt Call;
  Call.Kind = StmtKind::Call;
  Call.CallExpr = HighExpr::makeCall("ExAllocatePool2", 0x3000,
                                     {Flags(), Bit, HighExpr::makeConst(0, 8)});
  auto Mask = HighExpr::makeBinop(NdOp::INT_AND, Flags(), Bit);
  auto Other = HighExpr::makeBinop(NdOp::INT_AND, flowWord(1, 8, true), Bit);
  HighStmt Switch;
  Switch.Kind = StmtKind::Switch;
  Switch.SwitchExpr = Flags();
  Switch.Cases = {{64, {Call}}, {0x100000000ULL, {}}};
  F.Body = {flowIf(Mask), Call,
            flowIf(HighExpr::makeBinop(NdOp::INT_EQUAL, Flags(),
                                       HighExpr::makeConst(66, 8))),
            flowIf(Other), Switch};
  checkArgumentFlow(
      F, R"(
      declare void @ExAllocatePool2(i64, i64, i64)
      declare void @hit()
      define void @render(i64 %arg0, i64 %arg1) {
        %m = and i64 %arg0, 64
        %set = icmp ne i64 %m, 0
        br i1 %set, label %a, label %b
      a:
        call void @hit()
        br label %b
      b:
        call void @ExAllocatePool2(i64 %arg0, i64 64, i64 0)
        %combo = icmp eq i64 %arg0, 66
        br i1 %combo, label %c, label %d
      c:
        call void @hit()
        br label %d
      d:
        %other = and i64 %arg1, 64
        %plain = icmp ne i64 %other, 0
        br i1 %plain, label %e, label %f
      e:
        call void @hit()
        br label %f
      f:
        switch i64 %arg0, label %end [ i64 64, label %more
            i64 4294967296, label %special ]
      special:
        call void @hit()
        br label %end
      more:
        call void @ExAllocatePool2(i64 %arg0, i64 64, i64 0)
        br label %end
      end:
        ret void
      })",
      [](llvm::StringRef Source, llvm::StringRef Body) {
        EXPECT_EQ(Body.count("& POOL_FLAG_NON_PAGED"), 1u);
        EXPECT_TRUE(
            Body.contains("= (POOL_FLAG_NON_PAGED | POOL_FLAG_UNINITIALIZED)"));
        EXPECT_TRUE(Body.contains("case POOL_FLAG_NON_PAGED:"));
        EXPECT_TRUE(Body.contains("case POOL_FLAG_SPECIAL_POOL:"));
        EXPECT_FALSE(Body.contains(", POOL_FLAG_NON_PAGED,"));
        EXPECT_EQ(Source.count("#define POOL_FLAG_NON_PAGED "), 1u);
      });
}

TEST(CSourcePresentation, WindowsMaskTestKeepsTheLowByteAndRejectsAConflict) {
  HighFunc F;
  F.Params = {{"arg0", NdType::makeInt(8, false)}};
  HighStmt Call;
  Call.Kind = StmtKind::Call;
  Call.CallExpr =
      HighExpr::makeCall("ExAllocatePool2", 0x3000,
                         {flowWord(0, 8, true), HighExpr::makeConst(64, 8),
                          HighExpr::makeConst(0, 8)});
  auto Byte = HighExpr::makeBinop(NdOp::SUBBYTES, flowWord(0, 8, true),
                                  HighExpr::makeConst(0, 4));
  Byte->Type = NdType::makeInt(1, false);
  auto Mask =
      HighExpr::makeBinop(NdOp::INT_AND, Byte, HighExpr::makeConst(64, 1));
  for (bool Conflict : {false, true}) {
    F.Body = {Call, flowIf(HighExpr::makeBinop(NdOp::INT_NOTEQUAL, Mask,
                                               HighExpr::makeConst(0, 1)))};
    std::string IR = R"(
      declare void @ExAllocatePool2(i64, i64, i64)
      declare void @untyped(i64)
      declare void @hit()
      define void @render(i64 %arg0) {
        call void @ExAllocatePool2(i64 %arg0, i64 64, i64 0)
        %byte = trunc i64 %arg0 to i8
        %m = and i8 %byte, 64
        %set = icmp ne i8 %m, 0
        br i1 %set, label %a, label %b
      a:
        call void @hit()
        br label %b
      b:
    )";
    if (Conflict) {
      HighStmt Raw;
      Raw.Kind = StmtKind::Call;
      Raw.CallExpr =
          HighExpr::makeCall("untyped", 0x5000, {flowWord(0, 8, true)});
      F.Body.push_back(Raw);
      IR += "call void @untyped(i64 %arg0)\n";
    }
    IR += "ret void\n}";
    checkArgumentFlow(F, IR, [&](llvm::StringRef Source, llvm::StringRef Body) {
      EXPECT_EQ(Body.contains("& POOL_FLAG_NON_PAGED"), !Conflict);
      EXPECT_EQ(Source.contains("#define POOL_FLAG_NON_PAGED "), !Conflict);
    });
  }
}

TEST(CSourcePresentation, WindowsFlagsFlowThroughCopiesAndMaskUpdates) {
  HighFunc F;
  F.Params = {{"arg0", NdType::makeInt(8, false)}};
  HighStmt Guard;
  Guard.Kind = StmtKind::IfElse;
  Guard.Cond = flowWord(0, 8, true);
  Guard.Body = {flowAssign(flowWord(1), HighExpr::makeConst(64, 8))};
  Guard.ElseBody = {flowAssign(flowWord(1), HighExpr::makeConst(256, 8))};
  auto Updated =
      HighExpr::makeBinop(NdOp::INT_OR, flowWord(2), HighExpr::makeConst(2, 8));
  auto Clear = HighExpr::makeBinop(NdOp::INT_AND, Updated,
                                   HighExpr::makeConst(~uint64_t(32), 8));
  HighStmt Call;
  Call.Kind = StmtKind::Call;
  Call.CallExpr = HighExpr::makeCall(
      "ExAllocatePool2", 0x3000,
      {flowWord(3), HighExpr::makeConst(64, 8), HighExpr::makeConst(0, 8)});
  F.Body = {Guard, flowAssign(flowWord(2), flowWord(1)),
            flowAssign(flowWord(3), Clear), Call};
  checkArgumentFlow(
      F, R"(
      declare void @ExAllocatePool2(i64, i64, i64)
      define void @render(i64 %arg0) {
        %cond = icmp ne i64 %arg0, 0
        br i1 %cond, label %a, label %b
      a:
        br label %join
      b:
        br label %join
      join:
        %v2 = phi i64 [64, %a], [256, %b]
        %update = or i64 %v2, 2
        %clear = and i64 %update, -33
        call void @ExAllocatePool2(i64 %clear, i64 64, i64 0)
        ret void
      })",
      [](llvm::StringRef Source, llvm::StringRef Body) {
        EXPECT_TRUE(Body.contains("= POOL_FLAG_NON_PAGED;"));
        EXPECT_TRUE(Body.contains("= POOL_FLAG_PAGED;"));
        EXPECT_TRUE(Body.contains("| POOL_FLAG_UNINITIALIZED"));
        EXPECT_TRUE(Body.contains("& ~POOL_FLAG_RAISE_ON_FAILURE"));
        EXPECT_FALSE(Body.contains(", POOL_FLAG_NON_PAGED,"));
        EXPECT_EQ(Source.count("#define POOL_FLAG_NON_PAGED "), 1u);
        EXPECT_EQ(Source.count("pop_macro(\"POOL_FLAG_NON_PAGED\")"), 1u);
      });
}

namespace {
HighStmt forwardingCall(const char *Name, va_t Entry,
                        std::vector<ExprPtr> Args) {
  HighStmt Call;
  Call.Kind = StmtKind::Call;
  Call.CallExpr = HighExpr::makeCall(Name, Entry, std::move(Args));
  return Call;
}
} // namespace

TEST(CSourcePresentation, WindowsWrapperDomainsFollowPositionsAndChains) {
  const auto I32 = NdType::makeInt(4, false), I64 = NdType::makeInt(8, false);
  const auto Size = HighExpr::makeConst(64, 8);
  const auto Zero = HighExpr::makeConst(0, 4);
  HighFunc Pool;
  Pool.Name = "MyAlloc";
  Pool.Entry = 0x2100;
  Pool.ReturnType = NdType::makeVoid();
  Pool.Params = {{"arg0", I32}, {"arg1", I64}};
  Pool.Body = {
      forwardingCall("ExAllocatePoolWithTag", 0x3000,
                     {flowWord(0, 4, true), flowWord(1, 8, true), Zero})};
  HighFunc Outer = Pool;
  Outer.Name = "Layer";
  Outer.Entry = 0x2200;
  Outer.Params = {{"arg0", I64}, {"arg1", I32}};
  Outer.Body = {forwardingCall("MyAlloc", Pool.Entry,
                               {flowWord(1, 4, true), flowWord(0, 8, true)})};
  HighFunc Flags = Outer;
  Flags.Name = "MyFlags";
  Flags.Entry = 0x2300;
  Flags.Params[1].Type = I64;
  Flags.Body = {
      forwardingCall("ExAllocatePool2", 0x3100,
                     {flowWord(1, 8, true), flowWord(0, 8, true), Zero})};

  HighFunc F;
  F.Params = Pool.Params;
  F.Body = {
      forwardingCall("Layer", Outer.Entry, {Size, HighExpr::makeConst(512, 4)}),
      forwardingCall("MyAlloc", Pool.Entry, {Zero, Size}),
      forwardingCall("MyFlags", Flags.Entry,
                     {Size, HighExpr::makeConst(0x42, 8)}),
      forwardingCall("Layer", Outer.Entry, {Size, flowWord(0, 4, true)}),
      forwardingCall("MyFlags", Flags.Entry, {Size, flowWord(1, 8, true)}),
      flowIf(HighExpr::makeBinop(NdOp::INT_EQUAL, flowWord(0, 4, true), Zero)),
      flowIf(HighExpr::makeBinop(
          NdOp::INT_NOTEQUAL,
          HighExpr::makeBinop(NdOp::INT_AND, flowWord(1, 8, true), Size),
          HighExpr::makeConst(0, 8)))};
  checkArgumentFlow(
      F, R"(
    declare void @ExAllocatePoolWithTag(i32, i64, i32)
    declare void @ExAllocatePool2(i64, i64, i32)
    declare void @hit()
    define void @render(i32 %pool, i64 %flags) {
      call void @Layer(i64 64, i32 512)
      call void @MyAlloc(i32 0, i64 64)
      call void @MyFlags(i64 64, i64 66)
      call void @Layer(i64 64, i32 %pool)
      call void @MyFlags(i64 64, i64 %flags)
      %cmp = icmp eq i32 %pool, 0
      br i1 %cmp, label %a, label %b
    a:
      call void @hit()
      br label %b
    b:
      %mask = and i64 %flags, 64
      %test = icmp ne i64 %mask, 0
      br i1 %test, label %c, label %end
    c:
      call void @hit()
      br label %end
    end:
      ret void
    }
    define void @Layer(i64 %n, i32 %pool) {
      call void @MyAlloc(i32 %pool, i64 %n)
      ret void
    }
    define void @MyFlags(i64 %n, i64 %flags) {
      call void @ExAllocatePool2(i64 %flags, i64 %n, i32 0)
      ret void
    }
    declare i32 @unknown_word() "neverd.source.unknown-value"
    define void @MyAlloc(i32 %pool, i64 %n) {
      call void @ExAllocatePoolWithTag(i32 %pool, i64 %n, i32 0)
      %dead = call i32 @unknown_word()
      ret void
    })",
      [](llvm::StringRef, llvm::StringRef Body) {
        EXPECT_TRUE(Body.contains("MyAlloc(NonPagedPool, 0x40)"));
        EXPECT_TRUE(Body.contains("Layer(0x40, NonPagedPoolNx)"));
        EXPECT_TRUE(Body.contains(
            "MyFlags(0x40, POOL_FLAG_NON_PAGED | POOL_FLAG_UNINITIALIZED)"));
        EXPECT_TRUE(Body.contains("== NonPagedPool"));
        EXPECT_TRUE(Body.contains("& POOL_FLAG_NON_PAGED"));
      },
      nullptr, {Outer, Flags, Pool});
}

TEST(CSourcePresentation, WindowsOmittedWrapperReadsOnlyTheImportABI) {
  struct Contracts : NullDebugContext {
    va_t Slot = 0x3000;
    bool Bound = false;
    mutable unsigned Structural = 0;
    mutable unsigned Spelled = 0;
    llvm::ArrayRef<va_t> boundFunctionEntries() const override {
      return {&Slot, Bound ? 1u : 0u};
    }
    std::optional<FunctionSym> resolveFunction(va_t Entry) const override {
      if (!Bound || Entry != Slot)
        return std::nullopt;
      FunctionSym User;
      User.Addr = Slot;
      User.ExplicitEntryDeclaration = true;
      return User;
    }
    std::optional<FunctionSym>
    resolvePrototypeABI(llvm::StringRef Name) const override {
      if (Name != "ExAllocatePoolWithTag")
        return std::nullopt;
      ++Structural;
      FunctionSym F;
      F.Name = Name.str();
      F.PlatformConvention = true;
      return F;
    }
    std::optional<FunctionSym>
    resolvePrototype(llvm::StringRef Name) const override {
      if (Name == "ExAllocatePoolWithTag")
        ++Spelled;
      return resolvePrototypeABI(Name);
    }
  } Debug;
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits64;
  auto &Import = Image.Imports.emplace_back();
  Import.Name = "ExAllocatePoolWithTag";
  Import.IATAddr = Debug.Slot;
  Import.Module = "ntoskrnl.exe";
  std::map<va_t, Win64ArgumentTransfer> Transfers;
  auto &Edge = Transfers[0x2000];
  Edge.ThroughSlot = true;
  Edge.Target = Debug.Slot;
  Edge.Arguments[0] = {0, 4};
  HighFunc F;
  F.Name = "caller";
  F.Entry = 0x1000;
  F.ReturnType = NdType::makeVoid();
  F.Body = {forwardingCall("allocate", 0x2000, {HighExpr::makeConst(0, 4)}),
            forwardingCall("allocate", 0x2000, {HighExpr::makeConst(1, 4)})};

  UserFactReads Reads;
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  Options.Image = &Image;
  Options.UserNameReads = &Reads;
  Options.ArgumentTransfers = &Transfers;
  for (bool Bound : {false, true}) {
    Debug.Bound = Bound;
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(HighCEmitter().emit({F}, Out, Options, &Debug));
    EXPECT_EQ(Source.find("allocate(NonPagedPool)") != std::string::npos,
              !Bound)
        << Source;
    if (!Bound) {
      EXPECT_TRUE(llvm::is_contained(Reads.addresses(), Debug.Slot));
      EXPECT_EQ(Debug.Structural, 1u);
      EXPECT_EQ(Debug.Spelled, 0u);
    }
  }
}

TEST(CSourcePresentation, OnlyTheWholeReturnedEnumTypesAnExtractedLocal) {
  WindowsCallDebug Debug;
  Debug.FS.Name = "readMode";
  Debug.FS.ReturnType = NdType::makeNamedRecord("Mode", 4, true);
  Debug.FS.ReturnType->FieldDisplayNames = {"Disabled", "Enabled"};
  Debug.FS.ReturnType->FieldDisplayOffsets = {0, 1};
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Format = BinaryFormat::COFF;
  Image.Bits = Bitness::Bits64;
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  Options.Image = &Image;
  for (const auto &[Offset, Width] :
       {std::pair{0u, 4u}, std::pair{0u, 2u}, std::pair{1u, 4u}}) {
    SCOPED_TRACE(::testing::Message() << Offset << "/" << Width);
    auto Call = HighExpr::makeCall(Debug.FS.Name, Debug.FS.Addr, {});
    Call->Type = NdType::makeInt(8, false);
    auto Part = HighExpr::makeBinop(NdOp::SUBBYTES, Call,
                                    HighExpr::makeConst(Offset, 4));
    Part->Type = NdType::makeInt(Width, false);
    HighFunc F;
    F.Name = "report";
    F.Entry = 0x1000;
    F.ReturnType = NdType::makeVoid();
    F.Body = {flowAssign(flowWord(2, Width), Part),
              forwardingCall("report_value", 0x4000, {flowWord(2, Width)})};
    std::string Source;
    llvm::raw_string_ostream Out(Source);
    ASSERT_TRUE(HighCEmitter().emit({F}, Out, Options, &Debug));
    EXPECT_EQ(Source.find("    Mode t2;") != std::string::npos,
              Offset == 0 && Width == 4)
        << Source;
    EXPECT_NE(Source.find("report_value(t2);"), std::string::npos) << Source;
  }
}

TEST(CSourcePresentation, WindowsWrapperUsesDeclaredEnumNotAnIntegerGuess) {
  WindowsCallDebug Debug;
  auto Mode = NdType::makeNamedRecord("Mode", 4, true);
  Mode->FieldDisplayNames = {"DefaultMode", "FirstMode"};
  Mode->FieldDisplayOffsets = {0, 1};
  Debug.FS.Name = "setMode";
  Debug.FS.Params = {{"mode", Mode}};
  HighFunc Wrapper;
  Wrapper.Name = "configure";
  Wrapper.Entry = 0x2200;
  Wrapper.ReturnType = NdType::makeVoid();
  Wrapper.Params = {{"arg0", NdType::makeInt(4, false)}};
  Wrapper.Body = {forwardingCall("setMode", 0x3000, {flowWord(0, 4, true)})};
  HighFunc Caller;
  Caller.Body = {
      forwardingCall("configure", Wrapper.Entry, {HighExpr::makeConst(1, 4)})};
  checkArgumentFlow(Caller, R"(
    declare void @setMode(i32)
    define void @render() {
      call void @configure(i32 1)
      ret void
    }
    define void @configure(i32 %v) {
      call void @setMode(i32 %v)
      ret void
    })",
                    [](llvm::StringRef Source, llvm::StringRef Body) {
                      EXPECT_TRUE(Body.contains("configure(FirstMode)"));
                      EXPECT_FALSE(Source.contains("#define FirstMode "));
                    },
                    &Debug, {Wrapper});
}

TEST(CSourcePresentation, WindowsWrapperDomainsRejectAmbiguityAndCycles) {
  HighFunc Adjust;
  Adjust.Name = "adjust";
  Adjust.Entry = 0x2100;
  Adjust.ReturnType = NdType::makeVoid();
  Adjust.Params = {{"arg0", NdType::makeInt(4, false)}};
  const auto Input = flowWord(0, 4, true);
  const auto Zero = HighExpr::makeConst(0, 4);
  Adjust.Body = {forwardingCall(
      "ExAllocatePool", 0x3000,
      {HighExpr::makeBinop(NdOp::INT_ADD, Input, HighExpr::makeConst(1, 4)),
       Zero})};
  HighFunc Both = Adjust;
  Both.Name = "both";
  Both.Entry = 0x2200;
  Both.Body = {forwardingCall("ExAllocatePool", 0x3000, {Input, Input})};
  HighFunc Cycle = Adjust;
  Cycle.Name = "cycle";
  Cycle.Entry = 0x2300;
  Cycle.Body = {forwardingCall("cycle", Cycle.Entry, {Input})};
  HighFunc Narrow = Adjust;
  Narrow.Name = "narrow";
  Narrow.Entry = 0x2400;
  auto Widened = HighExpr::makeUnary(NdOp::INT_ZEXT, Input);
  Widened->Type = NdType::makeInt(8, false);
  Narrow.Body = {forwardingCall("ExAllocatePool2", 0x3100,
                                {Widened, HighExpr::makeConst(1, 8), Zero})};
  HighFunc Twice = Adjust;
  Twice.Name = "twice";
  Twice.Entry = 0x2500;
  Twice.Body = {forwardingCall("ExAllocatePool", 0x3000, {Input, Zero}),
                forwardingCall("other", 0x3200, {})};
  HighFunc F;
  F.Body = {
      forwardingCall("adjust", Adjust.Entry, {Zero}),
      forwardingCall("both", Both.Entry, {Zero}),
      forwardingCall("cycle", Cycle.Entry, {Zero}),
      forwardingCall("narrow", Narrow.Entry, {HighExpr::makeConst(64, 4)}),
      forwardingCall("twice", Twice.Entry, {Zero})};
  checkArgumentFlow(
      F, R"(
    declare void @ExAllocatePool(i32, i32)
    define void @render() {
      call void @adjust(i32 0)
      call void @both(i32 0)
      call void @cycle(i32 0)
      call void @narrow(i32 64)
      call void @twice(i32 0)
      ret void
    }
    define void @adjust(i32 %x) {
      %v = add i32 %x, 1
      call void @ExAllocatePool(i32 %v, i32 0)
      ret void
    }
    define void @both(i32 %x) {
      call void @ExAllocatePool(i32 %x, i32 %x)
      ret void
    }
    define void @cycle(i32 %x) {
      call void @cycle(i32 %x)
      ret void
    }
    declare void @ExAllocatePool2(i64, i64, i32)
    define void @narrow(i32 %x) {
      %wide = zext i32 %x to i64
      call void @ExAllocatePool2(i64 %wide, i64 1, i32 0)
      ret void
    }
    declare void @other()
    define void @twice(i32 %x) {
      call void @ExAllocatePool(i32 %x, i32 0)
      call void @other()
      ret void
    })",
      [](llvm::StringRef Source, llvm::StringRef Body) {
        EXPECT_FALSE(Source.contains("NonPagedPool"));
        EXPECT_TRUE(Body.contains("adjust(0)") && Body.contains("both(0)") &&
                    Body.contains("cycle(0)") && Body.contains("twice(0)"));
        EXPECT_TRUE(Body.contains("narrow(0x40)"));
        EXPECT_FALSE(Source.contains("POOL_FLAG_NON_PAGED"));
      },
      nullptr, {Adjust, Both, Cycle, Narrow, Twice});
}

TEST(CSourcePresentation, WindowsArgumentDomainsArePerUseNotPerNumber) {
  HighFunc F;
  F.Params = {{"arg0", NdType::makeInt(4, false)}};
  auto Mask = HighExpr::makeBinop(NdOp::INT_XOR, flowWord(0, 4, true),
                                  HighExpr::makeConst(0x3000, 4));
  auto Page = HighExpr::makeBinop(NdOp::INT_OR, flowWord(0, 4, true),
                                  HighExpr::makeConst(0x100, 4));
  HighStmt Call;
  Call.Kind = StmtKind::Call;
  Call.CallExpr = HighExpr::makeCall(
      "VirtualAlloc", 0x3000,
      {HighExpr::makeConst(0, 8), HighExpr::makeConst(0x100, 8), Mask, Page});
  F.Body = {Call};
  checkArgumentFlow(F, R"(
      declare void @VirtualAlloc(i64, i64, i32, i32)
      define void @render(i32 %arg0) {
        %mask = xor i32 %arg0, 12288
        %page = or i32 %arg0, 256
        call void @VirtualAlloc(i64 0, i64 256, i32 %mask, i32 %page)
        ret void
      })",
                    [](llvm::StringRef, llvm::StringRef Body) {
                      EXPECT_TRUE(
                          Body.contains("^ (MEM_COMMIT | MEM_RESERVE)"));
                      EXPECT_TRUE(Body.contains("| PAGE_GUARD"));
                      EXPECT_FALSE(Body.contains(", PAGE_GUARD,"));
                    });

  Call.CallExpr->Operands[2] = flowWord(1, 4);
  Call.CallExpr->Operands[3] = flowWord(1, 4);
  F.Body = {flowAssign(flowWord(1, 4), Mask), Call};
  checkArgumentFlow(F, R"(
      declare void @VirtualAlloc(i64, i64, i32, i32)
      define void @render(i32 %arg0) {
        %mask = xor i32 %arg0, 12288
        call void @VirtualAlloc(i64 0, i64 256, i32 %mask, i32 %mask)
        ret void
      })",
                    [](llvm::StringRef Source, llvm::StringRef) {
                      EXPECT_FALSE(Source.contains("MEM_COMMIT") ||
                                   Source.contains("PAGE_"));
                    });
}

TEST(CSourcePresentation, WindowsDeclaredEnumReachesJoinedLocals) {
  WindowsCallDebug Debug;
  auto Kind = NdType::makeNamedRecord("Mode", 4, true);
  Kind->FieldDisplayNames = {"DefaultMode", "OtherSpelling", "FirstMode"};
  Kind->FieldDisplayOffsets = {0, 0, 1};
  Debug.FS.Name = "setMode";
  Debug.FS.Params = {{"mode", Kind}};
  HighFunc F;
  F.Params = {{"arg0", NdType::makeInt(4, false)}};
  HighStmt Guard;
  Guard.Kind = StmtKind::IfElse;
  Guard.Cond = flowWord(0, 4, true);
  Guard.Body = {flowAssign(flowWord(1, 4), HighExpr::makeConst(0, 4))};
  Guard.ElseBody = {flowAssign(flowWord(1, 4), HighExpr::makeConst(1, 4))};
  HighStmt Call;
  Call.Kind = StmtKind::Call;
  Call.CallExpr = HighExpr::makeCall("setMode", 0x3000, {flowWord(2, 4)});
  HighStmt Switch;
  Switch.Kind = StmtKind::Switch;
  Switch.SwitchExpr = flowWord(2, 4);
  Switch.Cases = {{0, {Call}}, {1, {}}};
  F.Body = {Guard, flowAssign(flowWord(2, 4), flowWord(1, 4)), Call, Switch};
  checkArgumentFlow(
      F, R"(
      declare void @setMode(i32)
      declare void @hit()
      define void @render(i32 %arg0) {
        %slot = alloca i32
        %cond = icmp ne i32 %arg0, 0
        %choice = select i1 %cond, i32 0, i32 1
        store i32 %choice, ptr %slot
        %v2 = load i32, ptr %slot
        call void @setMode(i32 %v2)
        switch i32 %v2, label %done [ i32 0, label %again i32 1, label %other ]
      other:
        call void @hit()
        br label %done
      again:
        call void @setMode(i32 %v2)
        br label %done
      done:
        ret void
      })",
      [](llvm::StringRef Source, llvm::StringRef Body) {
        EXPECT_TRUE(Body.contains("DefaultMode") && Body.contains("FirstMode"));
        EXPECT_FALSE(Body.contains("OtherSpelling"));
        EXPECT_TRUE(Body.contains("case DefaultMode:"));
        EXPECT_TRUE(Body.contains("case FirstMode:"));
        EXPECT_FALSE(Source.contains("#define DefaultMode "));
        EXPECT_TRUE(Body.contains("Mode t1;") ||
                    Body.contains("? DefaultMode : FirstMode"));
      },
      &Debug);
}

TEST(CSourcePresentation, WindowsFlagsRespectWidthConflictsAndIntegerUses) {
  HighFunc F;
  F.Params = {{"arg0", NdType::makeInt(8, false)}};
  auto Update =
      HighExpr::makeBinop(NdOp::INT_OR, flowWord(0, 8, true),
                          HighExpr::makeConst(0x8000000000000050ULL, 8));
  HighStmt Call;
  Call.Kind = StmtKind::Call;
  Call.CallExpr = HighExpr::makeCall(
      "ExAllocatePool2", 0x3000,
      {flowWord(1), HighExpr::makeConst(64, 8), HighExpr::makeConst(0, 8)});
  auto Check = [&](bool Shared) {
    F.Body = {flowAssign(flowWord(1), Update), Call};
    std::string IR = R"(
      declare void @ExAllocatePool2(i64, i64, i64)
      declare void @untagged(i64)
      define void @render(i64 %arg0) {
        %flags = or i64 %arg0, 9223372036854775888
        call void @ExAllocatePool2(i64 %flags, i64 64, i64 0)
    )";
    if (Shared) {
      HighStmt Other;
      Other.Kind = StmtKind::Call;
      Other.CallExpr = HighExpr::makeCall("untagged", 0x4000, {flowWord(2)});
      F.Body.push_back(flowAssign(flowWord(2), flowWord(1)));
      F.Body.push_back(Other);
      IR += "%copy = freeze i64 %flags\n call void @untagged(i64 %copy)\n";
    }
    IR += "ret void\n}";
    checkArgumentFlow(F, IR, [&](llvm::StringRef Source, llvm::StringRef Body) {
      if (Shared)
        EXPECT_FALSE(Source.contains("POOL_FLAG_"));
      else
        EXPECT_TRUE(
            Body.contains("| (POOL_FLAG_NON_PAGED | 0x8000000000000010ULL)"));
    });
  };
  Check(false);
  Check(true);

  Update->Op = NdOp::INT_ADD;
  F.Body = {flowAssign(flowWord(1), Update), Call};
  checkArgumentFlow(F, R"(
      declare void @ExAllocatePool2(i64, i64, i64)
      define void @render(i64 %arg0) {
        %sum = add i64 %arg0, 9223372036854775888
        call void @ExAllocatePool2(i64 %sum, i64 64, i64 0)
        ret void
      })",
                    [](llvm::StringRef Source, llvm::StringRef) {
                      EXPECT_FALSE(Source.contains("POOL_FLAG_"));
                    });
}

TEST(CSourcePresentation, WindowsPoolModifiersDoNotInventAZeroBase) {
  HighFunc F;
  F.Params = {{"arg0", NdType::makeInt(4, false)}};
  auto Modified = HighExpr::makeBinop(NdOp::INT_OR, flowWord(0, 4, true),
                                      HighExpr::makeConst(0x100, 4));
  auto Arg = HighExpr::makeUnary(NdOp::INT_ZEXT, flowWord(2, 4));
  Arg->Type = NdType::makeInt(8, false);
  HighStmt Call;
  Call.Kind = StmtKind::Call;
  Call.CallExpr = HighExpr::makeCall(
      "ExAllocatePoolWithTag", 0x3000,
      {Arg, HighExpr::makeConst(0x100, 8), HighExpr::makeConst(0x206b6444, 8)});
  auto Probe = HighExpr::makeBinop(NdOp::INT_AND, flowWord(2, 4),
                                   HighExpr::makeConst(16, 4));
  F.Body = {flowAssign(flowWord(2, 4), Modified), Call,
            flowIf(HighExpr::makeBinop(NdOp::INT_EQUAL, Probe,
                                       HighExpr::makeConst(0, 4)))};
  checkArgumentFlow(F, R"(
      declare void @ExAllocatePoolWithTag(i64, i64, i64)
      declare void @hit()
      define void @render(i32 %arg0) {
        %flags = or i32 %arg0, 256
        %ext = zext i32 %flags to i64
        call void @ExAllocatePoolWithTag(i64 %ext, i64 256, i64 543908932)
        %probe = and i32 %flags, 16
        %absent = icmp eq i32 %probe, 0
        br i1 %absent, label %a, label %done
      a:
        call void @hit()
        br label %done
      done:
        ret void
      })",
                    [](llvm::StringRef Source, llvm::StringRef Body) {
                      EXPECT_TRUE(Body.contains("| POOL_COLD_ALLOCATION"));
                      EXPECT_FALSE(Source.contains("NonPagedPool"));
                      EXPECT_EQ(Body.count("POOL_COLD_ALLOCATION"), 1u);
                      EXPECT_TRUE(
                          Body.contains("& POOL_RAISE_IF_ALLOCATION_FAILURE"));
                      EXPECT_TRUE(Body.contains("' kdD'"));
                    });
}

TEST(CSourcePresentation, WindowsEnumAliasesUseDeclarationOrder) {
  WindowsCallDebug Debug;
  auto Kind = NdType::makeNamedRecord("Mode", 4, true);
  Kind->FieldDisplayNames = {"DefaultMode", "OtherSpelling", "FirstMode",
                             "SecondMode"};
  Kind->FieldDisplayOffsets = {0, 0, 1, 2};
  Debug.FS.Name = "setMode";
  Debug.FS.Params = {{"mode", Kind}};
  checkWindowsCall(
      "setMode", {0},
      [](llvm::StringRef Source, llvm::StringRef Args) {
        EXPECT_EQ(Args, "DefaultMode") << Source.str();
        EXPECT_FALSE(Source.contains("#define DefaultMode"));
      },
      BinaryFormat::COFF, &Debug);
  // A choice is not a mask just because its values happen to be powers of two.
  checkWindowsCall(
      "setMode", {3},
      [](llvm::StringRef, llvm::StringRef Args) {
        EXPECT_FALSE(Args.contains("Mode |")) << Args.str();
      },
      BinaryFormat::COFF, &Debug);
}

TEST(CSourcePresentation, WindowsConstantsRespectTheActualPrototype) {
  WindowsCallDebug Debug;
  auto Word = NdType::makeInt(8, false);
  auto Dword = NdType::makeInt(4, false);
  auto Address = NdType::makeStruct({Word});
  ASSERT_TRUE(Address);
  Address->SourceName = "PhysicalAddress";
  Debug.FS.Name = "MmMapIoSpaceEx";
  Debug.FS.Params = {{"address", Address}, {"size", Word}, {"protect", Dword}};
  checkWindowsCall(
      Debug.FS.Name, {0, 4096, 0x204},
      [](llvm::StringRef Source, llvm::StringRef Args) {
        EXPECT_TRUE(Args.ends_with(", PAGE_READWRITE | PAGE_NOCACHE"))
            << Source.str();
      },
      BinaryFormat::COFF, &Debug);

  Debug.FS.Name = "ExAllocatePoolWithTag";
  Debug.FS.PrototypeLibrary = "local-types";
  Debug.FS.Params = {{"first", Dword}, {"size", Word}, {"last", Dword}};
  checkWindowsCall(
      Debug.FS.Name, {0, 64, 0x206b6444},
      [](llvm::StringRef Source, llvm::StringRef Args) {
        EXPECT_FALSE(Args.contains("NonPagedPool") || Args.contains("' kdD'"))
            << Source.str();
        EXPECT_FALSE(Source.contains("#define NonPagedPool "));
      },
      BinaryFormat::COFF, &Debug);
}

TEST(CSourcePresentation, WindowsSystemConstantsRespectArgumentDomains) {
  auto Check = [](std::string Name, llvm::ArrayRef<uint64_t> Values,
                  llvm::StringRef Expected) {
    checkWindowsCall(Name, Values,
                     [&](llvm::StringRef Source, llvm::StringRef Args) {
                       auto Remaining = Expected;
                       // An open HighC declaration retains the machine
                       // carrier on ordinary numeric arguments.
                       for (size_t I = 0; I < Values.size(); ++I) {
                         auto [Arg, Rest] = Args.split(", ");
                         auto [Want, Next] = Remaining.split(", ");
                         if (Want == "0")
                           Arg.consume_front("(uint64_t)");
                         EXPECT_EQ(Arg.str(), Want.str()) << Source.str();
                         Args = Rest;
                         Remaining = Next;
                       }
                       EXPECT_TRUE(Args.empty() && Remaining.empty());
                     });
  };
  Check("ExAllocatePoolWithTag", {0, 0, 0x206B6444}, "NonPagedPool, 0, ' kdD'");
  Check("ExAllocatePoolWithTagPriority", {0x200, 0, 0, 16},
        "NonPagedPoolNx, 0, 0, NormalPoolPriority");
  Check("ExAllocatePoolWithTag", {0x111, 0, 0},
        "PagedPool | POOL_RAISE_IF_ALLOCATION_FAILURE | POOL_COLD_ALLOCATION, "
        "0, 0");
  Check("ExAllocatePoolWithQuotaTag", {8, 0, 0},
        "NonPagedPool | POOL_QUOTA_FAIL_INSTEAD_OF_RAISE, 0, 0");
  Check("FltAllocatePoolAlignedWithTag", {0, 1, 0, 0}, "0, PagedPool, 0, 0");
  Check("ExAllocatePool2", {0x42, 0, 0x206B6444},
        "POOL_FLAG_NON_PAGED | POOL_FLAG_UNINITIALIZED, 0, ' kdD'");
  Check("ExAllocatePool3", {0x100000100, 0, 0, 0, 0},
        "POOL_FLAG_PAGED | POOL_FLAG_SPECIAL_POOL, 0, 0, 0, 0");
  Check("ZwAllocateVirtualMemory", {0, 0, 0, 0, 0x3000, 0x104},
        "0, 0, 0, 0, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE | PAGE_GUARD");
  Check("VirtualFree", {0, 0, 0x8000}, "0, 0, MEM_RELEASE");
  checkWindowsCall(
      "ExAllocatePool2", {0x8000000000000050ULL, 0, 0},
      [](llvm::StringRef Source, llvm::StringRef Args) {
        EXPECT_TRUE(
            Args.starts_with("POOL_FLAG_NON_PAGED | 0x8000000000000010"))
            << Source.str();
        EXPECT_TRUE(Source.contains("#define POOL_FLAG_NON_PAGED 0x40ULL"))
            << Source.str();
        EXPECT_FALSE(Source.contains("POOL_FLAG_PAGED"));
      });
  auto NoNames = [](llvm::StringRef Source, llvm::StringRef Args) {
    EXPECT_FALSE(Args.contains("Pool") || Args.contains("POOL_") ||
                 Args.contains("PAGE_") || Args.contains("MEM_"))
        << Source.str();
    EXPECT_FALSE(Source.contains("#define POOL_")) << Source.str();
  };
  checkWindowsCall("ExAllocatePool2", {0, 0x40, 0}, NoNames);
  checkWindowsCall("ExAllocatePool2", {0x10, 0, 0}, NoNames);
  checkWindowsCall("ExAllocatePool2", {0x40, 0}, NoNames);
  checkWindowsCall("ExAllocatePoolWithTag", {0x100000000, 0, 0}, NoNames);
  checkWindowsCall("ExAllocatePoolWithTag", {0x40, 0, 0}, NoNames);
  checkWindowsCall("ExAllocatePoolWithTag", {8, 0, 0}, NoNames);
  checkWindowsCall("ExAllocatePoolWithQuotaTag", {0x10, 0, 0}, NoNames);
  checkWindowsCall("ExAllocatePoolWithTag", {0, 0, 0}, NoNames,
                   BinaryFormat::ELF);
  checkWindowsCall("PrivateExAllocatePoolWithTag", {0, 0, 0}, NoNames);
  checkWindowsCall("VirtualProtect", {0, 0, 3, 0}, NoNames);
}

TEST(CSourcePresentation, TypedImageCallArgumentsRetainTheirStorageAddress) {
  class TextCallDebug final : public NullDebugContext {
  public:
    unsigned PointerBytes = 8;
    bool PointerParameter = true;
    bool Admitted = true;
    std::optional<FunctionSym>
    resolvePrototype(llvm::StringRef Name) const override {
      if (Name != "consume_text")
        return std::nullopt;
      auto Pointer = NdType::makePtr(NdType::makeInt(2, false));
      Pointer->Size = PointerBytes;
      FunctionSym Function;
      Function.Name = Name.str();
      Function.ReturnType = NdType::makeVoid();
      Function.Params = {{"value", PointerParameter
                                       ? Pointer
                                       : NdType::makeInt(PointerBytes, false)}};
      Function.PrototypeFromHeader = true;
      Function.PrototypeLibrary = "test-header";
      Function.PlatformConvention = Admitted;
      return Function;
    }
  } Debug;
  for (Arch Architecture : {Arch::X86, Arch::X64, Arch::AArch64})
    for (BinaryFormat Format :
         {BinaryFormat::COFF, BinaryFormat::ELF, BinaryFormat::MachO}) {
      SCOPED_TRACE(unsigned(Architecture));
      SCOPED_TRACE(unsigned(Format));
      Debug.PointerBytes = Architecture == Arch::X86 ? 4 : 8;
      const std::string Bits = std::to_string(Debug.PointerBytes * 8);
      BinaryImage Image;
      Image.Arch = Architecture;
      Image.Bits =
          Architecture == Arch::X86 ? Bitness::Bits32 : Bitness::Bits64;
      Image.Format = Format;
      Segment Data;
      Data.VA = 0x2000;
      for (char Ch : std::string("ConfigToken")) {
        Data.Data.push_back(Ch);
        Data.Data.push_back(0);
      }
      Data.Data.insert(Data.Data.end(), {0, 0});
      Data.Size = Data.FileSz = Data.Data.size();
      // Displaying the initial image text grants neither immutable bytes
      // nor a replacement C literal with different storage identity.
      Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
      Image.Segments.push_back(std::move(Data));
      for (bool Pointer : {false, true})
        for (bool Admitted : {false, true})
          for (bool Dynamic : {false, true})
            for (bool Comments : {false, true}) {
              SCOPED_TRACE(Pointer);
              SCOPED_TRACE(Admitted);
              SCOPED_TRACE(Dynamic);
              SCOPED_TRACE(Comments);
              Debug.PointerParameter = Pointer;
              Debug.Admitted = Admitted;
              llvm::LLVMContext Context;
              llvm::SMDiagnostic Diagnostic;
              const std::string IR = "target datalayout = \"e-p:" + Bits + ":" +
                                     Bits +
                                     "\"\n"
                                     "declare void @consume_text(i" +
                                     Bits +
                                     ")\n"
                                     "define void @show_text(i" +
                                     Bits +
                                     " %input) {\n"
                                     "  call void @consume_text(i" +
                                     Bits + (Dynamic ? " %input" : " 8192") +
                                     ")\n"
                                     "  ret void\n}\n";
              auto Module = llvm::parseAssemblyString(IR, Diagnostic, Context);
              ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
              CEmitterOptions Options;
              Options.TheArch = Architecture;
              Options.Format = Format;
              Options.EmitComments = Comments;
              std::string Text;
              llvm::raw_string_ostream Out(Text);
              ASSERT_TRUE(
                  LLVMCEmitter().emit(*Module, Out, Options, &Debug, &Image));
              EXPECT_EQ(Text.find("UTF-16LE \"ConfigToken\"") !=
                            std::string::npos,
                        Pointer && Admitted && !Dynamic && Comments)
                  << Text;
              EXPECT_EQ(Text.find("L\"ConfigToken\""), std::string::npos)
                  << Text;
              if (!Dynamic)
                EXPECT_NE(Text.find("0x2000"), std::string::npos) << Text;
            }
    }
}

TEST(CSourcePresentation, LLVMImagePointerCallsUseTheSharedTextScanner) {
  BinaryImage Image;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Image.Format = BinaryFormat::COFF;
  Segment Data;
  Data.VA = 0x2000;
  const std::string Message = "Config*/Token";
  Data.Data.assign(Message.begin(), Message.end());
  Data.Data.push_back(0);
  Data.Size = Data.FileSz = Data.Data.size();
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Image.Segments.push_back(std::move(Data));
  const auto Comment = imageStringComment(&Image, 0x2000);
  ASSERT_TRUE(Comment);
  ASSERT_EQ(Comment->find("*/"), std::string::npos);
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
    target datalayout = "e-p:64:64"
    declare void @consume_text(ptr)
    define void @show_text() {
      call void @consume_text(ptr inttoptr (i64 8192 to ptr))
      ret void
    }
  )",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module);
  for (bool Comments : {false, true}) {
    CEmitterOptions Options;
    Options.TheArch = Image.Arch;
    Options.Format = Image.Format;
    Options.EmitComments = Comments;
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    ASSERT_TRUE(LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image));
    const auto Call = Text.find("consume_text(", Text.find("void show_text"));
    ASSERT_NE(Call, std::string::npos) << Text;
    const auto End = Text.find(';', Call);
    const auto Statement = Text.substr(Call, End - Call);
    EXPECT_EQ(Statement.find("/* " + *Comment + " */") != std::string::npos,
              Comments)
        << Text;
  }
}

TEST(CSourcePresentation, LiteralMessagesUseTheFullStringReadWindow) {
  for (unsigned Length : {66u, 4095u, 4096u}) {
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Format = BinaryFormat::ELF;
    Image.Bits = Bitness::Bits64;
    Segment Data;
    Data.VA = 0x2000;
    Data.Data.assign(Length, 'x');
    Data.Data.push_back(0);
    Data.Size = Data.FileSz = Data.Data.size();
    Data.Flags = SegmentFlags::Readable;
    Image.Segments.push_back(std::move(Data));
    const auto Literal = imageStringLiteral(&Image, 0x2000);
    if (Length < 4096)
      EXPECT_EQ(Literal, std::optional<std::string>(
                             "\"" + std::string(Length, 'x') + "\""));
    else
      EXPECT_FALSE(Literal);
    // Expanding presentation length never makes fixup storage into text.
    Image.DataPtrRelocSlots.insert(0x2000 + Length / 2);
    EXPECT_FALSE(imageStringLiteral(&Image, 0x2000));
  }
}

TEST(CSourcePresentation, AggregateStorageIsNotAnIntegerVariable) {
  for (llvm::StringRef Storage : {"[248 x i8]", "[16 x i8]", "{ i64, i64 }"}) {
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Diagnostic;
    const std::string IR =
        "target datalayout = \"e-p:64:64-i64:64-n8:16:32:64-S128\"\n"
        "declare i64 @consume(ptr)\n"
        "define i64 @sample() {\n"
        "  %buffer = alloca " +
        Storage.str() +
        ", align 16\n"
        "  store i8 65, ptr %buffer\n"
        "  %value = call i64 @consume(ptr %buffer)\n"
        "  ret i64 %value\n}\n";
    auto Module = llvm::parseAssemblyString(IR, Diagnostic, Context);
    ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
    rewrite_source::setOriginalVA(*Module->getFunction("sample"), 0x1000);
    CSourceMap Map;
    CEmitterOptions Options;
    Options.SourceMap = &Map;
    Options.TheArch = Arch::X64;
    std::string Text;
    llvm::raw_string_ostream Stream(Text);
    ASSERT_TRUE(LLVMCEmitter().emit(*Module, Stream, Options));
    bool Found = false;
    for (const auto &[Key, Variable] : Map.Variables) {
      if (Variable.Bytes < 16)
        continue;
      Found = true;
      EXPECT_TRUE(Variable.Ambiguous);
      // Source-variable editing accepts scalar storage only. An allocation
      // keeps its byte extent without inventing an integer of that extent.
      EXPECT_FALSE(
          SourceVariableTypes::compatible(Variable.Type, Variable.Bytes));
      EXPECT_EQ(Variable.Bytes, Storage == "[248 x i8]" ? 248u : 16u);
    }
    EXPECT_TRUE(Found) << Text;
    for (const auto &[Key, Variable] : Map.Variables)
      if (SourceVariableTypes::compatible(Variable.Type, Variable.Bytes))
        EXPECT_NO_THROW((void)declarationToC(Variable.Type, ""));
  }
}

TEST(CSourcePresentation, RuntimeCallableRangesStayDistinctFromRelocations) {
  for (const auto Bits : {Bitness::Bits32, Bitness::Bits64}) {
    BinaryImage Image;
    Image.Format = BinaryFormat::COFF;
    Image.Arch = Bits == Bitness::Bits64 ? Arch::X64 : Arch::X86;
    Image.Bits = Bits;
    Segment Data;
    Data.VA = 0x2000;
    Data.Flags = SegmentFlags::Readable;
    Data.Size = Data.FileSz = 64;
    Data.Data.resize(Data.Size);
    const std::string Text = "runtime slot";
    std::copy(Text.begin(), Text.end(), Data.Data.begin() + 12);
    Image.Segments.push_back(std::move(Data));
    ASSERT_TRUE(imageStringLiteral(&Image, 0x200c));
    ASSERT_TRUE(imageCString(&Image, 0x200c));
    for (const va_t Slot : {0x2020, 0x2010})
      ASSERT_TRUE(Image.recordRuntimeCallablePointerSlot(
          Slot, RuntimeCallablePointerSlotKind::GuardCFCheck));
    const RelocationProvenanceIndex Index(Image);
    EXPECT_FALSE(imageStringLiteral(&Image, 0x200c));
    EXPECT_FALSE(imageCString(&Image, 0x200c, &Index));
    EXPECT_FALSE(imageStringLiteral(&Image, 0x2020, true, false, &Index));
    ASSERT_FALSE(hasRelocationProvenanceIn(Image, 0x2000, 0x2040, &Index));
    for (va_t Address = 0x2000; Address < 0x2040; ++Address)
      for (unsigned Size : {0, 1, 2, 4, 8}) {
        bool Overlap = false;
        for (const auto &Slot : Image.RuntimeCallablePointerSlots)
          for (va_t Byte = Address; Byte < Address + Size; ++Byte)
            Overlap |= Byte >= Slot.SlotVA &&
                       Byte < Slot.SlotVA + Image.getPointerSize();
        EXPECT_EQ(overlapsRuntimeCallablePointerSlot(Image, Address, Size),
                  Overlap);
        EXPECT_EQ(
            overlapsRuntimeCallablePointerSlot(Image, Address, Size, &Index),
            Overlap);
      }
  }
}

TEST(CSourcePresentation, LLVMSelectedImageTextKeepsBothAddresses) {
  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Segment Data;
  Data.VA = 0x2000;
  Data.Flags = SegmentFlags::Readable;
  Data.Size = Data.FileSz = 40;
  Data.Data.resize(Data.Size);
  for (auto Offset : {8u, 16u, 32u}) {
    const std::string Word = Offset == 8 ? "passed" : "failed";
    std::copy(Word.begin(), Word.end(), Data.Data.begin() + Offset);
  }
  Image.Segments.push_back(std::move(Data));
  Import Imp;
  Imp.Name = "RaiseException";
  Imp.IATAddr = 0x2000;
  Image.Imports.push_back(Imp);
  for (unsigned Offset : {16u, 32u}) {
    SCOPED_TRACE(Offset);
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Diagnostic;
    auto Module = llvm::parseAssemblyString(
        "target datalayout = \"e-p:64:64\"\n"
        "@__nd_codeptr_2000 = external global <{ ptr, [24 x i8] }>\n"
        "define ptr @message(i32 %status) {\n"
        "  %ok = icmp eq i32 %status, 0\n"
        "  %index = select i1 %ok, i64 8, i64 " +
            std::to_string(Offset) +
            "\n  %ptr = getelementptr i8, ptr @__nd_codeptr_2000, i64 %index\n"
            "  ret ptr %ptr\n"
            "}\n",
        Diagnostic, Context);
    ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
    CEmitterOptions Options;
    Options.TheArch = Image.Arch;
    Options.Format = Image.Format;
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    ASSERT_TRUE(LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image));
    if (Offset == 32) {
      // The next string in the same segment lies outside this mirror.
      EXPECT_NE(Text.find("&__nd_codeptr_2000"), std::string::npos) << Text;
      EXPECT_EQ(Text.find("&unk_2020"), std::string::npos) << Text;
      continue;
    }
    ASSERT_EQ(Text.find("&__nd_codeptr_2000"), std::string::npos) << Text;
    source_call_execution_test::compileAndRun(Text + R"(
uint8_t unk_2008, unk_2010;
int main(void) {
  return message(0) != &unk_2008 || message(1) != &unk_2010;
}
)");
  }
}

TEST(CSourcePresentation, LLVMReadsTheRuntimeCallableSlotAfterMapping) {
  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Segment Data;
  Data.VA = 0x2000;
  Data.Flags = SegmentFlags::Readable;
  Data.Size = Data.FileSz = 24;
  Data.Data.resize(Data.Size);
  Image.Segments.push_back(std::move(Data));
  ASSERT_TRUE(Image.recordRuntimeCallablePointerSlot(
      0x2008,
      RuntimeCallablePointerSlotKind::CastGuardOsDeterminedFailureMode));
  ASSERT_FALSE(Image.hasRelocationProvenanceAt(0x2008));
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
    target datalayout = "e-p:64:64-i64:64-n8:16:32:64-S128"
    @__nd_data_2008 = external global i64
    define i64 @slot_address() {
      %address = ptrtoint ptr @__nd_data_2008 to i64
      ret i64 %address
    }
    define i64 @read_callback() {
      %value = load i64, ptr @__nd_data_2008, align 8
      ret i64 %value
    }
  )",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  CEmitterOptions Options;
  Options.TheArch = Image.Arch;
  Options.Format = Image.Format;
  std::string Text;
  llvm::raw_string_ostream Out(Text);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image));
  source_call_execution_test::compileAndRun(Text + R"(
uint64_t qword_2008;
int main(void) {
  if (read_callback() || slot_address() != (uintptr_t)&qword_2008) return 1;
  uint64_t *slot = (uint64_t *)(uintptr_t)slot_address();
  *slot = 0x12345678;
  return read_callback() != *slot;
}
)");
}

TEST(CSourcePresentation, GlobalTypesFollowLoadsFromSharedImageStorage) {
  for (const auto Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO})
    for (const bool Volatile : {false, true}) {
      SCOPED_TRACE(unsigned(Format));
      SCOPED_TRACE(Volatile);
      llvm::LLVMContext Context;
      llvm::SMDiagnostic Diagnostic;
      const std::string IR =
          "target datalayout = \"e-p:64:64-i64:64-n8:16:32:64-S128\"\n"
          "@__nd_data_2000 = external global [32 x i8]\n"
          "define i32 @read_field() {\n"
          "  %slot = getelementptr i8, ptr @__nd_data_2000, i64 8\n"
          "  %value = load " +
          std::string(Volatile ? "volatile " : "") +
          "i64, ptr %slot, align 1\n"
          "  %field = add i64 %value, 4\n"
          "  %pointer = inttoptr i64 %field to ptr\n"
          "  %result = load i32, ptr %pointer, align 1\n"
          "  ret i32 %result\n}\n";
      auto Module = llvm::parseAssemblyString(IR, Diagnostic, Context);
      ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
      llvm_original_image::mark(*Module->getGlobalVariable("__nd_data_2000"));
      rewrite_source::setOriginalVA(*Module->getFunction("read_field"), 0x1000);
      auto Record = NdType::makeNamedRecord("ObservedRecord", 8);
      Record->FieldDisplayNames = {"State", "Length"};
      Record->FieldDisplayOffsets = {0, 4};
      Record->FieldDisplayTypes = {NdType::makeInt(4, false),
                                   NdType::makeInt(4, false)};
      for (const bool MatchingWidth : {true, false}) {
        SCOPED_TRACE(MatchingWidth);
        auto PointerType = NdType::makePtr(Record);
        if (!MatchingWidth)
          PointerType->Size = 4;
        SourceVariableTypes Types;
        Types.Globals[0x2008] = PointerType;
        CSourceMap Map;
        CEmitterOptions Options;
        Options.TheArch = Arch::X64;
        Options.Format = Format;
        Options.SourceMap = &Map;
        Options.VariableTypes = &Types;
        std::string Text;
        llvm::raw_string_ostream Stream(Text);
        ASSERT_TRUE(LLVMCEmitter().emit(*Module, Stream, Options));
        // A type describes the loaded pointer, never the backing array's
        // address or a replacement scalar with independent storage.
        EXPECT_NE(Text.find("extern uint8_t unk_2000[32]"), std::string::npos)
            << Text;
        EXPECT_EQ(Text.find("->Length") != std::string::npos, MatchingWidth)
            << Text;
        EXPECT_EQ(Text.find("uint64_t qword_2008;"), std::string::npos) << Text;
        const auto Global = Map.Variables.find({0x1000, "global:8200"});
        ASSERT_NE(Global, Map.Variables.end()) << Text;
        EXPECT_EQ(Global->second.Address, 0x2008u);
        EXPECT_EQ(Global->second.Bytes, 8u);
        EXPECT_FALSE(Global->second.Ambiguous);
      }
    }
}

TEST(CSourcePresentation, APartialCodeSlotCanFitTheNextImageRange) {
  constexpr va_t Slot = 0x8000;
  constexpr unsigned Word = 8;
  constexpr va_t Reach =
      va_t{Word} * limits::backend::kLLVMCImageObjectCodeSlotWords;
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::COFF;
  Section Table;
  Table.VA = Slot - Reach;
  Table.Size = Table.FileSz = Reach + 2 * Word;
  Table.Flags = SegmentFlags::Readable;
  Img.Sections.push_back(Table);
  Segment Data;
  Data.VA = Table.VA;
  Data.Size = Data.FileSz = Table.Size;
  Data.Flags = Table.Flags;
  Data.Data.resize(Data.Size);
  writePtr(Data.Data.data() + Reach, 0x1000, true);
  writePtr(Data.Data.data() + Reach + Word, 0x2000, true);
  Img.Segments.push_back(std::move(Data));
  Img.CodePtrRelocSlots = {Slot, Slot + Word};
  Symbol Next;
  Next.Addr = Slot + Word;
  Img.Symbols.push_back(Next);

  const std::map<va_t, std::string> Definitions = {{0x1000, "visit_table"},
                                                   {0x2000, "other_table"}};
  const va_t Start = Table.VA;
  EXPECT_TRUE(originalImageCodeSlotsNote(
                  Img, nullptr, {Start, Start + Word - 1}, Word, Definitions)
                  .empty());
  // The third range holds exactly the first slot. The fourth would also
  // include the second, but another object starts there.
  EXPECT_EQ(originalImageCodeSlotsNote(
                Img, nullptr,
                {Start, Start + Word - 1, Start + Word, Start + 2 * Word}, Word,
                Definitions),
            "/* neverd.image-code: 0x8000=visit_table */\n");
  // A final address near the top must not wrap the search window and
  // hide the boundary between these objects.
  Img.CodePtrRelocSlots.insert(InvalidVA - Word);
  EXPECT_EQ(originalImageCodeSlotsNote(Img, nullptr,
                                       {Start + 2 * Word, InvalidVA - Word},
                                       Word, Definitions),
            "/* neverd.image-code: 0x8000=visit_table */\n");

  Img.CodePtrRelocSlots.erase(InvalidVA - Word);

  // Both slots now fit. A section label can be skipped, but a first
  // non-function symbol shadows any later function at the same address.
  Symbol First = Symbol::makeFunc(0x1000, Word);
  First.Name = "first_choice";
  Symbol Marker = First;
  Marker.Name = "section_label";
  Marker.IsSection = true;
  Symbol Alias = First;
  Alias.Name = "later_choice";
  Symbol Second = Symbol::makeFunc(0x2000, Word);
  Second.Name = "second_choice";
  Symbol Object;
  Object.Addr = Second.Addr;
  Img.Symbols = {Marker, First, Alias, Object, Second};
  EXPECT_EQ(originalImageCodeSlotsNote(Img, nullptr, {Slot}, Word),
            "/* neverd.image-code: 0x8000=first_choice */\n");
  Img.Symbols = {Second, Marker, First, Alias};
  EXPECT_EQ(
      originalImageCodeSlotsNote(Img, nullptr, {Slot}, Word),
      "/* neverd.image-code: 0x8000=first_choice 0x8008=second_choice */\n");
  EXPECT_EQ(originalImageCodeSlotsNote(
                Img, nullptr, {Slot}, Word,
                {{First.Addr, ""}, {Second.Addr, "override_name"}}),
            "/* neverd.image-code: 0x8008=override_name */\n");
  // A relocation word can also contain a value at the top of the
  // address space. Look it up like any other target.
  First.Addr = InvalidVA - 1;
  writePtr(Img.Segments.front().Data.data() + Reach, First.Addr, true);
  Img.Symbols = {Second, First};
  EXPECT_EQ(
      originalImageCodeSlotsNote(Img, nullptr, {Slot}, Word),
      "/* neverd.image-code: 0x8000=first_choice 0x8008=second_choice */\n");
}

TEST(CSourcePresentation, AnUnsizedImageObjectNamesItsCodeSlots) {
  // A unit hands the runtime an object of the original image storage, a
  // Rust payload's vtable that `panic_with_hook` calls through: its unit
  // names the functions the object's code slots hold, for the storage's
  // provider to store. Mach-O names Rust's anonymous constants by no
  // symbol, and no debug information sizes them, so the object reaches the
  // next symbol of its section; a slot past that symbol is another's.
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(
      "target datalayout = \"e-m:o-i64:64-i128:128-n32:64-S128\"\n"
      "@__nd_data_100000000 = external global [12288 x i8]\n"
      "declare void @hook(ptr)\n"
      "define void @raise() {\n"
      "  call void @hook(ptr getelementptr (i8, ptr @__nd_data_100000000, "
      "i64 8256))\n"
      // The second pointer covers the last three slots again.
      "  call void @hook(ptr getelementptr (i8, ptr @__nd_data_100000000, "
      "i64 8264))\n"
      // A third reference starts at the next method. Do not duplicate slots.
      "  call void @hook(ptr getelementptr (i8, ptr @__nd_data_100000000, "
      "i64 8280))\n"
      "  ret void\n}\n",
      Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  llvm_original_image::mark(*Module->getGlobalVariable("__nd_data_100000000"));
  rewrite_source::setOriginalVA(*Module->getFunction("raise"), 0x100000a00);
  BinaryImage Img;
  Img.Arch = Arch::AArch64;
  Img.Bits = Bitness::Bits64;
  Img.Format = BinaryFormat::MachO;
  Img.Base = 0x100000000;
  Segment Text;
  Text.Name = "__TEXT";
  Text.VA = 0x100000000;
  Text.Size = Text.FileSz = 0x2000;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.assign(Text.Size, 0);
  Img.Segments.push_back(std::move(Text));
  Section Code;
  Code.Name = "__text";
  Code.VA = 0x100000800;
  Code.Size = Code.FileSz = 0x400;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Img.Sections.push_back(std::move(Code));
  Segment Data;
  Data.Name = "__DATA_CONST";
  Data.VA = 0x100002000;
  Data.Size = Data.FileSz = 0x1000;
  Data.Flags = SegmentFlags::Readable;
  Data.Data.assign(Data.Size, 0);
  const auto Store = [&](va_t Slot, uint64_t Value) {
    for (unsigned I = 0; I < 8; ++I)
      Data.Data[Slot - Data.VA + I] = uint8_t(Value >> (8 * I));
  };
  // drop_in_place, size, align, take_box, get; then another object.
  Store(0x100002040, 0x100000800);
  Store(0x100002048, 0x10);
  Store(0x100002050, 0x8);
  Store(0x100002058, 0x100000900);
  Store(0x100002060, 0x100000980);
  Store(0x100002068, 0x100000800); // Same target at a different slot.
  Store(0x100002080, 0x100000800);
  Img.Segments.push_back(std::move(Data));
  Section Const;
  Const.Name = "__const";
  Const.VA = 0x100002000;
  Const.Size = Const.FileSz = 0x100;
  Const.Flags = SegmentFlags::Readable;
  Img.Sections.push_back(std::move(Const));
  Img.CodePtrRelocSlots = {0x100002040, 0x100002058, 0x100002060, 0x100002068,
                           0x100002080};
  for (const auto &[Address, Name] :
       std::initializer_list<std::pair<va_t, const char *>>{
           {0x100000800, "_drop_in_place"},
           {0x100000900, "_take_box"},
           {0x100000980, "_get"}}) {
    Symbol Function = Symbol::makeFunc(Address, 0x10);
    Function.Name = Name;
    Function.Origin = NameOrigin::Stated;
    Img.Symbols.push_back(std::move(Function));
  }
  Symbol Next;
  Next.Addr = 0x100002070;
  Next.Size = 0x10;
  Next.Name = "_next_object";
  Next.Origin = NameOrigin::Stated;
  Img.Symbols.push_back(std::move(Next));
  CEmitterOptions Options;
  Options.TheArch = Arch::AArch64;
  Options.Format = BinaryFormat::MachO;
  Options.Image = &Img;
  std::string Source;
  llvm::raw_string_ostream Stream(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, Stream, Options, nullptr, &Img));
  Stream.flush();
  EXPECT_NE(Source.find("/* neverd.image-code: 0x100002040=_drop_in_place "
                        "0x100002058=_take_box 0x100002060=_get "
                        "0x100002068=_drop_in_place */"),
            std::string::npos)
      << Source;
  EXPECT_EQ(Source.find("0x100002080="), std::string::npos) << Source;
}

TEST(CSourcePresentation, PE32ImageSlotsOnlyNameUniqueLinkedDefinitions) {
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(R"(
    target datalayout = "e-p:32:32"
    @__nd_data_400000 = external global [8192 x i8]
    declare void @use_table(ptr)
    define void @visit() {
      call void @use_table(ptr getelementptr (i8, ptr @__nd_data_400000, i32 4096))
      ret void
    }
    define void @ready() { ret void }
    define void @first() { ret void }
    define void @other() { ret void }
    define internal void @local() { ret void }
  )",
                                          Diagnostic, Context);
  ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
  llvm_original_image::mark(*Module->getGlobalVariable("__nd_data_400000"));
  rewrite_source::setOriginalVA(*Module->getFunction("visit"), 0x400800);
  rewrite_source::setOriginalVA(*Module->getFunction("ready"), 0x400810);
  rewrite_source::setOriginalVA(*Module->getFunction("first"), 0x400820);
  rewrite_source::setOriginalVA(*Module->getFunction("other"), 0x400820);
  rewrite_source::setOriginalVA(*Module->getFunction("local"), 0x400830);
  BinaryImage Img;
  Img.Arch = Arch::X86;
  Img.Bits = Bitness::Bits32;
  Img.Format = BinaryFormat::COFF;
  Img.Base = 0x400000;
  Segment Text;
  Text.VA = Img.Base;
  Text.Size = Text.FileSz = 0x1000;
  Text.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Text.Data.resize(Text.Size);
  Img.Segments.push_back(std::move(Text));
  Segment Data;
  Data.VA = 0x401000;
  Data.Size = Data.FileSz = 12;
  Data.Flags = SegmentFlags::Readable;
  Data.Data = {0x10, 0x08, 0x40, 0, 0x20, 0x08, 0x40, 0, 0x30, 0x08, 0x40, 0};
  Img.Segments.push_back(std::move(Data));
  Section SectionData;
  SectionData.VA = 0x401000;
  SectionData.Size = SectionData.FileSz = 12;
  SectionData.Flags = SegmentFlags::Readable;
  Img.Sections.push_back(std::move(SectionData));
  Img.CodePtrRelocSlots = {0x401000, 0x401004, 0x401008};
  // A guessed label cannot disambiguate two bodies at the same address.
  Symbol Guess = Symbol::makeFunc(0x400820, 0);
  Guess.Name = "sub_400820";
  Img.Symbols.push_back(std::move(Guess));
  CEmitterOptions Options;
  Options.TheArch = Img.Arch;
  Options.Format = Img.Format;
  Options.Image = &Img;
  std::string Source;
  llvm::raw_string_ostream Stream(Source);
  ASSERT_TRUE(LLVMCEmitter().emit(*Module, Stream, Options, nullptr, &Img));
  EXPECT_NE(Source.find("/* neverd.image-code: 0x401000=_ready */"),
            std::string::npos)
      << Source;
  EXPECT_EQ(Source.find("0x401004="), std::string::npos) << Source;
  EXPECT_EQ(Source.find("0x401008="), std::string::npos) << Source;
}

TEST(CSourcePresentation, DebugGlobalPointerKeepsItsRecordMembers) {
  class GlobalDebug final : public NullDebugContext {
  public:
    TypeRef Pointer;
    std::optional<DataObjectSym>
    resolveDataObject(va_t Address) const override {
      if (Address != 0x2000)
        return std::nullopt;
      return DataObjectSym{"GlobalRoot", Address, Pointer->Size, false,
                           Pointer};
    }
  } Debug;
  auto Record = NdType::makeNamedRecord("Device", 16);
  Record->FieldDisplayNames = {"flags", "value"};
  Record->FieldDisplayOffsets = {0, 8};
  Record->FieldDisplayTypes = {NdType::makeInt(8, false),
                               NdType::makeInt(8, false)};
  for (Arch Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64}) {
    const uint16_t Bytes =
        Architecture == Arch::X86 || Architecture == Arch::ARM ? 4 : 8;
    Debug.Pointer = NdType::makePtr(Record);
    Debug.Pointer->Size = Bytes;
    for (bool MatchingWidth : {true, false}) {
      SCOPED_TRACE(int(Architecture));
      SCOPED_TRACE(MatchingWidth);
      BinaryImage Image;
      Image.Arch = Architecture;
      Image.Format = BinaryFormat::ELF;
      Image.Bits = Bytes == 8 ? Bitness::Bits64 : Bitness::Bits32;
      Segment Data;
      Data.VA = 0x2000;
      Data.Data.resize(32);
      Data.Size = Data.FileSz = Data.Data.size();
      Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
      Image.Segments.push_back(std::move(Data));
      HighFunc Function;
      Function.Name = "read_value";
      Function.Entry = 0x1000;
      Function.ReturnType = NdType::makeInt(8, false);
      auto Pointer =
          HighExpr::makeLoad(HighExpr::makeConst(0x2000, Bytes),
                             NdType::makeInt(MatchingWidth ? Bytes : 2, false));
      HighStmt Return;
      Return.Kind = StmtKind::Return;
      Return.RetVal =
          HighExpr::makeLoad(HighExpr::makeBinop(NdOp::INT_ADD, Pointer,
                                                 HighExpr::makeConst(8, Bytes)),
                             Function.ReturnType);
      Function.Body.push_back(Return);
      CEmitterOptions Options;
      Options.TheArch = Architecture;
      Options.Format = Image.Format;
      Options.Image = &Image;
      Options.RecordDefinitions = [](const std::vector<TypeRef> &) {
        CRecordDefinitions Definitions;
        Definitions.Text =
            "struct Device { uint64_t flags; uint64_t value; };\n";
        Definitions.Records["Device"] = false;
        return Definitions;
      };
      std::string Text;
      llvm::raw_string_ostream Stream(Text);
      ASSERT_TRUE(HighCEmitter().emit({Function}, Stream, Options, &Debug));
      EXPECT_EQ(Text.find("GlobalRoot->value") != std::string::npos,
                MatchingWidth)
          << Text;
      if (MatchingWidth && Bytes == sizeof(uintptr_t))
        source_call_execution_test::compileAndRun(
            Text + "\nint main(void) { struct Device a = {1, 17}, b = {2, 39}; "
                   "GlobalRoot = &a; if (read_value() != 17) return 1; "
                   "GlobalRoot = &b; return read_value() != 39; }\n",
            {"-Werror=int-conversion", "-Werror=incompatible-pointer-types"});
    }
  }
}

TEST(CSourcePresentation, WideImageReadsShowTextInBothCRoutes) {
  struct Case {
    std::vector<uint8_t> Bytes;
    std::string Text;
  };
  const std::string Long = "A copied string across vector loads";
  std::vector<Case> Cases;
  Cases.push_back({std::vector<uint8_t>(Long.begin(), Long.end()),
                   "\"A copied string across vector loads\""});
  for (unsigned Unit : {2u, 4u}) {
    for (bool Big : {false, true}) {
      std::vector<uint8_t> Bytes;
      for (unsigned char Ch : Long)
        for (unsigned I = 0; I < Unit; ++I)
          Bytes.push_back(I == (Big ? Unit - 1 : 0) ? Ch : 0);
      const char *Encoding = Unit == 2 ? (Big ? "UTF-16BE" : "UTF-16LE")
                                       : (Big ? "UTF-32BE" : "UTF-32LE");
      Cases.push_back(
          {std::move(Bytes), std::string(Encoding) + " \"" + Long + "\""});
    }
  }
  const std::string Unicode = "中文字符 copied string";
  Cases.push_back({std::vector<uint8_t>(Unicode.begin(), Unicode.end()),
                   "中文字符 copied string"});
  Cases.push_back(
      {{0xd6, 0xd0, 0xce, 0xc4, 0xd7, 0xd6, 0xb7, 0xfb}, "GBK \"中文字符\""});
  for (const auto &Test : Cases) {
    BinaryImage Image;
    Image.Arch = Arch::X64;
    Image.Bits = Bitness::Bits64;
    Image.Format = BinaryFormat::ELF;
    Segment Data;
    Data.VA = 0x2000;
    Data.Name = ".rodata";
    Data.Flags = SegmentFlags::Readable;
    Data.Data = Test.Bytes;
    Data.Data.resize(Data.Data.size() + 16, 0);
    Data.Size = Data.Data.size();
    Image.Segments.push_back(std::move(Data));
    HighFunc Function;
    Function.Entry = 0x1000;
    Function.Name = "read_chunk";
    Function.ReturnType = NdType::makeInt(16, false);
    HighStmt Return;
    Return.Kind = StmtKind::Return;
    Return.RetVal =
        HighExpr::makeLoad(HighExpr::makeConst(0x2000, 8), Function.ReturnType);
    Function.Body.push_back(std::move(Return));
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Diagnostic;
    auto Module = llvm::parseAssemblyString(R"(
      target datalayout = "e-p:64:64-i64:64-i128:128-n8:16:32:64-S128"
      define i128 @read_chunk() {
        %value = load i128, ptr inttoptr (i64 8192 to ptr), align 16
        ret i128 %value
      }
      define i128 @read_volatile_chunk() {
        %value = load volatile i128, ptr inttoptr (i64 8192 to ptr), align 16
        ret i128 %value
      }
      define i128 @read_unknown(ptr %address) {
        %value = load volatile i128, ptr %address, align 16
        ret i128 %value
      }
    )",
                                            Diagnostic, Context);
    ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
    for (bool LLVM : {false, true}) {
      for (bool Comments : {true, false}) {
        CEmitterOptions Options;
        Options.TheArch = Image.Arch;
        Options.Format = Image.Format;
        Options.Image = &Image;
        Options.EmitComments = Comments;
        std::string Text;
        llvm::raw_string_ostream Stream(Text);
        ASSERT_TRUE(LLVM ? LLVMCEmitter().emit(*Module, Stream, Options,
                                               nullptr, &Image)
                         : HighCEmitter().emit({Function}, Stream, Options));
        if (Comments)
          EXPECT_NE(Text.find(Test.Text), std::string::npos) << Text;
        else
          EXPECT_EQ(Text.find(Test.Text), std::string::npos) << Text;
        if (LLVM) {
          for (const char *Name :
               {"read_chunk", "read_volatile_chunk", "read_unknown"}) {
            const size_t Function = Text.rfind(std::string(Name) + "(");
            ASSERT_NE(Function, std::string::npos) << Text;
            const size_t Begin = Text.find('{', Function);
            ASSERT_NE(Begin, std::string::npos) << Text;
            const size_t End = Text.find("\n}", Begin);
            ASSERT_NE(End, std::string::npos) << Text;
            // The GUI folds declarations. The load's text must survive in
            // the visible body, including ordered accesses that cannot inline.
            const std::string Body = Text.substr(Begin, End - Begin);
            if (Comments && llvm::StringRef(Name) != "read_unknown")
              EXPECT_NE(Body.find(Test.Text), std::string::npos) << Body;
            else
              EXPECT_EQ(Body.find(Test.Text), std::string::npos) << Body;
          }
        }
      }
    }
  }
}

TEST(CSourcePresentation, DataSectionsInExecutableMappingsRetainTextComments) {
  const std::string Message = "R42独立文本 fixture";
  for (BinaryFormat Format :
       {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
    BinaryImage Image;
    Image.Arch = Arch::AArch64;
    Image.Bits = Bitness::Bits64;
    Image.Format = Format;
    Segment Mapping;
    Mapping.VA = 0x2000;
    Mapping.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Mapping.Data.resize(0x100, 0);
    std::copy(Message.begin(), Message.end(), Mapping.Data.begin() + 0x20);
    Mapping.Size = Mapping.FileSz = Mapping.Data.size();
    Image.Segments.push_back(std::move(Mapping));
    Section Data;
    Data.Name = "stored_text";
    Data.VA = 0x2020;
    Data.Size = Data.FileSz = Message.size() + 1;
    Data.Flags = SegmentFlags::Readable;
    Image.Sections.push_back(Data);
    const auto Comment = imageStringComment(&Image, Data.VA);
    ASSERT_TRUE(Comment) << static_cast<int>(Format);
    EXPECT_NE(Comment->find(Message), std::string::npos);
    ASSERT_TRUE(imageCString(&Image, Data.VA));

    HighFunc Function;
    Function.Entry = 0x1000;
    Function.Name = "read_rx_data";
    Function.ReturnType = NdType::makeInt(16, false);
    MedVar Value;
    Value.Kind = MedVar::Temp;
    Value.Id = 7;
    Value.Size = 16;
    HighStmt Load;
    Load.Kind = StmtKind::Assign;
    Load.Dst = HighExpr::makeVar(Value, Function.ReturnType);
    Load.Val = HighExpr::makeLoad(HighExpr::makeConst(Data.VA, 8),
                                  Function.ReturnType);
    Function.Body.push_back(std::move(Load));
    HighStmt Return;
    Return.Kind = StmtKind::Return;
    Return.RetVal = HighExpr::makeVar(Value, Function.ReturnType);
    Function.Body.push_back(std::move(Return));
    llvm::LLVMContext Context;
    llvm::SMDiagnostic Diagnostic;
    auto Module = llvm::parseAssemblyString(R"(
      target datalayout = "e-p:64:64-i64:64-i128:128-n8:16:32:64-S128"
      define i128 @read_rx_data() {
        %value = load volatile i128, ptr inttoptr (i64 8224 to ptr), align 1
        ret i128 %value
      }
    )",
                                            Diagnostic, Context);
    ASSERT_TRUE(Module);
    for (bool LLVM : {false, true})
      for (bool Comments : {false, true}) {
        CEmitterOptions Options;
        Options.TheArch = Image.Arch;
        Options.Format = Format;
        Options.Image = &Image;
        Options.EmitComments = Comments;
        std::string Text;
        llvm::raw_string_ostream Out(Text);
        ASSERT_TRUE(
            LLVM ? LLVMCEmitter().emit(*Module, Out, Options, nullptr, &Image)
                 : HighCEmitter().emit({Function}, Out, Options));
        const auto Start = Text.rfind("read_rx_data(");
        ASSERT_NE(Start, std::string::npos) << Text;
        const auto Body = Text.substr(Text.find('{', Start));
        EXPECT_EQ(Body.find(Message) != std::string::npos, Comments) << Body;
      }

    // A readable mapping alone does not authorize headers, gaps or code.
    EXPECT_FALSE(imageStringComment(&Image, 0x2000));
    Image.Sections[0].Flags = SegmentFlags::Readable | SegmentFlags::Executable;
    Image.Sections[0].Type = Format == BinaryFormat::MachO
                                 ? llvm::MachO::S_ATTR_PURE_INSTRUCTIONS
                                 : 0;
    EXPECT_FALSE(imageStringComment(&Image, Data.VA));
    EXPECT_FALSE(imageCString(&Image, Data.VA));
    Image.Sections[0] = Data;
    // A terminator in the next region does not terminate this data object.
    --Image.Sections[0].Size;
    EXPECT_FALSE(imageCString(&Image, Data.VA));
    Image.Sections.clear();
    EXPECT_FALSE(imageStringComment(&Image, Data.VA));
  }
}

TEST(CSourcePresentation, StackTextSurvivesBothRoutesAsCommentsOnly) {
  for (unsigned Unit : {1u, 2u, 4u}) {
    for (bool Big : {false, true}) {
      if (Unit == 1 && Big)
        continue;
      SourceFrameBytes Observation{0x1234, -256, {}};
      const std::string Message = "Text assembled in separate writes";
      for (unsigned char Character : Message)
        for (unsigned I = 0; I < Unit; ++I)
          Observation.Bytes.push_back(I == (Big ? Unit - 1 : 0) ? Character
                                                                : 0);
      Observation.Bytes.insert(Observation.Bytes.end(), Unit, 0);
      HighFunc Function;
      Function.Entry = 0x1000;
      Function.Name = "frame_text";
      Function.ReturnType = NdType::makeInt(8);
      Function.FrameBytes.push_back(Observation);
      HighStmt Return;
      Return.Kind = StmtKind::Return;
      Return.RetVal = HighExpr::makeConst(42, 8);
      Function.Body.push_back(std::move(Return));
      llvm::LLVMContext Context;
      llvm::SMDiagnostic Diagnostic;
      auto Module = llvm::parseAssemblyString(
          "target datalayout = \"e-p:64:64-i64:64-n8:16:32:64-S128\"\n"
          "define i64 @frame_text() { ret i64 42 }",
          Diagnostic, Context);
      ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
      writeSourceFrameBytes(*Module->getFunction("frame_text"), {Observation});
      const auto RoundTrip =
          readSourceFrameBytes(*Module->getFunction("frame_text"));
      ASSERT_EQ(RoundTrip.size(), 1U);
      EXPECT_EQ(RoundTrip[0].Bytes, Observation.Bytes);
      EXPECT_EQ(RoundTrip[0].FrameOffset, Observation.FrameOffset);
      EXPECT_EQ(RoundTrip[0].Instruction, Observation.Instruction);
      for (bool LLVM : {false, true}) {
        for (bool Comments : {false, true}) {
          CEmitterOptions Options;
          Options.TheArch = Arch::X64;
          Options.Format = BinaryFormat::ELF;
          Options.EmitComments = Comments;
          Options.PreserveLLVMFunctionTypes = true;
          std::string Text;
          llvm::raw_string_ostream Stream(Text);
          ASSERT_TRUE(LLVM ? LLVMCEmitter().emit(*Module, Stream, Options)
                           : HighCEmitter().emit({Function}, Stream, Options));
          EXPECT_TRUE(Text.find("return 42") != std::string::npos ||
                      Text.find("return 0x2A") != std::string::npos)
              << Text;
          const size_t Body = Text.find('{', Text.rfind("frame_text("));
          ASSERT_NE(Body, std::string::npos) << Text;
          if (Comments) {
            EXPECT_NE(Text.find(Message, Body), std::string::npos) << Text;
            EXPECT_NE(Text.find("stack text at 0x1234", Body),
                      std::string::npos)
                << Text;
            if (Unit > 1) {
              const std::string Encoding = std::string("UTF-") +
                                           (Unit == 2 ? "16" : "32") +
                                           (Big ? "BE" : "LE");
              EXPECT_NE(Text.find(Encoding, Body), std::string::npos) << Text;
            }
          } else {
            EXPECT_EQ(Text.find(Message), std::string::npos) << Text;
          }
        }
      }
      writeSourceFrameBytes(*Module->getFunction("frame_text"), {});
      EXPECT_FALSE(Module->getFunction("frame_text")
                       ->getMetadata(kSourceFrameBytesMetadata));
      EXPECT_TRUE(
          readSourceFrameBytes(*Module->getFunction("frame_text")).empty());
      for (int64_t Offset : {int64_t{0}, int64_t{1}, int64_t{-1},
                             -limits::ir::kSourceFrameAnalysisMaxFrame - 1}) {
        auto Invalid = Observation;
        Invalid.FrameOffset = Offset;
        writeSourceFrameBytes(*Module->getFunction("frame_text"), {Invalid});
        EXPECT_TRUE(
            readSourceFrameBytes(*Module->getFunction("frame_text")).empty());
      }
      auto Oversized = Observation;
      Oversized.Bytes.resize(limits::ir::kSourceFrameTextBytes + 1);
      writeSourceFrameBytes(*Module->getFunction("frame_text"), {Oversized});
      EXPECT_TRUE(
          readSourceFrameBytes(*Module->getFunction("frame_text")).empty());
      writeSourceFrameBytes(
          *Module->getFunction("frame_text"),
          std::vector<SourceFrameBytes>(
              limits::ir::kSourceFrameTextObservations + 1, Observation));
      EXPECT_TRUE(
          readSourceFrameBytes(*Module->getFunction("frame_text")).empty());
      Module->getFunction("frame_text")
          ->setMetadata(kSourceFrameBytesMetadata,
                        llvm::MDNode::get(Context, llvm::MDString::get(
                                                       Context, "malformed")));
      EXPECT_TRUE(
          readSourceFrameBytes(*Module->getFunction("frame_text")).empty());
    }
  }
}

TEST(CSourcePresentation, LLVMRecordInventoryIgnoresCommentsAndLiterals) {
  for (Arch Architecture : {Arch::AArch64, Arch::X64})
    for (BinaryFormat Format :
         {BinaryFormat::ELF, BinaryFormat::COFF, BinaryFormat::MachO}) {
      SCOPED_TRACE(unsigned(Architecture));
      SCOPED_TRACE(unsigned(Format));
      llvm::LLVMContext Context;
      llvm::SMDiagnostic Diagnostic;
      auto Module = llvm::parseAssemblyString(R"(
        target datalayout = "e-p:64:64"
        @message = private unnamed_addr constant [15 x i8] c"literal_record\00"
        declare i32 @puts(ptr)
        @real_identifier = external global i64
        define i64 @read_value() {
          call i32 @puts(ptr @message)
          %value = load i64, ptr @real_identifier
          ret i64 %value
        }
      )",
                                              Diagnostic, Context);
      ASSERT_TRUE(Module) << Diagnostic.getMessage().str();
      const std::string Comment = "comment_record entry";
      SourceImageBytes Value{
          0x1100, 0x1120, 0x4020, {}, {{0x4000, 0x1000, 0x47}}};
      Value.Bytes.assign(Comment.begin(), Comment.end());
      Value.Bytes.push_back(0);
      writeSourceImageBytes(*Module->getFunction("read_value"),
                            {{Value}, true});
      auto *Function = Module->getFunction("read_value");
      LLVMSourceMap Sources;
      Sources.Functions[0x1000] = Function;
      Sources.Observations.push_back(
          {0x1000, {0x1010, 0}, &Function->getEntryBlock().front()});
      CEmitterOptions Options;
      Options.TheArch = Architecture;
      Options.Format = Format;
      Options.PreserveLLVMFunctionTypes = true;
      Options.LLVMSources = &Sources;
      bool SawCodeIdentifier = false;
      Options.RecordDefinitions = [&](const std::vector<TypeRef> &Types) {
        // This unit requests only spelled names. Each must reach the
        // callback once, in lexical order, with or without a source map.
        std::string Previous;
        for (auto Type : Types) {
          while (Type->Kind == NdTypeKind::Ptr)
            Type = Type->ElemType;
          EXPECT_LT(Previous, Type->SourceName);
          Previous = Type->SourceName;
          SawCodeIdentifier |= Type->SourceName == "real_identifier";
          EXPECT_NE(Type->SourceName, "read_value");
          EXPECT_NE(Type->SourceName, "comment_record");
          EXPECT_NE(Type->SourceName, "literal_record");
          EXPECT_NE(Type->SourceName, "entry");
        }
        return CRecordDefinitions{};
      };
      std::string Text;
      llvm::raw_string_ostream Stream(Text);
      ASSERT_TRUE(LLVMCEmitter().emit(*Module, Stream, Options));
      EXPECT_TRUE(SawCodeIdentifier);
      EXPECT_NE(Text.find("comment_record entry"), std::string::npos) << Text;
      EXPECT_NE(Text.find("\"literal_record\""), std::string::npos) << Text;
      CSourceMap Map;
      Options.SourceMap = &Map;
      std::string Mapped;
      llvm::raw_string_ostream MappedStream(Mapped);
      ASSERT_TRUE(LLVMCEmitter().emit(*Module, MappedStream, Options));
      EXPECT_EQ(Mapped, Text);
      bool CallAnchored = false;
      for (const auto &Anchor : Map.Anchors)
        if (llvm::StringRef(Mapped)
                .slice(Anchor.Span.Begin, Anchor.Span.End)
                .contains("puts("))
          for (const auto &Occurrence : Anchor.Occurrences)
            CallAnchored |= Occurrence.Address == 0x1010;
      EXPECT_TRUE(CallAnchored) << Mapped;
    }
}

TEST(CSourcePresentation, ConditionalImageTextKeepsItsConditionsInBothRoutes) {
  SourceImageBytes Value{0x1100,
                         0x1120,
                         0x4020,
                         {'*', '/', 'x', 0},
                         {{0x4000, 0x1000, 0x47}, {0x4001, 0x1004, 0x4e}}};
  // Conditional observations already have a byte bound. A generic reference
  // preview limit must not hide the recovered suffix in either C route.
  const std::string FullText =
      std::string(limits::backend::kCTypeFormatMaxCharacters + 1, 'a') +
      " recovered_tail */x";
  Value.Bytes.assign(FullText.begin(), FullText.end());
  Value.Bytes.push_back(0);
  Value.EntryRegisters = {{0x40, 8, 0x4000}, {0x50, 1, 7}};
  SourceImageByteObservations Observations{{Value}, false};
  HighFunc Function;
  Function.Entry = 0x1000;
  Function.Name = "conditional_text";
  Function.ReturnType = NdType::makeInt(8);
  Function.ImageBytes = Observations;
  HighStmt Return;
  Return.Kind = StmtKind::Return;
  Return.RetVal = HighExpr::makeConst(42, 8);
  Function.Body.push_back(std::move(Return));
  llvm::LLVMContext Context;
  llvm::SMDiagnostic Diagnostic;
  auto Module = llvm::parseAssemblyString(
      "target datalayout = \"e-p:64:64-i64:64-n8:16:32:64-S128\"\n"
      "define i64 @conditional_text() { ret i64 42 }",
      Diagnostic, Context);
  ASSERT_TRUE(Module);
  auto &LLVMFunction = *Module->getFunction("conditional_text");
  writeSourceImageBytes(LLVMFunction, Observations);
  const auto RoundTrip = readSourceImageBytes(LLVMFunction);
  EXPECT_EQ(RoundTrip.Values, Observations.Values);
  EXPECT_FALSE(RoundTrip.Complete);
  std::string Annotation;
  for (bool LLVM : {false, true})
    for (bool Comments : {false, true}) {
      CEmitterOptions Options;
      Options.TheArch = Arch::X64;
      Options.Format = BinaryFormat::ELF;
      Options.EmitComments = Comments;
      Options.PreserveLLVMFunctionTypes = true;
      std::string Text;
      llvm::raw_string_ostream Stream(Text);
      ASSERT_TRUE(LLVM ? LLVMCEmitter().emit(*Module, Stream, Options)
                       : HighCEmitter().emit({Function}, Stream, Options));
      EXPECT_TRUE(Text.find("return 42") != std::string::npos ||
                  Text.find("return 0x2A") != std::string::npos)
          << Text;
      const auto At = Text.find("/* conditional text");
      if (!Comments) {
        EXPECT_EQ(At, std::string::npos) << Text;
        EXPECT_EQ(Text.find("image text observations incomplete"),
                  std::string::npos)
            << Text;
        continue;
      }
      ASSERT_NE(At, std::string::npos) << Text;
      const auto End = Text.find('\n', At);
      const auto Line = Text.substr(At, End - At);
      if (Annotation.empty())
        Annotation = Line;
      EXPECT_EQ(Line, Annotation);
      EXPECT_NE(Line.find("after 0x1120 at 0x4020"), std::string::npos);
      EXPECT_NE(Line.find("requires at block 0x1100 entry:"),
                std::string::npos);
      EXPECT_NE(Line.find("[0x4000]=0x47 (initializer 0x1000)"),
                std::string::npos);
      EXPECT_NE(Line.find("[0x4001]=0x4E (initializer 0x1004)"),
                std::string::npos);
      EXPECT_NE(Line.find("reg[0x40:8]=0x4000"), std::string::npos);
      EXPECT_NE(Line.find("reg[0x50:1]=0x7"), std::string::npos);
      EXPECT_NE(Line.find(" recovered_tail * /x\""), std::string::npos);
      EXPECT_EQ(Line.find("\xE2\x80\xA6"), std::string::npos);
      // A decoded comment terminator must not create executable C text.
      EXPECT_EQ(Line.find("*/"), Line.size() - 2);
      EXPECT_NE(Text.find("image text observations incomplete"),
                std::string::npos);
    }
  writeSourceImageBytes(LLVMFunction, {});
  EXPECT_FALSE(LLVMFunction.getMetadata(kSourceImageBytesMetadata));
  EXPECT_TRUE(readSourceImageBytes(LLVMFunction).Complete);
  auto Legacy = Observations;
  Legacy.Values.front().EntryRegisters.clear();
  writeSourceImageBytes(LLVMFunction, Legacy);
  EXPECT_EQ(readSourceImageBytes(LLVMFunction).Values, Legacy.Values);
  auto Large = Observations;
  Large.Values.front().Bytes.assign(4097, 'x');
  Large.Values.front().Bytes.back() = 0;
  writeSourceImageBytes(LLVMFunction, Large);
  EXPECT_EQ(readSourceImageBytes(LLVMFunction).Values, Large.Values);
  Large.Values.resize(5000, Value);
  writeSourceImageBytes(LLVMFunction, Large);
  EXPECT_EQ(readSourceImageBytes(LLVMFunction).Values, Large.Values);
  for (unsigned Mode = 0; Mode < 10; ++Mode) {
    auto Invalid = Observations;
    auto &Bad = Invalid.Values.front();
    if (Mode == 0)
      Bad.Inputs.clear();
    else if (Mode == 1)
      Bad.Bytes.back() = 'x';
    else if (Mode == 2)
      Bad.Address = InvalidVA;
    else if (Mode == 3)
      Bad.Inputs.back().Address = Bad.Inputs.front().Address;
    else if (Mode == 4)
      Bad.Bytes.clear();
    else if (Mode == 5)
      Bad.EntryRegisters.front().Bytes = 0;
    else if (Mode == 6)
      Bad.EntryRegisters.front().Bytes = 9;
    else if (Mode == 7)
      Bad.EntryRegisters.front().Offset = UINT64_MAX;
    else if (Mode == 8)
      Bad.EntryRegisters.back().Value = 0x100;
    else
      Bad.EntryRegisters.back().Offset = 0x41;
    writeSourceImageBytes(LLVMFunction, Invalid);
    const auto Read = readSourceImageBytes(LLVMFunction);
    EXPECT_TRUE(Read.Values.empty());
    EXPECT_FALSE(Read.Complete);
  }
  LLVMFunction.setMetadata(
      kSourceImageBytesMetadata,
      llvm::MDNode::get(Context, llvm::MDString::get(Context, "bad")));
  EXPECT_TRUE(readSourceImageBytes(LLVMFunction).Values.empty());
  EXPECT_FALSE(readSourceImageBytes(LLVMFunction).Complete);
}

} // namespace
