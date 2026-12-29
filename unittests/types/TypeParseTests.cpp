//===- TypeParseTests.cpp - Local types from C and C++ source -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "../../lib/types/CTypeParser.h"
#include "TypeShape.h"

#include "neverd/types/Limits.h"
#include "neverd/types/PDBTypeImport.h"
#include "neverd/types/TypeParse.h"
#include "neverd/types/TypeRender.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"

#include <cstdlib>
#include <gtest/gtest.h>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace neverd::types;
using neverd::types::test::shapeOf;

namespace {

/// \p Source read into a new library, every problem a failure.
TypeLibrary parsed(llvm::StringRef Source, ParseOptions Options = {},
                   DataModel Model = DataModel::LLP64,
                   std::optional<RecordABI> ABI = std::nullopt) {
  TypeLibrary Library(Model);
  if (ABI)
    Library.setRecordABI(*ABI);
  const ParseResult Result = parseTypes(Source, Library, Options);
  for (const SourceProblem &Problem : Result.Problems)
    ADD_FAILURE() << Problem.Line << ":" << Problem.Column << ": "
                  << Problem.Message;
  return Library;
}

const RecordDef &recordOf(const TypeLibrary &Library, llvm::StringRef Name) {
  static const RecordDef Empty;
  const LocalType *Type = Library.find(Name);
  EXPECT_NE(Type, nullptr) << Name.str();
  return Type && Type->Record ? *Type->Record : Empty;
}

/// Every named member with its bit offset and width, anonymous records
/// looked through: what a layout is, whatever its nesting.
std::string leaves(const RecordDef &Record, uint64_t Base = 0) {
  std::string Out;
  for (const Member &Field : Record.Members) {
    if (Field.isAnonymous()) {
      Out += leaves(*Field.Type->Record, Base + Field.BitOffset);
      continue;
    }
    Out += Field.Name + "@" + std::to_string(Base + Field.BitOffset);
    if (Field.isBitfield())
      Out += ":" + std::to_string(Field.BitWidth);
    Out += " ";
  }
  return Out;
}

} // namespace

TEST(TypeParse, ComplexDeclarationsKeepTheirScalarIdentityAndLayout) {
  for (const auto ABI :
       {RecordABI::Itanium, RecordABI::I386SystemV, RecordABI::AAPCS32}) {
    auto Library = parsed(
        R"(
      typedef _Complex float CF;
      typedef double __complex__ CD;
      struct ComplexValues { char first; CF single; CD pair; };
      CD transform(CF input, const CD *other);
    )",
        {}, ABI == RecordABI::Itanium ? DataModel::LP64 : DataModel::ILP32,
        ABI);
    ASSERT_TRUE(Library.find("CF") && Library.find("CD"));
    EXPECT_EQ(Library.find("CF")->Target->TheBuiltin, Builtin::ComplexFloat);
    EXPECT_EQ(Library.find("CD")->Target->TheBuiltin, Builtin::ComplexDouble);
    EXPECT_EQ(Library.sizeOf(*makeBuiltin(Builtin::ComplexFloat)), 8u);
    EXPECT_EQ(Library.sizeOf(*makeBuiltin(Builtin::ComplexDouble)), 16u);
    EXPECT_EQ(Library.alignOf(*makeBuiltin(Builtin::ComplexFloat)), 4u);
    EXPECT_EQ(Library.alignOf(*makeBuiltin(Builtin::ComplexDouble)),
              ABI == RecordABI::I386SystemV ? 4u : 8u);
    const auto &Record = recordOf(Library, "ComplexValues");
    ASSERT_EQ(Record.Members.size(), 3u);
    EXPECT_EQ(Record.Members[1].BitOffset, 32u);
    EXPECT_EQ(Record.Members[2].BitOffset,
              ABI == RecordABI::I386SystemV ? 96u : 128u);
    EXPECT_EQ(Record.Size, ABI == RecordABI::I386SystemV ? 28u : 32u);
    const std::string Text = renderTypes(Library, {}, {});
    auto Back = parsed(Text, {}, Library.dataModel(), ABI);
    ASSERT_TRUE(Back.find("CF") && Back.find("CD"));
    EXPECT_EQ(Back.find("CF")->Target->TheBuiltin, Builtin::ComplexFloat);
    EXPECT_EQ(Back.find("CD")->Target->TheBuiltin, Builtin::ComplexDouble);
    EXPECT_EQ(recordOf(Back, "ComplexValues").Size, Record.Size);
    ASSERT_TRUE(Library.findPrototype("transform"));
    for (const char *Invalid :
         {"typedef long double _Complex Unsupported;",
          "typedef _Complex Unsupported;",
          "typedef unsigned float _Complex Unsupported;",
          "typedef float double _Complex Unsupported;",
          "typedef float _Complex _Complex Unsupported;",
          "struct Invalid { CF field : 2; };", "enum Invalid : CD { item };",
          "typedef int Invalid[(CF)4];",
          "CD transform(CF input, const CD *other); "
          "double transform(CF input, const CD *other);"}) {
      SCOPED_TRACE(Invalid);
      EXPECT_FALSE(parseCTypes(Invalid, Library).ok());
      EXPECT_EQ(renderTypes(Library, {}, {}), Text);
    }
  }
}

TEST(TypeParse, TokenSpansKeepWhitespaceNumbersAndErrorPositions) {
  const std::vector<std::string> Spaces = {
      " ", "\t", "\r", "\v", "\f", " \t\r\v\f", std::string(4096, ' ')};
  for (DataModel Model :
       {DataModel::ILP32, DataModel::LP64, DataModel::LLP64}) {
    for (const std::string &Space : Spaces) {
      SCOPED_TRACE(int(Model));
      SCOPED_TRACE(Space.size());
      auto Library = parsed(
          Space + "#define WORD unsigned\r\n" + Space +
              "#pragma pack(push, 1)\n" + Space + "struct SPAN {" + Space +
              "char first;" + Space + "WORD values[0x2UL]; };\n" + Space +
              "#pragma pack(pop)\n" + Space + "int call(WORD value, ...);\n" +
              Space +
              "_Static_assert((1UL << 3) >= 8 && (0x20u >> 2) == 8 && "
              "0b10 == 2, \"number spans\");" +
              Space,
          {}, Model);
      const auto &Record = recordOf(Library, "SPAN");
      ASSERT_EQ(Record.Members.size(), 2u);
      EXPECT_EQ(Record.Members[1].BitOffset, 8u);
      EXPECT_EQ(Record.Size, 9u);
      const auto *Call = Library.findPrototype("call");
      ASSERT_NE(Call, nullptr);
      EXPECT_TRUE(Call->Variadic);
      const auto Before = renderTypes(Library, {}, {});
      for (llvm::StringRef Number : {"0x", "18446744073709551616ULL"}) {
        const std::string Text =
            "\r\n" + Space + "int bad[" + Number.str() + "];";
        const auto Read = parseCTypes(Text, Library);
        ASSERT_EQ(Read.Problems.size(), 1u);
        EXPECT_EQ(Read.Problems[0].Line, 2u);
        EXPECT_EQ(Read.Problems[0].Column, Space.size() + 9u);
        EXPECT_EQ(renderTypes(Library, {}, {}), Before);
      }
      const auto End =
          parseCTypes("\n" + Space + "int missing" + Space, Library);
      ASSERT_EQ(End.Problems.size(), 1u);
      EXPECT_EQ(End.Problems[0].Line, 2u);
      EXPECT_EQ(End.Problems[0].Column, Space.size() * 2 + 12u);
      EXPECT_EQ(renderTypes(Library, {}, {}), Before);
      const auto Macro = parseCTypes(
          "#define BAD MissingType\n" + Space + "BAD value;", Library);
      ASSERT_EQ(Macro.Problems.size(), 1u);
      EXPECT_EQ(Macro.Problems[0].Line, 2u);
      EXPECT_EQ(Macro.Problems[0].Column, Space.size() + 1u);
      EXPECT_EQ(renderTypes(Library, {}, {}), Before);
      EXPECT_TRUE(parseCTypes(Space, Library).ok());
      EXPECT_EQ(renderTypes(Library, {}, {}), Before);
    }
  }
}

TEST(TypeParse, IdentifierRunsKeepBoundariesAndSourcePositions) {
  for (DataModel Model :
       {DataModel::ILP32, DataModel::LP64, DataModel::LLP64}) {
    SCOPED_TRACE(int(Model));
    auto Library =
        parsed("#define WORD unsigned\n"
               "typedef WORD $Type_123;\r\n"
               "struct _Record9 {\t$Type_123 long_identifier_0123456789; };\n"
               "int _Call9($Type_123 $param0);\n"
               "_Static_assert(L'A' == 65 && u'A' == 65 && U'A' == 65 && "
               "u8'A' == 65, \"prefixes\");\n"
               "_Static_assert(sizeof(u\"abc\") == 8, \"UTF16\");\n"
               "_Static_assert(sizeof(U\"abc\") == 16, \"UTF32\");\n"
               "_Static_assert(sizeof(u8\"abc\") == 4, \"UTF8\");",
               {}, Model);
    const auto &Record = recordOf(Library, "_Record9");
    ASSERT_EQ(Record.Members.size(), 1u);
    EXPECT_EQ(Record.Members[0].Name, "long_identifier_0123456789");
    EXPECT_EQ(Record.Members[0].Type->Name, "$Type_123");
    const auto *Call = Library.findPrototype("_Call9");
    ASSERT_NE(Call, nullptr);
    ASSERT_EQ(Call->Params.size(), 1u);
    EXPECT_EQ(Call->Params[0].Name, "$param0");
    EXPECT_EQ(Call->Params[0].Type->Name, "$Type_123");
    const auto Before = renderTypes(Library, {}, {});
    for (llvm::StringRef Text :
         {"\n\tint long_identifier_0123456789@", "\n\tint $end9"}) {
      const auto Read = parseCTypes(Text, Library);
      ASSERT_EQ(Read.Problems.size(), 1u);
      EXPECT_EQ(Read.Problems[0].Line, 2u);
      const size_t Position = Text.contains('@') ? Text.find('@') : Text.size();
      EXPECT_EQ(Read.Problems[0].Column, Position - Text.rfind('\n'));
      EXPECT_EQ(renderTypes(Library, {}, {}), Before);
    }
    const auto Macro =
        parseCTypes("#define BAD UnknownType\n\tBAD value;", Library);
    ASSERT_EQ(Macro.Problems.size(), 1u);
    EXPECT_EQ(Macro.Problems[0].Line, 2u);
    EXPECT_EQ(Macro.Problems[0].Column, 2u);
    EXPECT_EQ(Macro.Problems[0].Message, "'UnknownType' names no type");
    EXPECT_EQ(renderTypes(Library, {}, {}), Before);
  }
}

TEST(TypeParse, ARefusedDeclarationLeavesTheLibraryAsItWas) {
  TypeLibrary Library(DataModel::LP64);
  ASSERT_TRUE(parseCTypes("struct KEPT { int value; }; int first(int a); "
                          "typedef int NUMBER;",
                          Library)
                  .ok());
  const auto Before = Library.types();
  const LocalType *Kept = Library.find("KEPT");
  std::vector<std::string> Order;
  for (const auto &Entry : Library.prototypes())
    Order.push_back(Entry.first().str());
  // It redefines one, adds types and functions, and then fails.
  EXPECT_FALSE(parseCTypes("struct KEPT { long other; }; struct NEW { int a; };"
                           "int second(void); int third(void); struct",
                           Library)
                   .ok());
  EXPECT_EQ(Library.types(), Before);
  EXPECT_EQ(Library.find("KEPT"), Kept);
  EXPECT_EQ(Library.find("NEW"), nullptr);
  EXPECT_EQ(Library.findPrototype("second"), nullptr);
  std::vector<std::string> After;
  for (const auto &Entry : Library.prototypes())
    After.push_back(Entry.first().str());
  EXPECT_EQ(After, Order);
  // What it took in the end reads as if nothing had been tried: the ordinal
  // the refused one held goes to the next.
  ASSERT_TRUE(parseCTypes("struct NEXT { int a; };", Library).ok());
  EXPECT_EQ(Library.find("NEXT")->Ordinal, Before.size() + 1);
  EXPECT_EQ(Library.size(), Before.size() + 1);
  // A type removed in a trial that fails comes back under its ordinal.
  {
    TypeLibrary::Trial Trial(Library);
    EXPECT_TRUE(Library.remove("KEPT"));
    EXPECT_EQ(Library.find("KEPT"), nullptr);
  }
  EXPECT_EQ(Library.find("KEPT"), Kept);
  EXPECT_EQ(Library.byOrdinal(Kept->Ordinal), Kept);
  // And what a kept one changed stays.
  {
    TypeLibrary::Trial Trial(Library);
    EXPECT_TRUE(Library.remove("NEXT"));
    Trial.keep();
  }
  EXPECT_EQ(Library.find("NEXT"), nullptr);
}

TEST(TypeParse, MacroReplacementsUseTheirOwnDeclarationRoles) {
  const llvm::StringRef Source = R"(
    #define API NTAPI
    #define NTAPI __cdecl
    #define QUAL __const__
    #define ATTR _declspec(noreturn)
    #define COUNT uint32_t
    ATTR void API Stop(QUAL COUNT *value, int UINT);
    #undef NTAPI
    #undef QUAL
    #define QUAL __volatile__
    COUNT API Read(QUAL COUNT *value);
  )";
  // NTAPI is a convention in its own right, but its replacement takes
  // precedence until #undef. A builtin alias can also be a parameter name.
  for (bool Header : {false, true}) {
    SCOPED_TRACE(Header);
    TypeLibrary Library(DataModel::ILP32);
    if (Header)
      ASSERT_FALSE(readFreshHeader(Source, Library));
    else
      ASSERT_TRUE(parseCTypes(Source, Library).ok());
    const auto *Stop = Library.findPrototype("Stop");
    const auto *Read = Library.findPrototype("Read");
    ASSERT_NE(Stop, nullptr);
    ASSERT_NE(Read, nullptr);
    EXPECT_EQ(Stop->Convention, CallingConvention::Cdecl);
    EXPECT_EQ(Read->Convention, CallingConvention::Stdcall);
    EXPECT_TRUE(Stop->NoReturn);
    EXPECT_FALSE(Read->NoReturn);
    ASSERT_EQ(Stop->Params.size(), 2u);
    ASSERT_EQ(Read->Params.size(), 1u);
    EXPECT_EQ(Stop->Params[1].Name, "UINT");
    const auto &First = Stop->Params[0].Type->Element;
    const auto &Second = Read->Params[0].Type->Element;
    ASSERT_NE(First, nullptr);
    ASSERT_NE(Second, nullptr);
    EXPECT_EQ(First->TheBuiltin, Builtin::UInt);
    EXPECT_TRUE(First->Const);
    EXPECT_FALSE(First->Volatile);
    EXPECT_TRUE(Second->Volatile);
    EXPECT_FALSE(Second->Const);
  }
}

TEST(TypeParse, StorageQualifiersKeepDeclaratorsAndKeywordBoundaries) {
  for (DataModel Model :
       {DataModel::ILP32, DataModel::LP64, DataModel::LLP64}) {
    SCOPED_TRACE(int(Model));
    TypeLibrary Library = parsed(R"(
      #define INLINE_API NTKERNELAPI __forceinline
      typedef unsigned int __forceinline_count;
      struct Entry { unsigned int inline_count; };
      INLINE_API const struct Entry * __stdcall Inspect(
          const struct Entry * __restrict _Nonnull item,
          __forceinline_count count);
      static inline unsigned int __forceinline_suffix(unsigned int _NullableX);
      typedef void *P;
      typedef P __ptr32 P32;
      typedef P __ptr64 P64;
      _Static_assert(sizeof(P32) == 4, "explicit narrow pointer");
      _Static_assert(sizeof(P64) == 8, "explicit wide pointer");
    )",
                                 {}, Model);
    const auto *Inspect = Library.findPrototype("Inspect");
    ASSERT_NE(Inspect, nullptr);
    ASSERT_EQ(Inspect->Params.size(), 2u);
    EXPECT_EQ(Inspect->Params[0].Name, "item");
    EXPECT_EQ(Inspect->Params[1].Name, "count");
    EXPECT_EQ(Inspect->Params[1].Type->Name, "__forceinline_count");
    EXPECT_EQ(Inspect->Convention, Model == DataModel::ILP32
                                       ? CallingConvention::Stdcall
                                       : CallingConvention::Unspecified);
    ASSERT_EQ(Inspect->Return->Kind, TypeExprKind::Pointer);
    ASSERT_NE(Inspect->Return->Element, nullptr);
    EXPECT_TRUE(Inspect->Return->Element->Const);
    const auto *Suffix = Library.findPrototype("__forceinline_suffix");
    ASSERT_NE(Suffix, nullptr);
    ASSERT_EQ(Suffix->Params.size(), 1u);
    EXPECT_EQ(Suffix->Params[0].Name, "_NullableX");
    EXPECT_EQ(recordOf(Library, "Entry").Members.front().Name, "inline_count");

    // Similar words are identifiers, not storage annotations. A failed
    // declaration must not publish its preceding valid declaration either.
    const auto Before = Library.prototypes().size();
    const auto Rejected =
        parseCTypes("int Prior(void);\nInline int Broken(void);", Library);
    ASSERT_EQ(Rejected.Problems.size(), 1u);
    EXPECT_EQ(Rejected.Problems[0].Line, 2u);
    EXPECT_EQ(Rejected.Problems[0].Column, 1u);
    EXPECT_EQ(Rejected.Problems[0].Message, "'Inline' names no type");
    EXPECT_EQ(Library.prototypes().size(), Before);
    EXPECT_EQ(Library.findPrototype("Prior"), nullptr);
  }
}

TEST(TypeParse, NamedSpecifiersKeepPrecedenceAndUnknownWordPositions) {
  for (DataModel Model :
       {DataModel::ILP32, DataModel::LP64, DataModel::LLP64}) {
    SCOPED_TRACE(int(Model));
    auto Library = parsed(R"(
      typedef unsigned short size_t;
      typedef unsigned int va_list;
      typedef unsigned char uint64_t;
      struct Entry { int value; };
      enum Mode { First, Second };
      Entry *Inspect(size_t count, va_list arguments, uint64_t bits, Mode mode);
    )",
                          {}, Model);
    const auto *Inspect = Library.findPrototype("Inspect");
    ASSERT_NE(Inspect, nullptr);
    ASSERT_EQ(Inspect->Params.size(), 4u);
    ASSERT_EQ(Inspect->Return->Kind, TypeExprKind::Pointer);
    ASSERT_NE(Inspect->Return->Element, nullptr);
    EXPECT_EQ(Inspect->Return->Element->NamedKind, TypeKind::Struct);
    // Declared size_t and va_list keep their names. The parser's fixed
    // builtin spellings retain precedence even if a header redeclares one.
    EXPECT_EQ(Inspect->Params[0].Type->Name, "size_t");
    EXPECT_EQ(Library.sizeOf(*Inspect->Params[0].Type), 2u);
    EXPECT_EQ(Inspect->Params[1].Type->Name, "va_list");
    EXPECT_EQ(Library.sizeOf(*Inspect->Params[1].Type), 4u);
    EXPECT_EQ(Inspect->Params[2].Type->Kind, TypeExprKind::Builtin);
    EXPECT_EQ(Inspect->Params[2].Type->TheBuiltin, Builtin::ULongLong);
    EXPECT_EQ(Inspect->Params[3].Type->NamedKind, TypeKind::Enum);

    ParseOptions Going;
    Going.KeepGoing = true;
    const auto Read = parseCTypes("int Before(void);\n  Missing Broken(void);\n"
                                  "int After(size_t count);",
                                  Library, Going);
    ASSERT_EQ(Read.Problems.size(), 1u);
    EXPECT_EQ(Read.Problems[0].Line, 2u);
    EXPECT_EQ(Read.Problems[0].Column, 3u);
    EXPECT_EQ(Read.Problems[0].Message, "'Missing' names no type");
    EXPECT_NE(Library.findPrototype("Before"), nullptr);
    EXPECT_NE(Library.findPrototype("After"), nullptr);
    EXPECT_EQ(Library.findPrototype("Broken"), nullptr);

    TypeLibrary Defaults(Model);
    const auto Fallback = parseFunctionDeclaration(
        "size_t Inspect(uintptr_t address, va_list arguments)", Defaults);
    ASSERT_TRUE(Fallback.ok());
    EXPECT_EQ(Defaults.sizeOf(*Fallback.Function->Return), pointerBytes(Model));
    EXPECT_EQ(Fallback.Function->Params[1].Type->Kind, TypeExprKind::Pointer);
    const unsigned Own = Defaults.builtinBytes(Builtin::LongDouble);
    const auto Other = exactLongDoubleName(Own == 8 ? 16 : 8);
    const auto WrongSize =
        parseCTypes("\n" + Other + " BadLong(void);\nint AfterLong(void);",
                    Defaults, Going);
    ASSERT_EQ(WrongSize.Problems.size(), 1u);
    EXPECT_EQ(WrongSize.Problems[0].Line, 2u);
    EXPECT_EQ(WrongSize.Problems[0].Column, 1u);
    EXPECT_NE(WrongSize.Problems[0].Message.find("is a long double of"),
              std::string::npos);
    EXPECT_NE(Defaults.findPrototype("AfterLong"), nullptr);
    if (Model == DataModel::LP64) {
      const auto Refused =
          parseCTypes("va_list Bad(void);\nint After(void);", Defaults, Going);
      ASSERT_EQ(Refused.Problems.size(), 1u);
      EXPECT_EQ(Refused.Problems[0].Line, 1u);
      EXPECT_EQ(Refused.Problems[0].Column, 1u);
      EXPECT_EQ(Refused.Problems[0].Message,
                "__builtin_va_list of an LP64 target is a record local "
                "types do not know");
      EXPECT_NE(Defaults.findPrototype("After"), nullptr);
    }
  }
}

TEST(TypeParse, GrowingTokenStreamsKeepMacroValuesSpellingAndSourceOrder) {
  constexpr unsigned Count = 256;
  for (DataModel Model :
       {DataModel::ILP32, DataModel::LP64, DataModel::LLP64}) {
    SCOPED_TRACE(int(Model));
    std::string Source = "#pragma neverd_header(\"growth.h\")\n"
                         "#define BOUND 3\n#define WORD unsigned short\n";
    for (unsigned I = 0; I < Count; ++I) {
      if (I == Count / 2)
        Source += "#undef BOUND\n#define BOUND 5\n";
      const auto Index = std::to_string(I);
      Source += "struct Entry" + Index + " { WORD field" + Index +
                "[BOUND]; char wide[sizeof(L\"A\")]; };\n"
                "struct Entry" +
                Index + " *Read" + Index + "(struct Entry" + Index +
                " *value);\n";
    }
    TypeLibrary Library(Model);
    const auto Result = parseCTypes(Source, Library);
    ASSERT_TRUE(Result.ok()) << Result.Problems.front().Message;
    ASSERT_EQ(Result.Types.size(), Count);
    ASSERT_EQ(Result.Prototypes.size(), Count);
    // Published names and headers must own their spelling after both the
    // token stream and its arena are destroyed and the source is overwritten.
    Source.assign(Source.size(), '!');
    for (unsigned I = 0; I < Count; ++I) {
      const auto Index = std::to_string(I);
      const auto Name = "Entry" + Index;
      SCOPED_TRACE(Name);
      EXPECT_EQ(Result.Types[I], Name);
      EXPECT_EQ(Result.Prototypes[I], "Read" + Index);
      const auto *Type = Library.find(Name);
      ASSERT_NE(Type, nullptr);
      EXPECT_EQ(Type->Header, "growth.h");
      const auto &Record = recordOf(Library, Name);
      ASSERT_EQ(Record.Members.size(), 2u);
      EXPECT_EQ(Record.Members[0].Name, "field" + Index);
      EXPECT_EQ(Record.Members[0].Type->Count, I < Count / 2 ? 3u : 5u);
      ASSERT_NE(Record.Members[0].Type->Element, nullptr);
      EXPECT_EQ(Record.Members[0].Type->Element->TheBuiltin, Builtin::UShort);
      EXPECT_EQ(Record.Members[1].Type->Count,
                2 * Library.builtinBytes(Builtin::WChar));
      const auto *Read = Library.findPrototype("Read" + Index);
      ASSERT_NE(Read, nullptr);
      ASSERT_EQ(Read->Params.size(), 1u);
      EXPECT_EQ(Read->Params[0].Name, "value");
      EXPECT_EQ(Read->Return->Element->Name, Name);
      EXPECT_EQ(Read->Params[0].Type->Element->Name, Name);
    }
  }
}

TEST(TypeParse, WideMacroValuesSurviveRedefinitionAndPackChanges) {
  const auto Library = parsed(R"(
    #define BIG 0x100000003ULL
    #define COUNT (BIG - 0x100000000ULL)
    #define ALIGNMENT 1
    #pragma pack(push, ALIGNMENT)
    struct Before { char a[COUNT]; unsigned int b; };
    #pragma pack(pop)
    #undef BIG
    #define BIG 0x100000005ULL
    struct After { char a[COUNT]; unsigned int b; };
    struct Characters { char a['D' - 'A']; };
  )");
  EXPECT_EQ(recordOf(Library, "Before").Size, 7u);
  EXPECT_EQ(recordOf(Library, "After").Size, 12u);
  EXPECT_EQ(recordOf(Library, "Characters").Size, 3u);
}

TEST(TypeParse, EmptyAndGrowingMacroReplacementsKeepDeclarations) {
  constexpr unsigned Fields = 96;
  constexpr unsigned Records = 24;
  for (DataModel Model :
       {DataModel::ILP32, DataModel::LP64, DataModel::LLP64}) {
    SCOPED_TRACE(int(Model));
    std::string Source = "#define EMPTY\n#define FIELDS ";
    for (unsigned I = 0; I < Fields; ++I)
      Source += "unsigned field" + std::to_string(I) + "; ";
    Source += "\n#define BODY EMPTY FIELDS char tail[sizeof(u\"hi\")];\n"
              "#define RECORD struct NAME { BODY };\nEMPTY\n";
    for (unsigned I = 0; I < Records; ++I)
      Source += "#define NAME Record" + std::to_string(I) +
                "\nEMPTY RECORD EMPTY\n#undef NAME\n";
    Source += "int Last(EMPTY unsigned value EMPTY); EMPTY";
    TypeLibrary Library(Model);
    const auto Read = parseCTypes(Source, Library);
    ASSERT_TRUE(Read.ok());
    ASSERT_EQ(Read.Types.size(), Records);
    ASSERT_EQ(Read.Prototypes.size(), 1u);
    Source.assign(Source.size(), '!');
    for (unsigned I = 0; I < Records; ++I) {
      const auto Name = "Record" + std::to_string(I);
      EXPECT_EQ(Read.Types[I], Name);
      const auto &Record = recordOf(Library, Name);
      ASSERT_EQ(Record.Members.size(), Fields + 1);
      for (unsigned J = 0; J < Fields; ++J) {
        EXPECT_EQ(Record.Members[J].Name, "field" + std::to_string(J));
        EXPECT_EQ(Record.Members[J].BitOffset, J * 32u);
        EXPECT_EQ(Record.Members[J].Type->TheBuiltin, Builtin::UInt);
      }
      EXPECT_EQ(Record.Members.back().Type->Count, 6u);
    }
    const auto *Last = Library.findPrototype("Last");
    ASSERT_NE(Last, nullptr);
    ASSERT_EQ(Last->Params.size(), 1u);
    EXPECT_EQ(Last->Params[0].Name, "value");
    EXPECT_EQ(Last->Params[0].Type->TheBuiltin, Builtin::UInt);

    const auto Before = renderTypes(Library, {}, {});
    const auto Bad = parseCTypes("#define EMPTY\nEMPTY @ EMPTY\n"
                                 "int After(void);\nEMPTY ` EMPTY",
                                 Library);
    ASSERT_EQ(Bad.Problems.size(), 2u);
    EXPECT_EQ(Bad.Problems[0].Line, 2u);
    EXPECT_EQ(Bad.Problems[0].Column, 7u);
    EXPECT_EQ(Bad.Problems[1].Line, 4u);
    EXPECT_EQ(Bad.Problems[1].Column, 7u);
    EXPECT_EQ(renderTypes(Library, {}, {}), Before);
  }
}

TEST(TypeParse, LaysAStructureOutAsMSVC) {
  const TypeLibrary Library = parsed(R"(
    struct A { char c; int i; short s; };
    struct B { unsigned long a : 4; unsigned long b : 4; unsigned short c : 3;
               unsigned long d : 1; };
  )");
  const RecordDef &A = recordOf(Library, "A");
  EXPECT_EQ(shapeOf(A), "struct{c@0 i@4 s@8}");
  EXPECT_EQ(A.Size, 12u);
  // A bitfield of another size begins a unit of its own.
  const RecordDef &B = recordOf(Library, "B");
  EXPECT_EQ(shapeOf(B), "struct{a@0b:4 b@4b:4 c@32b:3 d@64b:1}");
  EXPECT_EQ(B.Size, 12u);
}

TEST(TypeParse, ReportsForwardRecordsWithoutInventingTheirLayout) {
  TypeLibrary Library;
  const auto Read = parseCTypes(R"(
    struct Handle;
    union Entry;
    typedef struct Handle *HANDLE;
    void Use(HANDLE Value, union Entry *Item);
  )",
                                Library);
  ASSERT_TRUE(Read.Problems.empty());
  EXPECT_EQ(Read.Types,
            (std::vector<std::string>{"Handle", "Entry", "HANDLE"}));
  EXPECT_FALSE(recordOf(Library, "Handle").Defined);
  EXPECT_FALSE(recordOf(Library, "Entry").Defined);
  EXPECT_FALSE(Library.sizeOf(*makeNamed("Handle", TypeKind::Struct)));
  EXPECT_EQ(Library.sizeOf(*makeNamed("HANDLE", TypeKind::Typedef)), 8u);
  RenderOptions Options;
  Options.Prototypes = true;
  TypeLibrary Restored;
  const auto Again = parseCTypes(renderTypes(Library, {}, Options), Restored);
  ASSERT_TRUE(Again.Problems.empty());
  EXPECT_TRUE(llvm::is_contained(Again.Types, "Handle"));
  EXPECT_TRUE(llvm::is_contained(Again.Types, "Entry"));
  EXPECT_FALSE(recordOf(Restored, "Handle").Defined);
  EXPECT_FALSE(Restored.sizeOf(*makeNamed("Handle", TypeKind::Struct)));
  ASSERT_NE(Restored.findPrototype("Use"), nullptr);
  EXPECT_EQ(Restored.findPrototype("Use")->Params.size(), 2u);
}

TEST(TypeParse, ADeclarationReadsItsOwnPrototypeAndLeavesTheLibrarys) {
  const TypeLibrary Library = parsed(R"(
    typedef struct _DEV { unsigned short Type, Size; } DEV, *PDEV;
    int Dispatch(void);
  )");
  const FunctionDef *Before = Library.findPrototype("Dispatch");
  const LocalType *Dev = Library.find("_DEV");
  ASSERT_NE(Before, nullptr);
  ASSERT_NE(Dev, nullptr);
  // The text's own prototype answers its name, not the library's of it.
  const FunctionDeclaration Read =
      parseFunctionDeclaration("long Dispatch(PDEV Device)", Library);
  ASSERT_TRUE(Read.ok()) << Read.Problems.front().Message;
  ASSERT_EQ(Read.Function->Params.size(), 1u);
  EXPECT_EQ(Library.findPrototype("Dispatch"), Before);
  EXPECT_TRUE(Before->Params.empty());
  // A routine the text declares twice reads against its first declaration.
  const FunctionDeclaration Twice =
      parseFunctionDeclaration("int Twice(void); long Twice(int x)", Library);
  ASSERT_FALSE(Twice.ok());
  EXPECT_NE(Twice.Problems.front().Message.find("declared again"),
            std::string::npos)
      << Twice.Problems.front().Message;
  // One that defines a type reads as it always did, the type defined, and
  // the library keeps its own.
  const FunctionDeclaration Defines =
      parseFunctionDeclaration("int f(struct _DEV { int a; } *d)", Library);
  ASSERT_FALSE(Defines.ok());
  EXPECT_EQ(Defines.Problems.front().Message,
            "the declaration defines _DEV again; a function's declaration "
            "only uses types");
  const FunctionDeclaration Measures = parseFunctionDeclaration(
      "int g(struct S2 { int a; } x, char b[sizeof(struct S2)])", Library);
  ASSERT_FALSE(Measures.ok());
  EXPECT_EQ(Measures.Problems.front().Message,
            "S2 is not a local type; declare it among the local types first");
  EXPECT_EQ(Library.find("_DEV"), Dev);
  EXPECT_EQ(Library.find("S2"), nullptr);
}

TEST(TypeParse, ReadsOneFunctionsDeclarationAgainstTheLibrary) {
  // IDA's Y: one declaration, its semicolon optional, of the library's types.
  const TypeLibrary Library = parsed(R"(
    typedef struct _DEV { unsigned short Type, Size; } DEV, *PDEV;
    enum MODE { Kernel, User };
  )");
  const size_t Types = Library.types().size();
  FunctionDeclaration Read = parseFunctionDeclaration(
      "long __stdcall Dispatch(PDEV Device, enum MODE Mode, void *Irp)",
      Library);
  ASSERT_TRUE(Read.ok()) << Read.Problems.front().Message;
  EXPECT_EQ(Read.Name, "Dispatch");
  ASSERT_EQ(Read.Function->Params.size(), 3u);
  EXPECT_EQ(Read.Function->Params[0].Name, "Device");
  // As 64-bit x86 ignores __stdcall, so does a 64-bit library.
  EXPECT_EQ(Read.Function->Convention, CallingConvention::Unspecified);
  EXPECT_TRUE(
      parseFunctionDeclaration("void f(struct _DEV *d);", Library).ok());
  // A definition's line, as the decompiler prints it, reads too.
  EXPECT_TRUE(parseFunctionDeclaration("int f(DEV *d) {}", Library).ok());
  // Reading changes nothing.
  EXPECT_EQ(Library.types().size(), Types);
  EXPECT_EQ(Library.findPrototype("Dispatch"), nullptr);

  const auto problem = [&](llvm::StringRef Source) {
    const FunctionDeclaration Bad = parseFunctionDeclaration(Source, Library);
    EXPECT_FALSE(Bad.ok()) << Source.str();
    EXPECT_FALSE(Bad.Function) << Source.str();
    return Bad.Problems.empty() ? std::string()
                                : std::to_string(Bad.Problems.front().Column) +
                                      ": " + Bad.Problems.front().Message;
  };
  EXPECT_EQ(problem("int f(NOPE x)"), "7: 'NOPE' names no type");
  // C lets a declaration name a structure before it is defined; the library
  // must define it.
  EXPECT_NE(problem("int f(struct NOPE *x)").find("NOPE is not a local type"),
            std::string::npos);
  EXPECT_NE(problem("int f(struct NEW { int a; } *x)").find("NEW"),
            std::string::npos);
  EXPECT_NE(problem("int f(void); int g(void)").find("declare one"),
            std::string::npos);
  EXPECT_NE(problem("typedef int T").find("declares no function"),
            std::string::npos);
  EXPECT_NE(problem("int f(int a").find("expected ')'"), std::string::npos);
}

TEST(TypeParse, QualifiedTemplateReferencesKeepTheCatalogIdentity) {
  auto Library = parsed("struct Layout { unsigned long long value; };");
  const std::vector<std::string> Names = {
      "sample::Box<sample::Pair<unsigned long, const char *>, 3>",
      "sample::Box<sample::Pair<unsigned long, const char *>, 3>::Node",
      "sample::Callback<void (*)(int, sample::Node *), sample::Mode::Fast>",
      "sample::Grid<sample::Box<int>, -2, true>",
      "sample::Box<sample::Box<int> >",
      "sample::Words<' ', '>'>"};
  for (const auto &Name : Names) {
    LocalType Type = *Library.find("Layout");
    Type.Name = Name;
    Library.define(std::move(Type));
  }
  const std::vector<std::string> Inputs = {
      "::sample :: Box < sample::Pair<unsigned long,const char*>,3 >",
      "sample::Box<sample::Pair<unsigned long, const char*>, 3>::Node",
      "sample::Callback<void(*)(int,sample::Node*),sample::Mode::Fast>",
      "sample::Grid<sample::Box<int>,-2,true>",
      "sample::Box<sample::Box<int>>",
      "sample::Words< ' ', '>' >"};
  for (size_t I = 0; I < Inputs.size(); ++I) {
    for (const std::string Prefix : {"", "struct "}) {
      const auto Read = parseFunctionDeclaration(
          "void inspect(" + Prefix + Inputs[I] + " const *object)", Library);
      ASSERT_TRUE(Read.ok())
          << Inputs[I] << ": " << Read.Problems.front().Message;
      ASSERT_EQ(Read.Function->Params.size(), 1u);
      const auto &Type = Read.Function->Params[0].Type;
      ASSERT_EQ(Type->Kind, TypeExprKind::Pointer);
      EXPECT_EQ(Type->Element->Name, Names[I]);
      EXPECT_TRUE(Type->Element->Const);
    }
  }
  for (llvm::StringRef Bad :
       {"sample::Missing<int> *", "sample::Grid<sample::Box<int>,-2,false> *",
        "sample::Grid<sample::Box<int>,-2,true>> *",
        "sample::Grid<sample::Box<int>,-2,true *", "sample: :Grid<int> *",
        "sample::Words<'','>'> *"}) {
    EXPECT_FALSE(
        parseFunctionDeclaration("void inspect(" + Bad.str() + ")", Library)
            .ok())
        << Bad.str();
  }
  EXPECT_EQ(Library.size(), Names.size() + 1);
}

TEST(TypeParse, TemplateIndexObservesReplacementRemovalTrialsAndCopies) {
  auto Library = parsed("struct Layout { unsigned long long value; };");
  LocalType Type = *Library.find("Layout");
  Type.Name = "sample::Box<int, 3>";
  Library.define(Type);
  const auto Read = [](const TypeLibrary &Library) {
    return parseFunctionDeclaration("void inspect(sample :: Box<int,3> *)",
                                    Library)
        .ok();
  };
  ASSERT_TRUE(Read(Library));
  auto Copy = Library;
  {
    TypeLibrary::Trial Trial(Library);
    EXPECT_TRUE(Library.remove(Type.Name));
    EXPECT_FALSE(Read(Library));
  }
  ASSERT_TRUE(Read(Library));
  {
    TypeLibrary::Trial Trial(Library);
    Type.Name = "sample :: Box<int,3>";
    Library.define(Type);
    EXPECT_FALSE(Read(Library))
        << "a spelling shared by two declarations is ambiguous";
  }
  EXPECT_TRUE(Read(Library));
  EXPECT_TRUE(Read(Copy));
  Library.remove("sample::Box<int, 3>");
  EXPECT_FALSE(Read(Library));
  EXPECT_TRUE(Read(Copy));
  Type.Name = "sample::Box<int, 3>";
  Library.define(Type);
  Library.define(Type);
  EXPECT_TRUE(Read(Library));
  llvm::StringMap<std::string> Aliases{{"Projected", Type.Name}};
  ParseOptions Options;
  Options.TypeNames = &Aliases;
  const auto Aliased = parseFunctionDeclaration(
      "void inspect(Projected *Projected)", Library, Options);
  ASSERT_TRUE(Aliased.ok());
  EXPECT_EQ(Aliased.Function->Params[0].Type->Element->Name, Type.Name);
  EXPECT_EQ(Aliased.Function->Params[0].Name, "Projected");
  RenderOptions Spelling;
  Spelling.SourceTypeNames = true;
  const auto Text =
      spellType(Library, *makeFunction(Aliased.Function), "inspect", Spelling);
  EXPECT_NE(Text.find(Type.Name), std::string::npos);
  EXPECT_TRUE(parseFunctionDeclaration(Text, Library).ok()) << Text;
}

TEST(TypeParse, TemplateIndexReadsWhatIsDefinedLater) {
  auto Library = parsed("struct Layout { unsigned long long value; };");
  const auto Define = [&](std::string Name) {
    LocalType Type = *Library.find("Layout");
    Type.Name = std::move(Name);
    Library.define(std::move(Type));
  };
  const auto Found = [&](llvm::StringRef Spelling) -> std::string {
    const LocalType *Type = Library.findCxxType(Spelling);
    return Type ? Type->Name : "none";
  };
  // One goes before any such name is asked for.
  Define("sample::Gone");
  Library.remove("sample::Gone");
  Define("sample::First<int>");
  EXPECT_EQ(Found("sample :: First< int >"), "sample::First<int>");
  EXPECT_EQ(Found("sample :: Gone"), "none");
  Define("sample::Second");
  EXPECT_EQ(Found("sample :: Second"), "sample::Second");
  {
    TypeLibrary::Trial Trial(Library);
    Define("sample::Tried");
    EXPECT_EQ(Found("sample :: Tried"), "sample::Tried");
    Library.remove("sample::Second");
    EXPECT_EQ(Found("sample :: Second"), "none");
  }
  EXPECT_EQ(Found("sample :: Tried"), "none");
  EXPECT_EQ(Found("sample :: Second"), "sample::Second");
  // This one has the ordinal the tried one had.
  Define("sample::Later");
  EXPECT_EQ(Found("sample :: Later"), "sample::Later");
  EXPECT_EQ(Found("sample :: Tried"), "none");
}

TEST(TypeParse, PunctuationKeepsOperatorsDeclaratorsAndErrorPositions) {
  for (const auto Model :
       {DataModel::ILP32, DataModel::LP64, DataModel::LLP64}) {
    ParseOptions Options;
    Options.Lang = Language::Cpp;
    auto Library = parsed(R"(
#define SHIFT 8
struct Pair { int value; unsigned bits:3; };
struct Box { struct Pair pair; int slots[SHIFT >> 1]; };
_Static_assert((3 << 2) == 12 && (SHIFT >> 1) == 4, "shifts");
_Static_assert(2 <= 3 && 4 >= 4 && 1 < 2 && 3 > 2, "relations");
_Static_assert(1 != 2 && !0 && (0 || 1), "logical");
_Static_assert(((~0 & 255) ^ 3 | 16) == 252, "bitwise");
_Static_assert(17 / 4 == 4 && 17 % 4 == 1 && 2 + 3 * 4 - 1 == 13,
               "arithmetic");
_Static_assert((0 ? 2 : 3) == 3, "conditional");
_Static_assert(sizeof(((struct Box *)0)->slots) == 16, "arrow");
_Static_assert(__builtin_offsetof(struct Box, pair.value) == 0, "dot");
int vendor::Dispatch(int (*callback)(int), const struct Box *box, ...);
)",
                          Options, Model);
    EXPECT_EQ(recordOf(Library, "Box").Size, 24u);
    const auto *Function = Library.findPrototype("vendor::Dispatch");
    ASSERT_NE(Function, nullptr);
    EXPECT_TRUE(Function->Variadic);
    ASSERT_EQ(Function->Params.size(), 2u);
    EXPECT_EQ(Function->Params[0].Name, "callback");
    EXPECT_EQ(Function->Params[1].Name, "box");
    const auto Before = renderTypes(Library, {}, {});
    for (llvm::StringRef Bad :
         {"struct Bad { int field; @ };", "int Broken(int value, ....);",
          "struct Bad { int field; .. };"}) {
      const auto Result = parseCTypes(Bad, Library, Options);
      ASSERT_FALSE(Result.ok()) << Bad.str();
      EXPECT_EQ(renderTypes(Library, {}, {}), Before);
      EXPECT_EQ(Library.findPrototype("Broken"), nullptr);
      if (Bad.contains('@')) {
        EXPECT_EQ(Result.Problems.front().Line, 1u);
        EXPECT_EQ(Result.Problems.front().Column, Bad.find('@') + 1);
      }
    }
  }
}

TEST(TypeParse, ExpandedSpellingsSurviveDirectivesAndTheInput) {
  TypeLibrary Library(DataModel::ILP32);
  std::string Source = R"(
#pragma neverd_header("vendor/expanded_types.h")
#pragma neverd_default_calling_convention(__stdcall)
#define WORD unsigned \
int
#define RECORD FirstRecordWithAnExpandedName
#define MEMBER MemberWithAnExpandedName
#define LINK_NAME "external_expanded" "_routine"
#pragma pack(push, saved_layout, 1)
struct RECORD { char Lead; WORD MEMBER; };
int ExpandedRoutine(struct RECORD *Argument) __asm__(LINK_NAME);
#undef WORD
#undef RECORD
#undef MEMBER
#undef LINK_NAME
#define WORD unsigned long long
#define RECORD SecondRecordWithAnExpandedName
#define MEMBER ReplacementMemberWithAnExpandedName
#pragma pack(pop, saved_layout)
#pragma neverd_header("vendor/replacement_types.h")
struct RECORD { char Lead; WORD MEMBER; };
#undef WORD
#undef RECORD
#undef MEMBER
)";
  const auto Result = parseCTypes(Source, Library);
  ASSERT_TRUE(Result.ok());
  // The library owns its names, headers and prototypes after the lexer,
  // macro table, spelling arena and caller's input have all gone away.
  Source.assign(Source.size(), '#');
  EXPECT_EQ(shapeOf(recordOf(Library, "FirstRecordWithAnExpandedName")),
            "struct{Lead@0 MemberWithAnExpandedName@1}");
  EXPECT_EQ(shapeOf(recordOf(Library, "SecondRecordWithAnExpandedName")),
            "struct{Lead@0 ReplacementMemberWithAnExpandedName@8}");
  EXPECT_EQ(Library.find("FirstRecordWithAnExpandedName")->Header,
            "vendor/expanded_types.h");
  EXPECT_EQ(Library.find("SecondRecordWithAnExpandedName")->Header,
            "vendor/replacement_types.h");
  EXPECT_TRUE(
      llvm::is_contained(Result.Types, "FirstRecordWithAnExpandedName"));
  for (const char *Name : {"ExpandedRoutine", "external_expanded_routine"}) {
    const auto *Function = Library.findPrototype(Name);
    ASSERT_NE(Function, nullptr) << Name;
    ASSERT_EQ(Function->Params.size(), 1u);
    EXPECT_EQ(Function->Params[0].Name, "Argument");
    EXPECT_EQ(Function->Convention, CallingConvention::Stdcall);
  }
}

TEST(TypeParse, MacroExpansionKeepsItsDepthBoundaryAndInvocationPosition) {
  const unsigned Limit = neverd::limits::types::kCTypeParserExpandDepthLimit;
  const auto Chain = [](unsigned Last) {
    std::string Source;
    for (unsigned Index = 0; Index <= Last; ++Index)
      Source +=
          "#define M" + std::to_string(Index) + " " +
          (Index == Last ? "unsigned int" : "M" + std::to_string(Index + 1)) +
          "\n";
    return Source + "typedef M0 Expanded;\n";
  };
  TypeLibrary Library;
  const auto Allowed = parseCTypes(Chain(Limit), Library);
  ASSERT_TRUE(Allowed.ok());
  ASSERT_NE(Library.find("Expanded"), nullptr);

  TypeLibrary TooDeep;
  const auto Refused = parseCTypes(Chain(Limit + 1), TooDeep);
  ASSERT_EQ(Refused.Problems.size(), 1u);
  EXPECT_EQ(Refused.Problems[0].Line, Limit + 3);
  EXPECT_EQ(Refused.Problems[0].Column, 9u);
  EXPECT_EQ(TooDeep.find("Expanded"), nullptr);

  const auto Cycle = parseCTypes("#define FIRST SECOND\n#define SECOND FIRST\n"
                                 "typedef FIRST Cyclic;\n",
                                 Library);
  ASSERT_EQ(Cycle.Problems.size(), 1u);
  EXPECT_EQ(Cycle.Problems[0].Line, 3u);
  EXPECT_EQ(Cycle.Problems[0].Column, 9u);
  EXPECT_EQ(Library.find("Cyclic"), nullptr);
  EXPECT_NE(Library.find("Expanded"), nullptr);
}

TEST(TypeParse, ExpandedDiagnosticsOwnTheirTextAndInvocationPosition) {
  TypeLibrary Library;
  std::string Source = "#define UNKNOWN ALongTypeThatWasNeverDeclared\n"
                       "struct Invalid {\n  UNKNOWN Member;\n};\n"
                       "#undef UNKNOWN\n";
  const auto Result = parseCTypes(Source, Library);
  Source.assign(Source.size(), '#');
  ASSERT_EQ(Result.Problems.size(), 1u);
  EXPECT_EQ(Result.Problems[0].Line, 3u);
  EXPECT_EQ(Result.Problems[0].Column, 3u);
  EXPECT_EQ(Result.Problems[0].Message,
            "'ALongTypeThatWasNeverDeclared' names no type");
  EXPECT_EQ(Library.find("Invalid"), nullptr);

  const auto Quoted =
      parseCTypes("#define MESSAGE \"expanded\\n\" \"diagnostic\"\n"
                  "_Static_assert(0, MESSAGE);\n#undef MESSAGE\n",
                  Library);
  ASSERT_EQ(Quoted.Problems.size(), 1u);
  EXPECT_EQ(Quoted.Problems[0].Line, 2u);
  EXPECT_EQ(Quoted.Problems[0].Message,
            "a static assertion fails: expanded\ndiagnostic");
}

TEST(TypeParse, InvalidMacroReplacementsFailAtTheirInvocation) {
  for (DataModel Model :
       {DataModel::ILP32, DataModel::LP64, DataModel::LLP64}) {
    SCOPED_TRACE(int(Model));
    for (llvm::StringRef Body : {"@ unsigned", "18446744073709551616", "0xG1",
                                 "\"unfinished", "/* unfinished"}) {
      SCOPED_TRACE(Body.str());
      TypeLibrary Library(Model);
      ASSERT_TRUE(parseCTypes("struct Kept { int value; };", Library).ok());
      const auto Before = renderTypes(Library, {}, {});
      const auto Direct = parseCTypes(Body, Library);
      ASSERT_FALSE(Direct.Problems.empty());
      const std::string Definition = "#define BAD " + Body.str() + "\n";
      for (llvm::StringRef Invocation : {"  BAD", "  ALIAS"}) {
        ParseOptions Options;
        Options.KeepGoing = true;
        const auto Result =
            parseCTypes(Definition + "#define ALIAS BAD\nint Before(void);\n" +
                            Invocation.str() + " Call(void);\nint After(void);",
                        Library, Options);
        ASSERT_EQ(Result.Problems.size(), 1u);
        EXPECT_EQ(Result.Problems[0].Line, 4u);
        EXPECT_EQ(Result.Problems[0].Column, 3u);
        EXPECT_EQ(Result.Problems[0].Message, Direct.Problems[0].Message);
        EXPECT_EQ(renderTypes(Library, {}, {}), Before);
      }
      const auto Declaration = parseFunctionDeclaration(
          Definition + "int Read(\n  BAD value);", Library);
      ASSERT_FALSE(Declaration.ok());
      ASSERT_EQ(Declaration.Problems.size(), 1u);
      EXPECT_EQ(Declaration.Problems[0].Line, 3u);
      EXPECT_EQ(Declaration.Problems[0].Column, 3u);
      EXPECT_EQ(Declaration.Problems[0].Message, Direct.Problems[0].Message);
      const auto Packing = parseCTypes(
          Definition + "#pragma pack(BAD)\nstruct Packed { int value; };",
          Library);
      EXPECT_FALSE(Packing.ok());
      EXPECT_EQ(renderTypes(Library, {}, {}), Before);

      // Unused replacements, later redefinitions and removal must not make
      // otherwise supported header declarations fail.
      ASSERT_TRUE(parseCTypes(Definition + "int Unused(void);", Library).ok());
      ASSERT_TRUE(parseCTypes(Definition + "#define BAD unsigned\n"
                                           "BAD Redefined(void);",
                              Library)
                      .ok());
      ASSERT_TRUE(parseCTypes(Definition +
                                  "#undef BAD\n"
                                  "typedef int BAD;\nBAD Removed(void);",
                              Library)
                      .ok());
    }
  }
}

TEST(TypeParse, OneDeclarationRetainsExpandedParameterNames) {
  const TypeLibrary Library;
  std::string Source =
      "#define PARAMETER unsigned long long ExpandedParameter\n"
      "int ExpandedFunction(PARAMETER)";
  const auto Result = parseFunctionDeclaration(Source, Library);
  Source.assign(Source.size(), '#');
  ASSERT_TRUE(Result.ok());
  EXPECT_EQ(Result.Name, "ExpandedFunction");
  ASSERT_EQ(Result.Function->Params.size(), 1u);
  EXPECT_EQ(Result.Function->Params[0].Name, "ExpandedParameter");
  ASSERT_TRUE(Result.Function->Params[0].Type);
  EXPECT_EQ(Result.Function->Params[0].Type->TheBuiltin, Builtin::ULongLong);
}

TEST(TypeParse, BitfieldsShareUnitsUnderItanium) {
  const TypeLibrary Library = parsed(
      "struct B { unsigned a : 4; unsigned short c : 3; unsigned d : 30; };",
      {}, DataModel::LP64);
  const RecordDef &B = recordOf(Library, "B");
  // c fits after a; d would cross a 32-bit unit and takes the next.
  EXPECT_EQ(shapeOf(B), "struct{a@0b:4 c@4b:3 d@32b:30}");
  EXPECT_EQ(B.Size, 8u);
}

TEST(TypeParse, ThirtyTwoBitRecordsLayOutAsTheirABISays) {
  // One declaration, three 32-bit ABIs: the i386 System V ABI packs the
  // bit-field into the byte after c and aligns long long and double to
  // four, Microsoft's compilers give the bit-field a unit of its own and
  // align them to eight, as ARM's do after packing the bit-field.
  const char *Source = "struct S { char c; unsigned int b : 4; long long q; "
                       "double d; short t; };";
  const RecordDef I386 = recordOf(
      parsed(Source, {}, DataModel::ILP32, RecordABI::I386SystemV), "S");
  EXPECT_EQ(shapeOf(I386), "struct{c@0 b@8b:4 q@4 d@12 t@20}");
  EXPECT_EQ(I386.Size, 24u);
  const RecordDef Microsoft =
      recordOf(parsed(Source, {}, DataModel::ILP32), "S");
  EXPECT_EQ(shapeOf(Microsoft), "struct{c@0 b@32b:4 q@8 d@16 t@24}");
  EXPECT_EQ(Microsoft.Size, 32u);
  const RecordDef ARM =
      recordOf(parsed(Source, {}, DataModel::ILP32, RecordABI::AAPCS32), "S");
  EXPECT_EQ(shapeOf(ARM), "struct{c@0 b@8b:4 q@8 d@16 t@24}");
  EXPECT_EQ(ARM.Size, 32u);

  // A long long bit-field spans two units of four bytes on i386, where
  // ARM's may not cross one of eight.
  const char *Wide =
      "struct W { char c[5]; unsigned long long x : 40; char after; };";
  const RecordDef I386Wide =
      recordOf(parsed(Wide, {}, DataModel::ILP32, RecordABI::I386SystemV), "W");
  EXPECT_EQ(shapeOf(I386Wide), "struct{c@0 x@40b:40 after@10}");
  EXPECT_EQ(I386Wide.Members[1].StorageBitOffset, 32u);
  EXPECT_EQ(I386Wide.Size, 12u);
  const RecordDef ARMWide =
      recordOf(parsed(Wide, {}, DataModel::ILP32, RecordABI::AAPCS32), "W");
  EXPECT_EQ(shapeOf(ARMWide), "struct{c@0 x@64b:40 after@13}");
  EXPECT_EQ(ARMWide.Size, 16u);
}

TEST(TypeParse, WideCharactersAndLongDoublesAreAsLargeAsTheTargetMakesThem) {
  // A data model says neither: wchar_t is Windows' 16-bit character and four
  // bytes elsewhere, and long double is a double to Microsoft's compilers,
  // ARM's, Apple's 64-bit ARM and Android's i386, the x87's 12 bytes on
  // i386 System V and 16 on the 64-bit System V targets.  Clang lays each
  // out so for its target.
  const char *Source =
      "struct L { char c; long double d; wchar_t w; char e; };";
  const auto layout = [&](DataModel Model, RecordABI ABI) {
    const RecordDef Record = recordOf(parsed(Source, {}, Model, ABI), "L");
    return shapeOf(Record) + " " + std::to_string(Record.Size);
  };
  EXPECT_EQ(layout(DataModel::ILP32, RecordABI::Microsoft),
            "struct{c@0 d@8 w@16 e@18} 24");
  EXPECT_EQ(layout(DataModel::LLP64, RecordABI::Microsoft),
            "struct{c@0 d@8 w@16 e@18} 24");
  EXPECT_EQ(layout(DataModel::ILP32, RecordABI::I386SystemV),
            "struct{c@0 d@4 w@16 e@20} 24");
  EXPECT_EQ(layout(DataModel::ILP32, RecordABI::AndroidI386),
            "struct{c@0 d@4 w@12 e@16} 20");
  EXPECT_EQ(layout(DataModel::ILP32, RecordABI::AAPCS32),
            "struct{c@0 d@8 w@16 e@20} 24");
  EXPECT_EQ(layout(DataModel::LP64, RecordABI::Itanium),
            "struct{c@0 d@16 w@32 e@36} 48");
  EXPECT_EQ(layout(DataModel::LP64, RecordABI::AppleARM64),
            "struct{c@0 d@8 w@16 e@20} 24");
  // MinGW's compilers lay Microsoft's records out with the x87's long
  // double, which on x86 aligns to four where a double aligns to eight.
  EXPECT_EQ(layout(DataModel::LLP64, RecordABI::MinGW64),
            "struct{c@0 d@16 w@32 e@34} 48");
  EXPECT_EQ(layout(DataModel::ILP32, RecordABI::MinGW32),
            "struct{c@0 d@4 w@16 e@18} 20");
}

TEST(TypeParse, ReadsAnonymousRecordsAndWindowsNames) {
  const TypeLibrary Library = parsed(R"(
    struct _THREAD_LIKE
    {
        ULONGLONG Header;                       // 0x00
        union                                   // 0x08
        {
            struct
            {
                ULONG AutoBoostActive : 1;      // 0x08 bit 0
                ULONG MiscSpare : 31;           // 0x08 bits 1..31
            };
            LONG MiscFlags;                     // 0x08
        };
        UCHAR Tail[3];                          // 0x0C
    };
  )");
  const RecordDef &Thread = recordOf(Library, "_THREAD_LIKE");
  EXPECT_EQ(shapeOf(Thread),
            "struct{Header@0 union@8{struct@0{AutoBoostActive@0b:1 "
            "MiscSpare@1b:31} MiscFlags@0} Tail@12}");
  EXPECT_EQ(Thread.Size, 16u);
}

TEST(TypeParse, ReadsMicrosoftsSizedIntegersAsIDAWritesThem) {
  // IDA's local types spell builtins by Microsoft's sized integers.
  const TypeLibrary Library = parsed(R"(
    struct _IDA_LIKE
    {
        unsigned __int8 Type;
        __int16 Size;
        unsigned int Flags;
        __int64 Count;
        unsigned __int64 Mask;
    };
  )");
  const RecordDef &Record = recordOf(Library, "_IDA_LIKE");
  EXPECT_EQ(shapeOf(Record), "struct{Type@0 Size@2 Flags@4 Count@8 Mask@16}");
  EXPECT_EQ(Record.Size, 24u);
  const auto builtinOf = [&](size_t Index) {
    return Record.Members[Index].Type->TheBuiltin;
  };
  EXPECT_EQ(builtinOf(0), Builtin::UChar);
  EXPECT_EQ(builtinOf(1), Builtin::Short);
  EXPECT_EQ(builtinOf(2), Builtin::UInt);
  EXPECT_EQ(builtinOf(3), Builtin::LongLong);
  EXPECT_EQ(builtinOf(4), Builtin::ULongLong);
}

TEST(TypeParse, MicrosoftSizedByteKeepsPlainCharIdentity) {
  // A same-width signed substitute conflicts with the native ARM64 volatile
  // byte intrinsics and changes compatibility with plain-char pointers.
  constexpr llvm::StringLiteral Source = R"(
    __int8 Plain(const volatile __int8 *Value);
    signed __int8 Signed(const volatile signed __int8 *Value);
    unsigned __int8 Unsigned(const volatile unsigned __int8 *Value);
    void Store(volatile __int8 *Where, __int8 Value);
  )";
  for (DataModel Model :
       {DataModel::ILP32, DataModel::LLP64, DataModel::LP64}) {
    const TypeLibrary Library = parsed(Source, {}, Model);
    const auto Check = [](const TypeLibrary &Types) {
      for (auto [Name, Expected] : {std::pair{"Plain", Builtin::Char},
                                    {"Signed", Builtin::SChar},
                                    {"Unsigned", Builtin::UChar}}) {
        const FunctionDef *Function = Types.findPrototype(Name);
        ASSERT_NE(Function, nullptr);
        ASSERT_TRUE(Function->Return);
        EXPECT_EQ(Function->Return->TheBuiltin, Expected) << Name;
        ASSERT_EQ(Function->Params.size(), 1u);
        const auto &Pointer = Function->Params.front().Type;
        ASSERT_TRUE(Pointer);
        ASSERT_EQ(Pointer->Kind, TypeExprKind::Pointer);
        ASSERT_TRUE(Pointer->Element);
        EXPECT_EQ(Pointer->Element->TheBuiltin, Expected) << Name;
        EXPECT_TRUE(Pointer->Element->Const);
        EXPECT_TRUE(Pointer->Element->Volatile);
      }
      const FunctionDef *Store = Types.findPrototype("Store");
      ASSERT_NE(Store, nullptr);
      ASSERT_EQ(Store->Params.size(), 2u);
      const auto &Pointer = Store->Params[0].Type;
      ASSERT_TRUE(Pointer && Pointer->Element);
      EXPECT_EQ(Pointer->Element->TheBuiltin, Builtin::Char);
      EXPECT_FALSE(Pointer->Element->Const);
      EXPECT_TRUE(Pointer->Element->Volatile);
      EXPECT_EQ(Store->Params[1].Type->TheBuiltin, Builtin::Char);
    };
    Check(Library);
    for (BuiltinSpelling Spelling :
         {BuiltinSpelling::Keywords, BuiltinSpelling::Windows,
          BuiltinSpelling::Portable}) {
      RenderOptions Options;
      Options.Prototypes = true;
      Options.Spelling = Spelling;
      const TypeLibrary Again =
          parsed(renderTypes(Library, {}, Options), {}, Model);
      Check(Again);
    }
  }
}

TEST(TypeParse, NestedDeclaratorsKeepBindingWidthsAndQualifiers) {
  for (DataModel Model :
       {DataModel::ILP32, DataModel::LP64, DataModel::LLP64}) {
    SCOPED_TRACE(int(Model));
    const TypeLibrary Library = parsed(R"(
      typedef int * const (__stdcall *Factory[3])(short, char * const *);
      typedef long (*(*Chooser)(int (*)(char)))[2][5];
      typedef int (* __ptr32 Narrow[2])(short);
      typedef int (* __ptr64 Wide[2])(short);
    )",
                                       {}, Model);
    const auto Check = [&](const TypeLibrary &Types) {
      const auto *Factory = Types.find("Factory");
      ASSERT_NE(Factory, nullptr);
      ASSERT_NE(Factory->Target, nullptr);
      const auto &Array = *Factory->Target;
      ASSERT_EQ(Array.Kind, TypeExprKind::Array);
      EXPECT_EQ(Array.Count, 3u);
      ASSERT_NE(Array.Element, nullptr);
      ASSERT_EQ(Array.Element->Kind, TypeExprKind::Pointer);
      ASSERT_NE(Array.Element->Element, nullptr);
      const auto &Call = Array.Element->Element->Function;
      ASSERT_NE(Call, nullptr);
      EXPECT_EQ(Call->Convention, Model == DataModel::ILP32
                                      ? CallingConvention::Stdcall
                                      : CallingConvention::Unspecified);
      ASSERT_NE(Call->Return, nullptr);
      EXPECT_EQ(Call->Return->Kind, TypeExprKind::Pointer);
      EXPECT_TRUE(Call->Return->Const);
      ASSERT_NE(Call->Return->Element, nullptr);
      EXPECT_EQ(Call->Return->Element->TheBuiltin, Builtin::Int);
      ASSERT_EQ(Call->Params.size(), 2u);
      EXPECT_EQ(Call->Params[0].Type->TheBuiltin, Builtin::Short);
      const auto &Parameter = Call->Params[1].Type;
      ASSERT_EQ(Parameter->Kind, TypeExprKind::Pointer);
      EXPECT_FALSE(Parameter->Const);
      ASSERT_NE(Parameter->Element, nullptr);
      EXPECT_EQ(Parameter->Element->Kind, TypeExprKind::Pointer);
      EXPECT_TRUE(Parameter->Element->Const);

      const auto *Chooser = Types.find("Chooser");
      ASSERT_NE(Chooser, nullptr);
      ASSERT_TRUE(Chooser->Target && Chooser->Target->Element);
      const auto &Select = Chooser->Target->Element->Function;
      ASSERT_NE(Select, nullptr);
      ASSERT_TRUE(Select->Return && Select->Return->Element);
      ASSERT_EQ(Select->Return->Kind, TypeExprKind::Pointer);
      const auto &Matrix = Select->Return->Element;
      EXPECT_EQ(Matrix->Count, 2u);
      ASSERT_NE(Matrix->Element, nullptr);
      EXPECT_EQ(Matrix->Element->Count, 5u);
      EXPECT_EQ(Types.sizeOf(*Matrix), 10 * Types.builtinBytes(Builtin::Long));
      ASSERT_EQ(Select->Params.size(), 1u);
      ASSERT_TRUE(Select->Params[0].Type && Select->Params[0].Type->Element);
      const auto &Callback = Select->Params[0].Type->Element->Function;
      ASSERT_NE(Callback, nullptr);
      ASSERT_EQ(Callback->Params.size(), 1u);
      EXPECT_EQ(Callback->Params[0].Type->TheBuiltin, Builtin::Char);

      EXPECT_EQ(Types.sizeOf(*makeNamed("Factory", TypeKind::Typedef)),
                3 * pointerBytes(Model));
      EXPECT_EQ(Types.sizeOf(*makeNamed("Narrow", TypeKind::Typedef)), 8u);
      EXPECT_EQ(Types.sizeOf(*makeNamed("Wide", TypeKind::Typedef)), 16u);
    };
    Check(Library);
    Check(parsed(renderTypes(Library, {}, {}), {}, Model));
  }
}

TEST(TypeParse, KeepsPackingAndDeclaredAlignment) {
  const TypeLibrary Library = parsed(R"(
    #pragma pack(push, 1)
    struct P { UCHAR a; ULONG b; USHORT c; };
    #pragma pack(pop)
    struct DECLSPEC_ALIGN(16) Q { ULONGLONG Next; };
    struct R { UCHAR a; struct Q q; };
  )");
  const RecordDef &P = recordOf(Library, "P");
  EXPECT_EQ(shapeOf(P), "struct{a@0 b@1 c@5}");
  EXPECT_EQ(P.Size, 7u);
  EXPECT_EQ(P.Pack, 1u);
  EXPECT_EQ(recordOf(Library, "Q").Size, 16u);
  EXPECT_EQ(recordOf(Library, "Q").Alignment, 16u);
  EXPECT_EQ(shapeOf(recordOf(Library, "R")), "struct{a@0 q@16}");
}

TEST(TypeParse, KeepsADeclaredAlignmentUnderPack) {
  // Microsoft's compiler lowers a type's declared alignment for no pack, as
  // clang's MSVC layout shows: x at 16 in a record of 32 bytes.
  const TypeLibrary Library = parsed(R"(
    typedef struct __declspec(align(16)) _M128A {
      ULONGLONG Low; LONGLONG High;
    } M128A;
    #pragma pack(push, 4)
    struct P4 { CHAR c; M128A x; };
    struct P4m { CHAR c; __declspec(align(8)) LONGLONG y; };
    struct P4n { CHAR c; ULONGLONG z; };
    #pragma pack(pop)
  )");
  EXPECT_EQ(shapeOf(recordOf(Library, "P4")), "struct{c@0 x@16}");
  EXPECT_EQ(recordOf(Library, "P4").Size, 32u);
  EXPECT_EQ(Library.alignOf(*makeNamed("P4", TypeKind::Struct)), 16u);
  EXPECT_EQ(shapeOf(recordOf(Library, "P4m")), "struct{c@0 y@8}");
  // A natural alignment the pack lowers.
  EXPECT_EQ(shapeOf(recordOf(Library, "P4n")), "struct{c@0 z@4}");
  EXPECT_EQ(recordOf(Library, "P4n").Size, 12u);
}

TEST(TypeParse, MicrosoftLegacyDeclspecKeepsAlignmentAndFunctionContracts) {
  for (auto Lang : {Language::C, Language::Cpp}) {
    ParseOptions Options;
    Options.Lang = Lang;
    for (auto Model : {DataModel::ILP32, DataModel::LLP64}) {
      const TypeLibrary Library = parsed(R"(
        typedef struct _declspec(align(16)) Block {
          unsigned long long words[2];
        } Block;
        #pragma pack(push, 1)
        struct Frame { char tag; Block block; char tail; };
        #pragma pack(pop)
        long _declspec(dllimport) __stdcall Read(Block *block, unsigned count);
        _declspec(noreturn) void __cdecl Stop(unsigned code);
        void _declspec(dllimport) Finish(void);
        unsigned _inline Count(const Block *block) {
          return (unsigned)block->words[0];
        }
      )",
                                         Options, Model, RecordABI::Microsoft);
      EXPECT_EQ(shapeOf(recordOf(Library, "Frame")),
                "struct{tag@0 block@16 tail@32}");
      EXPECT_EQ(recordOf(Library, "Frame").Size, 48u);
      EXPECT_EQ(recordOf(Library, "Block").Alignment, 16u);
      const auto *Read = Library.findPrototype("Read");
      ASSERT_NE(Read, nullptr);
      EXPECT_EQ(Read->Params.size(), 2u);
      EXPECT_EQ(Read->Convention, Model == DataModel::ILP32
                                      ? CallingConvention::Stdcall
                                      : CallingConvention::Unspecified);
      const auto *Stop = Library.findPrototype("Stop");
      ASSERT_NE(Stop, nullptr);
      EXPECT_TRUE(Stop->NoReturn);
      ASSERT_NE(Library.findPrototype("Finish"), nullptr);
      EXPECT_TRUE(Library.findPrototype("Finish")->Params.empty());
      EXPECT_EQ(Library.findPrototype("_declspec"), nullptr);
      ASSERT_NE(Library.findPrototype("Count"), nullptr);
      EXPECT_EQ(Library.findPrototype("Count")->Params.size(), 1u);
      EXPECT_EQ(Library.findPrototype("_inline"), nullptr);
    }
  }
}

TEST(TypeParse, MicrosoftLegacyDeclspecRejectsMalformedAttributes) {
  for (llvm::StringRef Source :
       {"struct _declspec(align()) Bad { int x; };",
        "_declspec(noreturn void Bad(void);",
        "typedef int Bad _declspec(vector_size(16));"}) {
    TypeLibrary Library(DataModel::LLP64);
    const auto Result = parseTypes(Source, Library, {});
    EXPECT_FALSE(Result.Problems.empty()) << Source.str();
    EXPECT_EQ(Library.find("Bad"), nullptr);
    EXPECT_EQ(Library.findPrototype("Bad"), nullptr);
  }
}

TEST(TypeParse, OnlyRetainedMembersImplyTheRecordAlignment) {
  const TypeLibrary Library =
      parsed(R"(
    struct Gap { unsigned int : 1; char tail; };
    union Choice { unsigned int : 1; char byte; };
    struct Named { unsigned int flag : 1; char tail; };
    #pragma pack(push, 2)
    struct Packed { unsigned int : 1; char tail; };
    struct Zero { unsigned int : 0; char tail; };
    #pragma pack(pop)
  )",
             {}, DataModel::LLP64, RecordABI::Microsoft);
  // An unnamed bitfield takes storage but leaves no member from which
  // alignOf could infer its alignment. A zero-width field takes none.
  const auto &Gap = recordOf(Library, "Gap");
  ASSERT_EQ(Gap.Members.size(), 1u);
  EXPECT_EQ(Gap.Members.front().BitOffset, 32u);
  EXPECT_EQ(Gap.Alignment, 4u);
  EXPECT_EQ(recordOf(Library, "Choice").Alignment, 4u);
  EXPECT_EQ(recordOf(Library, "Packed").Alignment, 2u);
  EXPECT_EQ(recordOf(Library, "Zero").Alignment, 0u);
  const auto &Named = recordOf(Library, "Named");
  EXPECT_EQ(Named.Alignment, 0u);
  EXPECT_EQ(Library.alignOf(Named), 4u);
}

TEST(TypeParse, RequiredAlignmentSurvivesContainingRecordsAndRoundTrips) {
  // Clang's Microsoft ABI puts nested at 16 and tail at 32, even when an
  // intermediate record has no explicit alignment attribute of its own.
  for (auto Model : {DataModel::LLP64, DataModel::ILP32}) {
    const TypeLibrary Library = parsed(R"(
      typedef struct __declspec(align(16)) Leaf {
        long long lo, hi;
      } Leaf;
      struct Wrapper { Leaf value; };
      struct __declspec(align(16)) Explicit { Leaf value; };
      union Choice { Leaf value; long long other; };
      typedef struct Wrapper Alias;
      #pragma pack(push, 4)
      struct Packed { char tag; Alias nested; char tail; };
      struct PackedExplicit { char tag; struct Explicit nested; char tail; };
      struct PackedUnion { char tag; union Choice nested; char tail; };
      struct PackedArray { char tag; Alias values[2]; char tail; };
      #pragma pack(pop)
      struct __declspec(align(4)) Weak { long long value; };
      struct Natural { long long value; };
      #pragma pack(push, 1)
      struct PackedWeak { char tag; struct Weak value; };
      struct PackedNatural { char tag; struct Natural value; };
      #pragma pack(pop)
    )",
                                       {}, Model, RecordABI::Microsoft);
    for (const char *Name : {"Packed", "PackedExplicit", "PackedUnion"}) {
      EXPECT_EQ(shapeOf(recordOf(Library, Name)),
                "struct{tag@0 nested@16 tail@32}");
      EXPECT_EQ(recordOf(Library, Name).Size, 48u);
      const auto RoundTrip =
          parsed(renderTypes(Library, {Library.find(Name)}, {}), {}, Model,
                 RecordABI::Microsoft);
      const RecordDef &Restored = recordOf(RoundTrip, Name);
      std::map<std::string, uint64_t> Offsets;
      for (const Member &Field : Restored.Members)
        Offsets[Field.Name] = Field.BitOffset;
      // The renderer may name padding bytes. The original fields retain
      // their offsets and the complete record retains its required align.
      EXPECT_EQ(Offsets.at("tag"), 0u);
      EXPECT_EQ(Offsets.at("nested"), 16u * 8);
      EXPECT_EQ(Offsets.at("tail"), 32u * 8);
      EXPECT_EQ(Restored.Size, 48u);
      EXPECT_EQ(Restored.Alignment, 16u);
    }
    EXPECT_EQ(shapeOf(recordOf(Library, "PackedArray")),
              "struct{tag@0 values@16 tail@48}");
    EXPECT_EQ(recordOf(Library, "PackedArray").Size, 64u);
    // An explicit alignment smaller than the natural one still makes the
    // type's full alignment required. An unannotated scalar wrapper packs.
    EXPECT_EQ(shapeOf(recordOf(Library, "PackedWeak")),
              "struct{tag@0 value@8}");
    EXPECT_EQ(recordOf(Library, "PackedWeak").Size, 16u);
    EXPECT_EQ(shapeOf(recordOf(Library, "PackedNatural")),
              "struct{tag@0 value@1}");
    EXPECT_EQ(recordOf(Library, "PackedNatural").Size, 9u);
  }
}

TEST(TypeParse, NamedPackingRestoresTheMatchingStackEntry) {
  TypeLibrary Library(DataModel::LLP64);
  const char *Source = R"(
    #pragma pack(8)
    #pragma pack(push, outer, 1)
    #pragma pack(push, inner, 2)
    #pragma pack(push, outer, 4)
    #pragma pack(show)
    struct Four { char c; long long value; };
    #pragma pack(pop, outer)
    struct Two { char c; long long value; };
    #pragma pack(pop, missing)
    struct StillTwo { char c; long long value; };
    #pragma pack(pop, outer)
    struct Eight { char c; long long value; };
    #pragma pack(push, saved)
    #pragma pack(1)
    #pragma pack(pop, saved, 4)
    struct Override { char c; long long value; };
    #pragma pack(pop, absent, 2)
    struct MissingOverride { char c; long long value; };
  )";
  ParseResult Read = parseCTypes(Source, Library);
  ASSERT_TRUE(Read.ok()) << Read.Problems.front().Message;
  EXPECT_EQ(recordOf(Library, "Four").Size, 12u);
  EXPECT_EQ(recordOf(Library, "Two").Size, 10u);
  EXPECT_EQ(recordOf(Library, "StillTwo").Size, 10u);
  EXPECT_EQ(recordOf(Library, "Eight").Size, 16u);
  EXPECT_EQ(recordOf(Library, "Override").Size, 12u);
  EXPECT_EQ(recordOf(Library, "MissingOverride").Size, 10u);
}

TEST(TypeParse, ReadsEnumerationsWithConstants) {
  const TypeLibrary Library = parsed(R"(
    enum E { A, B = 5, C, D = B << 2, F = -1, G = (int)0x80000000, H = C | 1 };
    enum Small : unsigned char { Low = 1, High = 0xFF };
  )");
  const LocalType *E = Library.find("E");
  ASSERT_TRUE(E && E->Enum);
  std::string Values;
  for (const Enumerator &Value : E->Enum->Values)
    Values += Value.Name + "=" + std::to_string(int64_t(Value.Value)) + " ";
  EXPECT_EQ(Values, "A=0 B=5 C=6 D=20 F=-1 G=-2147483648 H=7 ");
  EXPECT_EQ(Library.find("Small")->Enum->Underlying, Builtin::UChar);
}

TEST(TypeParse, ReadsTypedefsPrototypesAndFunctionPointers) {
  const TypeLibrary Library = parsed(R"(
    typedef struct _DEVICE { LONG (__stdcall *Dispatch)(struct _DEVICE *Self,
                                                         VOID *Irp);
                             struct _DEVICE *Next; } DEVICE, *PDEVICE;
    typedef VOID (NTAPI *PROUTINE)(PDEVICE Device);
    LONG NTAPI IoCallDevice(PDEVICE Device, ULONG Length, ...);
  )");
  EXPECT_EQ(Library.find("DEVICE")->Kind, TypeKind::Typedef);
  EXPECT_EQ(Library.find("PDEVICE")->Target->Kind, TypeExprKind::Pointer);
  const RecordDef &Device = recordOf(Library, "_DEVICE");
  EXPECT_EQ(shapeOf(Device), "struct{Dispatch@0 Next@8}");
  const TypeExpr &Dispatch = *Device.Members[0].Type;
  ASSERT_EQ(Dispatch.Kind, TypeExprKind::Pointer);
  ASSERT_EQ(Dispatch.Element->Kind, TypeExprKind::Function);
  // x64 compilers accept __stdcall and ignore it: no convention is kept.
  EXPECT_EQ(Dispatch.Element->Function->Convention,
            CallingConvention::Unspecified);
  EXPECT_EQ(Dispatch.Element->Function->Params[0].Name, "Self");

  const FunctionDef *Call = Library.findPrototype("IoCallDevice");
  ASSERT_NE(Call, nullptr);
  EXPECT_EQ(Call->Convention, CallingConvention::Unspecified);
  ASSERT_EQ(Call->Params.size(), 2u);
  EXPECT_EQ(Call->Params[1].Name, "Length");
  EXPECT_TRUE(Call->Variadic);
  EXPECT_EQ(Library.find("PROUTINE")->Target->Element->Kind,
            TypeExprKind::Function);

  // 32-bit x86 keeps it.
  TypeLibrary X86(DataModel::ILP32);
  ASSERT_TRUE(parseCTypes("LONG NTAPI IoCallDevice(ULONG Length);", X86).ok());
  EXPECT_EQ(X86.findPrototype("IoCallDevice")->Convention,
            CallingConvention::Stdcall);
}

TEST(TypeParse, NestedDeclaratorsKeepTheirCompositionAndQualifiers) {
  for (const auto Model :
       {DataModel::ILP32, DataModel::LP64, DataModel::LLP64}) {
    SCOPED_TRACE(int(Model));
    ParseOptions Options;
    Options.Lang = Language::Cpp;
    std::string Source = R"(
      typedef const unsigned short (Plain), (*Pointer), (*PointerArray[3]),
          (*(*Factory)(int count))[2];
      typedef const unsigned short (&ArrayRef)[3];
      int __stdcall Use(Plain value,
                        int (__stdcall *callback)(const Plain *, int));
    )";
    auto Library = parsed(Source, Options, Model);
    Source.assign(Source.size(), '!');
    for (const auto Name :
         {"Plain", "Pointer", "PointerArray", "Factory", "ArrayRef"}) {
      ASSERT_NE(Library.find(Name), nullptr) << Name;
      ASSERT_NE(Library.find(Name)->Target, nullptr) << Name;
    }
    const auto Plain = Library.find("Plain")->Target;
    EXPECT_EQ(Plain->Kind, TypeExprKind::Builtin);
    EXPECT_EQ(Plain->TheBuiltin, Builtin::UShort);
    EXPECT_TRUE(Plain->Const);
    const auto Pointer = Library.find("Pointer")->Target;
    ASSERT_EQ(Pointer->Kind, TypeExprKind::Pointer);
    EXPECT_TRUE(Pointer->Element->Const);
    const auto Array = Library.find("PointerArray")->Target;
    ASSERT_EQ(Array->Kind, TypeExprKind::Array);
    EXPECT_EQ(Array->Count, 3u);
    ASSERT_EQ(Array->Element->Kind, TypeExprKind::Pointer);
    EXPECT_TRUE(Array->Element->Element->Const);
    const auto Factory = Library.find("Factory")->Target;
    ASSERT_EQ(Factory->Kind, TypeExprKind::Pointer);
    ASSERT_EQ(Factory->Element->Kind, TypeExprKind::Function);
    const auto Function = Factory->Element->Function;
    ASSERT_EQ(Function->Params.size(), 1u);
    EXPECT_EQ(Function->Params[0].Name, "count");
    EXPECT_EQ(Function->Params[0].Type->TheBuiltin, Builtin::Int);
    ASSERT_EQ(Function->Return->Kind, TypeExprKind::Pointer);
    ASSERT_EQ(Function->Return->Element->Kind, TypeExprKind::Array);
    EXPECT_EQ(Function->Return->Element->Count, 2u);
    EXPECT_TRUE(Function->Return->Element->Element->Const);
    const auto Reference = Library.find("ArrayRef")->Target;
    ASSERT_EQ(Reference->Kind, TypeExprKind::Pointer);
    EXPECT_TRUE(Reference->Reference);
    ASSERT_EQ(Reference->Element->Kind, TypeExprKind::Array);
    EXPECT_EQ(Reference->Element->Count, 3u);
    EXPECT_TRUE(Reference->Element->Element->Const);
    const auto *Use = Library.findPrototype("Use");
    ASSERT_NE(Use, nullptr);
    ASSERT_EQ(Use->Params.size(), 2u);
    EXPECT_EQ(Use->Params[0].Name, "value");
    EXPECT_EQ(Use->Params[1].Name, "callback");
    const auto Convention = Model == DataModel::ILP32
                                ? CallingConvention::Stdcall
                                : CallingConvention::Unspecified;
    EXPECT_EQ(Use->Convention, Convention);
    EXPECT_EQ(Use->Params[1].Type->Element->Function->Convention, Convention);
  }
}

TEST(TypeParse, APragmaPackCapsAMembersDeclaredAlignmentForGnuCompilers) {
  // GCC and clang cap a member's aligned attribute at the #pragma pack in
  // force; a packed attribute only lowers members to a byte, from which the
  // aligned attribute raises them.  Microsoft's compiler lets a member's
  // declared alignment pass the pack.  The offsets are gcc's and clang's for
  // x86-64 System V, and clang's for x86-64 Windows.
  const char *Source = R"(
    #pragma pack(1)
    struct capped { char a; int b __attribute__((aligned(4))); };
    #pragma pack()
    struct __attribute__((packed)) raised {
      char a; int b __attribute__((aligned(4)));
    };
    #pragma pack(2)
    struct __attribute__((packed)) both {
      char a; long long b __attribute__((aligned(8)));
    };
    struct halved { char a; long long b __attribute__((aligned(8))); };
    #pragma pack()
  )";
  const TypeLibrary Gnu =
      parsed(Source, {}, DataModel::LP64, RecordABI::Itanium);
  EXPECT_EQ(shapeOf(recordOf(Gnu, "capped")), "struct{a@0 b@1}");
  EXPECT_EQ(recordOf(Gnu, "capped").Size, 5u);
  EXPECT_EQ(shapeOf(recordOf(Gnu, "raised")), "struct{a@0 b@4}");
  EXPECT_EQ(recordOf(Gnu, "raised").Size, 8u);
  EXPECT_EQ(shapeOf(recordOf(Gnu, "both")), "struct{a@0 b@2}");
  EXPECT_EQ(recordOf(Gnu, "both").Size, 10u);
  EXPECT_EQ(shapeOf(recordOf(Gnu, "halved")), "struct{a@0 b@2}");
  EXPECT_EQ(recordOf(Gnu, "halved").Size, 10u);
  const TypeLibrary Microsoft = parsed(Source, {}, DataModel::LLP64);
  EXPECT_EQ(shapeOf(recordOf(Microsoft, "capped")), "struct{a@0 b@4}");
  EXPECT_EQ(recordOf(Microsoft, "capped").Size, 8u);
  EXPECT_EQ(shapeOf(recordOf(Microsoft, "halved")), "struct{a@0 b@8}");
  // What the library writes reads back as the same layout under either
  // rules, a packed attribute's record included: each member where it was,
  // whatever fillers the C text places before it.
  const auto Placed = [](const RecordDef &Record) {
    std::string Out;
    for (const Member &Field : Record.Members)
      if (!llvm::StringRef(Field.Name).starts_with("__filler"))
        Out += Field.Name + "@" + std::to_string(Field.BitOffset / 8) + " ";
    return Out;
  };
  for (const TypeLibrary *Library : {&Gnu, &Microsoft}) {
    const std::string Text = renderTypes(*Library, {}, {});
    const TypeLibrary Back =
        parsed(Text, {}, Library->dataModel(), Library->recordABI());
    for (const char *Name : {"capped", "raised", "both", "halved"}) {
      SCOPED_TRACE(testing::Message() << Name << "\n" << Text);
      const RecordDef &Before = recordOf(*Library, Name);
      const RecordDef &After = recordOf(Back, Name);
      EXPECT_EQ(Placed(After), Placed(Before));
      EXPECT_EQ(After.Size, Before.Size);
      EXPECT_EQ(Back.alignOf(*makeNamed(Name, TypeKind::Struct)),
                Library->alignOf(*makeNamed(Name, TypeKind::Struct)));
    }
  }
}

TEST(TypeParse, ReadsWhatGnuPreprocessedHeadersHold) {
  // As clang -E writes <ntifs.h> for mingw-w64: attributes wherever GNU
  // puts them, __extension__, inline definitions, assembler names, and a
  // #pragma pack that names a macro.
  const TypeLibrary Library = parsed(R"(
    #define PACKING 4
    typedef struct __attribute__ ((__aligned__ (16))) _SLIST {
      unsigned long long A, B;
    } SLIST, *PSLIST;
    #pragma pack(push, PACKING)
    typedef struct _P { char c; long long q; } P;
    #pragma pack(pop)
    typedef struct _M {
      unsigned long a;
      unsigned long b __attribute__((aligned(8)));
      unsigned char __attribute__ ((__aligned__ (8))) c;
    } M;
    typedef struct { int a; } X, *PX;
    typedef enum { A1, A2 = 5 } E, *PE;
    typedef struct _Q { char c; int i; } __attribute__((__packed__, __may_alias__)) Q;
    __extension__ typedef unsigned long long U64;
    typedef union _R {
      unsigned long n;
      __extension__ union { unsigned long w[0]; unsigned long v[0]; };
    } R;
    typedef struct _S { unsigned long n; union { unsigned long w[0]; }; } S;
    extern __inline__ __attribute__((__always_inline__,__gnu_inline__))
    int helper(int x) { return x + 1.5f > 0 ? 1 : 0; }
    void __attribute__((__cdecl__)) quit(int code) __attribute__ ((__noreturn__));
    int renamed(void) __asm__("_renamed");
    void *__attribute__((__cdecl__)) info(void);
    void logv(const char *format, va_list arguments);
    _Static_assert(sizeof(P) == 12, "packed to the macro");
    _Static_assert(__alignof__(SLIST) == 16, "aligned record");
    _Static_assert(__builtin_offsetof(M, b) == 8, "aligned member");
    _Static_assert(sizeof(int) == 4 ? 1 : 0, "a conditional");
  )");
  EXPECT_EQ(recordOf(Library, "_SLIST").Size, 16u);
  EXPECT_EQ(Library.alignOf(*makeNamed("_SLIST", TypeKind::Struct)), 16u);
  EXPECT_EQ(shapeOf(recordOf(Library, "_M")), "struct{a@0 b@8 c@16}");
  EXPECT_EQ(recordOf(Library, "_M").Size, 24u);
  // An anonymous record's typedef names it; the others point to it.
  EXPECT_EQ(Library.find("X")->Kind, TypeKind::Struct);
  EXPECT_EQ(Library.find("PX")->Target->Element->Name, "X");
  EXPECT_EQ(Library.find("E")->Kind, TypeKind::Enum);
  EXPECT_EQ(Library.find("PE")->Target->Element->Name, "E");
  EXPECT_EQ(recordOf(Library, "_Q").Size, 5u);
  // Microsoft's C gives a union of empty arrays four bytes.
  EXPECT_EQ(recordOf(Library, "_R").Size, 4u);
  EXPECT_EQ(recordOf(Library, "_S").Size, 8u);
  ASSERT_NE(Library.findPrototype("helper"), nullptr);
  ASSERT_NE(Library.findPrototype("quit"), nullptr);
  EXPECT_TRUE(Library.findPrototype("quit")->NoReturn);
  EXPECT_FALSE(Library.findPrototype("helper")->NoReturn);
  ASSERT_NE(Library.findPrototype("renamed"), nullptr);
  ASSERT_NE(Library.findPrototype("info"), nullptr);
  // va_list is Windows' pointer to the arguments.
  const FunctionDef &Log = *Library.findPrototype("logv");
  ASSERT_EQ(Log.Params.size(), 2u);
  EXPECT_EQ(Log.Params[1].Type->Kind, TypeExprKind::Pointer);
}

TEST(TypeParse, MicrosoftFixedWidthPointerAliasesKeepTheirWidths) {
  for (const auto Model : {DataModel::ILP32, DataModel::LLP64}) {
    const auto Library = parsed(R"(
      typedef void *P;
      typedef P ALIAS;
      struct Mixed {
        long long Flags;
        void * __ptr32 Small;
        unsigned int Length;
        ALIAS __ptr32 Other;
        ALIAS __ptr64 Wide;
      };
      _Static_assert(sizeof(((Mixed *)0)->Small) == 4, "small pointer");
      _Static_assert(sizeof(((Mixed *)0)->Other) == 4, "alias pointer");
      _Static_assert(sizeof(((Mixed *)0)->Wide) == 8, "wide pointer");
      _Static_assert(__builtin_offsetof(Mixed, Length) == 12, "length");
      _Static_assert(__builtin_offsetof(Mixed, Other) == 16, "other");
      _Static_assert(__builtin_offsetof(Mixed, Wide) == 24, "wide");
      _Static_assert(sizeof(Mixed) == 32, "record");
    )",
                                {}, Model, RecordABI::Microsoft);
    EXPECT_EQ(Library.sizeOf(*makeNamed("P", TypeKind::Typedef)),
              Model == DataModel::ILP32 ? 4u : 8u);
    for (const auto Lang : {Language::C, Language::Cpp}) {
      RenderOptions Options;
      Options.Lang = Lang;
      const LocalType *Roots[] = {Library.find("Mixed")};
      ParseOptions Parse;
      Parse.Lang = Lang;
      const auto RoundTrip = parsed(renderTypes(Library, Roots, Options), Parse,
                                    Model, RecordABI::Microsoft);
      const auto &Fields = recordOf(RoundTrip, "Mixed").Members;
      ASSERT_EQ(Fields.size(), 5u);
      EXPECT_EQ(RoundTrip.sizeOf(*Fields[1].Type), 4u);
      EXPECT_EQ(RoundTrip.sizeOf(*Fields[3].Type), 4u);
      EXPECT_EQ(RoundTrip.sizeOf(*Fields[4].Type), 8u);
      EXPECT_EQ(recordOf(RoundTrip, "Mixed").Size, 32u);
    }
  }
}

TEST(TypeParse, MicrosoftAnonymousTypedefMembersRetainTheirStorage) {
  for (auto [Model, ABI] : {std::pair{DataModel::ILP32, RecordABI::Microsoft},
                            {DataModel::LLP64, RecordABI::Microsoft},
                            {DataModel::ILP32, RecordABI::MinGW32},
                            {DataModel::LLP64, RecordABI::MinGW64}}) {
    const TypeLibrary Library = parsed(R"(
      typedef struct _HEADER { unsigned short Tag; void *Link; } HEADER;
      typedef HEADER HEADER_ALIAS;
      typedef union { unsigned int Code; unsigned short Parts[2]; } VALUE;
      struct Packet { char Prefix; HEADER_ALIAS; unsigned char Payload[3]; };
      struct Promoted { VALUE; unsigned char Tail; };
      struct Nested { struct Inner { unsigned int Value; void *Link; }; void *Tail; };
      #pragma pack(push, 1)
      struct Packed { char Prefix; HEADER_ALIAS; unsigned char Payload[3]; };
      #pragma pack(pop)
      struct Tagged { struct _HEADER; unsigned char Tail; };
      _Static_assert(__builtin_offsetof(Packet, Tag) == sizeof(void *), "Tag");
      _Static_assert(__builtin_offsetof(Packet, Link) == 2 * sizeof(void *), "Link");
      _Static_assert(__builtin_offsetof(Packet, Payload) == 3 * sizeof(void *), "Payload");
      _Static_assert(__builtin_offsetof(Promoted, Tail) == 4, "anonymous union");
      _Static_assert(sizeof(Tagged) == 3 * sizeof(void *), "tag reference has storage in Microsoft C");
      _Static_assert(__builtin_offsetof(Tagged, Link) == sizeof(void *), "tag members are promoted");
      _Static_assert(__builtin_offsetof(Tagged, Tail) == 2 * sizeof(void *), "tag storage precedes tail");
      _Static_assert(sizeof(Nested) == 3 * sizeof(void *), "named definition has storage in C");
      _Static_assert(__builtin_offsetof(Nested, Tail) == 2 * sizeof(void *), "nested storage");
    )",
                                       {}, Model, ABI);
    const uint64_t Pointer = Model == DataModel::LLP64 ? 8 : 4;
    EXPECT_EQ(recordOf(Library, "Packet").Size, 4 * Pointer);
    EXPECT_EQ(recordOf(Library, "Packed").Size, 2 * Pointer + 4);
    EXPECT_EQ(recordOf(Library, "Promoted").Size, 8u);
    ASSERT_EQ(recordOf(Library, "Packet").Members.size(), 3u);
    EXPECT_TRUE(recordOf(Library, "Packet").Members[1].isAnonymous());
    const auto RoundTrip = parsed(
        renderType(Library, *Library.find("Packet"), {}), {}, Model, ABI);
    EXPECT_EQ(recordOf(RoundTrip, "Packet").Size, 4 * Pointer);
    const auto Tagged = parsed(renderType(Library, *Library.find("Tagged"), {}),
                               {}, Model, ABI);
    EXPECT_EQ(recordOf(Tagged, "Tagged").Size, 3 * Pointer);
    EXPECT_TRUE(recordOf(Tagged, "Tagged").Members[0].isAnonymous());
  }
  TypeLibrary Incomplete(DataModel::LLP64);
  EXPECT_FALSE(parseCTypes("typedef struct Unfinished U; "
                           "struct Broken { U; int Tail; };",
                           Incomplete)
                   .ok());
  EXPECT_FALSE(
      parseCTypes("struct Broken { struct Unfinished; int Tail; };", Incomplete)
          .ok());
  ParseOptions Cpp;
  Cpp.Lang = Language::Cpp;
  const auto Declaration = parsed(R"(
    typedef struct H { unsigned short Tag; void *Link; } Header;
    struct P { char Prefix; Header; unsigned char Payload[3]; };
    struct N { struct Inner { void *Value; }; unsigned int Value; };
    struct Q { struct H; unsigned char Tail; };
    static_assert(sizeof(P) == 4, "C++ typedef declaration has no storage");
    static_assert(sizeof(N) == 4, "C++ named record declaration has no storage");
    static_assert(sizeof(Q) == 1, "C++ tag reference has no storage");
  )",
                                  Cpp);
  EXPECT_EQ(recordOf(Declaration, "P").Size, 4u);
  const auto StandardC = parsed(R"(
    struct Header { unsigned long long Value; };
    struct Decl { struct Header; char Tail; };
    _Static_assert(sizeof(Decl) == 1, "standard C tag reference has no storage");
  )",
                                {}, DataModel::LP64, RecordABI::Itanium);
  EXPECT_EQ(recordOf(StandardC, "Decl").Size, 1u);
}

TEST(TypeParse, SizesAStringLiteralWithItsTerminator) {
  // <wininet.h>'s INTERNET_MAX_URL_LENGTH, as -E leaves it, sizes the
  // arrays of <commctrl.h> and <shlobj.h>; adjacent literals are one.
  const TypeLibrary Library = parsed(R"(
    typedef unsigned short WCHAR;
    typedef struct tagLITEM {
      WCHAR szUrl[(2048+32+sizeof("://"))];
      char Joined[sizeof "ab" "c"];
      char Empty[sizeof("")];
    } LITEM;
    _Static_assert(sizeof(LITEM) == 2 * 2084 + 4 + 1 + 1, "LITEM");
  )");
  EXPECT_EQ(shapeOf(recordOf(Library, "tagLITEM")),
            "struct{szUrl@0 Joined@4168 Empty@4172}");
}

TEST(TypeParse, ARoutineDeclaredAgainWithAnotherTypeIsRefused) {
  // EDK II's module kinds each declare _ModuleEntryPoint their way: a text
  // that declares two of them describes no one routine.  A declaration that
  // passes and returns alike, its parameters named otherwise or const,
  // reads; another text, as the user's declarations are, gives the routine
  // a type anew.
  const char *Source = "int Entry(void *ImageHandle, void *SystemTable);\n"
                       "int Entry(void *Handle, void *const Table);\n"
                       "int Entry(void *HobStart);\n";
  TypeLibrary Strict(DataModel::LLP64);
  const ParseResult Refused = parseCTypes(Source, Strict);
  ASSERT_EQ(Refused.Problems.size(), 1u);
  EXPECT_EQ(Refused.Problems[0].Line, 3u);
  EXPECT_EQ(Refused.Problems[0].Message,
            "'Entry' is declared again with another type");
  TypeLibrary Going(DataModel::LLP64);
  ParseOptions Options;
  Options.KeepGoing = true;
  EXPECT_EQ(parseCTypes(Source, Going, Options).Problems.size(), 1u);
  ASSERT_NE(Going.findPrototype("Entry"), nullptr);
  EXPECT_EQ(Going.findPrototype("Entry")->Params.size(), 2u);
  ASSERT_TRUE(parseCTypes("int Entry(void *HobStart);", Going).ok());
  EXPECT_EQ(Going.findPrototype("Entry")->Params.size(), 1u);

  // Two headers that declare one routine through other typedefs, as
  // mingw-w64's and phnt's RtlIpv4AddressToStringA, pass alike.
  TypeLibrary Windows(DataModel::LLP64);
  EXPECT_TRUE(parseCTypes("typedef unsigned long ULONG;\n"
                          "typedef const char *PCSTR;\n"
                          "ULONG Crc(const char *Buffer, unsigned long Size);\n"
                          "unsigned long Crc(PCSTR Buffer, ULONG Size);",
                          Windows)
                  .ok());

  // bionic's strtol_l, which takes a locale, is strtol's symbol: strtol's
  // own declaration describes strtol, before or after it.
  for (const char *Bionic :
       {"long strtol(const char *s, char **end, int base);\n"
        "long strtol_l(const char *s, char **end, int base, void *locale) "
        "__asm__(\"strtol\");",
        "long strtol_l(const char *s, char **end, int base, void *locale) "
        "__asm__(\"strtol\");\n"
        "long strtol(const char *s, char **end, int base);"}) {
    TypeLibrary Android(DataModel::LP64);
    ASSERT_TRUE(parseCTypes(Bionic, Android).ok()) << Bionic;
    ASSERT_NE(Android.findPrototype("strtol"), nullptr);
    EXPECT_EQ(Android.findPrototype("strtol")->Params.size(), 3u) << Bionic;
    ASSERT_NE(Android.findPrototype("strtol_l"), nullptr);
    EXPECT_EQ(Android.findPrototype("strtol_l")->Params.size(), 4u);
  }
}

TEST(TypeParse, SizesWideAndUnicodeLiterals) {
  // EDK II's Base.h checks its characters: L'A' is a wchar_t, two bytes
  // under Microsoft's ABI, which UEFI follows, four under System V's; a
  // character constant without a prefix is an int.
  TypeLibrary Uefi(DataModel::LLP64);
  Uefi.setRecordABI(RecordABI::Microsoft);
  const ParseResult Read = parseCTypes(
      "_Static_assert (sizeof (L'A') == 2, \"L'A'\");\n"
      "_Static_assert (sizeof (L\"A\") == 4, \"L\\\"A\\\"\");\n"
      "_Static_assert (sizeof ('A') == 4, \"'A'\");\n"
      "_Static_assert (sizeof (u\"ab\") == 6, \"u\");\n"
      "_Static_assert (sizeof (U\"ab\") == 12, \"U\");\n"
      "_Static_assert (sizeof (u8\"ab\") == 3, \"u8\");\n"
      "_Static_assert (sizeof (L\"a\" \"bc\") == 8, \"joined\");\n"
      "typedef struct { unsigned short Name[sizeof (L\"Boot\") / 2]; } "
      "BOOT_NAME;",
      Uefi);
  EXPECT_TRUE(Read.ok()) << Read.Problems.front().Message;
  EXPECT_EQ(recordOf(Uefi, "BOOT_NAME").Size, 10u);
  TypeLibrary Linux(DataModel::LP64);
  Linux.setRecordABI(RecordABI::Itanium);
  EXPECT_TRUE(
      parseCTypes("_Static_assert (sizeof (L\"A\") == 8, \"L\");", Linux).ok());
  // Literals of two prefixes do not join.
  EXPECT_FALSE(
      parseCTypes("_Static_assert (sizeof (u\"a\" U\"b\") == 8, \"mixed\");",
                  Linux)
          .ok());
}

TEST(TypeParse, RefusesWhatItCannotLayOutAndKeepsGoingWhenAsked) {
  TypeLibrary Library;
  // A #pragma pack of an unknown name leaves every layout after it unknown.
  ParseResult Pack =
      parseCTypes("#pragma pack(UNKNOWN)\nstruct A { int a; };", Library);
  ASSERT_EQ(Pack.Problems.size(), 1u);
  EXPECT_NE(Pack.Problems[0].Message.find("UNKNOWN"), std::string::npos);

  const char *Source = "typedef int v4 __attribute__((__vector_size__(16)));\n"
                       "struct B { char c; int i __attribute__((packed)); };\n"
                       "struct C { int c; };\n";
  ParseResult Strict = parseCTypes(Source, Library);
  EXPECT_EQ(Strict.Problems.size(), 2u);
  EXPECT_EQ(Library.find("C"), nullptr);
  ParseOptions Going;
  Going.KeepGoing = true;
  ParseResult Kept = parseCTypes(Source, Library, Going);
  EXPECT_EQ(Kept.Problems.size(), 2u);
  EXPECT_EQ(Library.find("v4"), nullptr);
  EXPECT_EQ(Library.find("B"), nullptr);
  EXPECT_NE(Library.find("C"), nullptr);
}

TEST(TypeParse, ASourceUnitPreservesItsDefaultCallingConvention) {
  const char *Source = R"(
    int Before(int value);
    #pragma neverd_default_calling_convention(__stdcall)
    typedef int Routine(int value);
    typedef int (*Callback)(int value);
    struct Operations { int (*Run)(int value); };
    int Default(int value);
    int __cdecl CallerPops(int value);
    int __fastcall RegisterArgs(int value);
    int Variadic(int count, ...);
    int __cdecl WithCallbacks(int (*CalleePops)(int),
                              int (__cdecl *CallerPops)(int));
    #pragma neverd_default_calling_convention()
    int After(int value);
  )";
  for (auto Model : {DataModel::ILP32, DataModel::LLP64}) {
    auto Library = parsed(Source, {}, Model, RecordABI::Microsoft);
    const auto Expected = [Model](CallingConvention Convention) {
      return Model == DataModel::ILP32 ? Convention
                                       : CallingConvention::Unspecified;
    };
    for (const char *Name : {"Before", "After"}) {
      ASSERT_NE(Library.findPrototype(Name), nullptr);
      EXPECT_EQ(Library.findPrototype(Name)->Convention,
                CallingConvention::Unspecified);
    }
    for (const auto &[Name, Convention] :
         std::map<std::string, CallingConvention>{
             {"Default", CallingConvention::Stdcall},
             {"CallerPops", CallingConvention::Cdecl},
             {"RegisterArgs", CallingConvention::Fastcall},
             {"Variadic", CallingConvention::Cdecl},
             {"WithCallbacks", CallingConvention::Cdecl}}) {
      ASSERT_NE(Library.findPrototype(Name), nullptr);
      EXPECT_EQ(Library.findPrototype(Name)->Convention, Expected(Convention))
          << Name;
    }
    ASSERT_NE(Library.find("Routine"), nullptr);
    ASSERT_NE(Library.find("Routine")->Function, nullptr);
    EXPECT_EQ(Library.find("Routine")->Function->Convention,
              Expected(CallingConvention::Stdcall));
    ASSERT_NE(Library.find("Callback"), nullptr);
    const auto Callback = Library.find("Callback")->Target;
    ASSERT_TRUE(Callback && Callback->Element && Callback->Element->Function);
    EXPECT_EQ(Callback->Element->Function->Convention,
              Expected(CallingConvention::Stdcall));
    const auto &Operations = recordOf(Library, "Operations");
    ASSERT_EQ(Operations.Members.size(), 1u);
    EXPECT_EQ(Operations.Members[0].Type->Element->Function->Convention,
              Expected(CallingConvention::Stdcall));
    const auto *WithCallbacks = Library.findPrototype("WithCallbacks");
    ASSERT_EQ(WithCallbacks->Params.size(), 2u);
    EXPECT_EQ(WithCallbacks->Params[0].Type->Element->Function->Convention,
              Expected(CallingConvention::Stdcall));
    EXPECT_EQ(WithCallbacks->Params[1].Type->Element->Function->Convention,
              Expected(CallingConvention::Cdecl));
    // Rendering makes the default explicit, so another parser needs no
    // source-unit pragma and keeps callback conventions on round trip.
    const auto RoundTrip =
        parsed(renderTypes(Library,
                           {Library.find("Routine"), Library.find("Callback"),
                            Library.find("Operations")},
                           {}),
               {}, Model, RecordABI::Microsoft);
    EXPECT_EQ(RoundTrip.find("Routine")->Function->Convention,
              Expected(CallingConvention::Stdcall));
    EXPECT_EQ(RoundTrip.find("Callback")->Target->Element->Function->Convention,
              Expected(CallingConvention::Stdcall));
    // Defaults belong to a parse, not to the library it updates.
    ASSERT_TRUE(
        parseCTypes("#pragma neverd_default_calling_convention(__stdcall)\n"
                    "int Last(int value);",
                    Library)
            .ok());
    ASSERT_TRUE(parseCTypes("int Separate(int value);", Library).ok());
    EXPECT_EQ(Library.findPrototype("Separate")->Convention,
              CallingConvention::Unspecified);
  }
  for (const char *Directive :
       {"(unknown)", "__stdcall", "(__stdcall, __cdecl)"}) {
    TypeLibrary Library(DataModel::ILP32);
    const auto Result =
        parseCTypes("#pragma neverd_default_calling_convention" +
                        std::string(Directive) + "\nint Invalid(int value);",
                    Library);
    EXPECT_FALSE(Result.ok());
    EXPECT_EQ(Library.findPrototype("Invalid"), nullptr);
  }
}

TEST(TypeParse, TrailingConventionBelongsToTheDeclaredFunction) {
  const char *Source = R"(
    typedef int (*Abort)(void *) __attribute__((stdcall));
    int Next(int);
    int (*Factory(int))(void *) __attribute__((stdcall));
    int Use(int (*cb)(void *) __attribute__((stdcall))) __attribute__((fastcall));
    int Variadic(int, ...) __attribute__((stdcall));
  )";
  for (auto Model : {DataModel::ILP32, DataModel::LLP64}) {
    auto Library = parsed(Source, {}, Model, RecordABI::Microsoft);
    auto Expected = [Model](CallingConvention Convention) {
      return Model == DataModel::ILP32 ? Convention
                                       : CallingConvention::Unspecified;
    };
    const auto *Callback = Library.find("Abort");
    const auto *Factory = Library.findPrototype("Factory");
    const auto *Use = Library.findPrototype("Use");
    ASSERT_TRUE(Callback && Callback->Target && Callback->Target->Element &&
                Callback->Target->Element->Function);
    ASSERT_TRUE(Factory && Factory->Return && Factory->Return->Element &&
                Factory->Return->Element->Function);
    ASSERT_TRUE(Use && Use->Params.size() == 1 &&
                Use->Params[0].Type->Element &&
                Use->Params[0].Type->Element->Function);
    ASSERT_NE(Library.findPrototype("Next"), nullptr);
    ASSERT_NE(Library.findPrototype("Variadic"), nullptr);
    EXPECT_EQ(Callback->Target->Element->Function->Convention,
              Expected(CallingConvention::Stdcall));
    EXPECT_EQ(Factory->Convention, Expected(CallingConvention::Stdcall));
    EXPECT_EQ(Factory->Return->Element->Function->Convention,
              CallingConvention::Unspecified);
    EXPECT_EQ(Use->Convention, Expected(CallingConvention::Fastcall));
    EXPECT_EQ(Use->Params[0].Type->Element->Function->Convention,
              Expected(CallingConvention::Stdcall));
    EXPECT_EQ(Library.findPrototype("Next")->Convention,
              CallingConvention::Unspecified);
    EXPECT_EQ(Library.findPrototype("Variadic")->Convention,
              Expected(CallingConvention::Cdecl));
  }
}

TEST(TypeParse, AVariadicRoutineIsCdeclWhateverItsConvention) {
  // phnt declares RtlInitializeSidEx NTAPI: only its caller knows what a
  // call pushes, so compilers take a convention whose callee pops as cdecl.
  TypeLibrary Library(DataModel::ILP32);
  ASSERT_TRUE(
      parseCTypes("long __stdcall RtlInitializeSidEx(void *Sid, void *Auth, "
                  "unsigned char Count, ...);\n"
                  "long __stdcall RtlInitializeSid(void *Sid, void *Auth, "
                  "unsigned char Count);",
                  Library)
          .ok());
  const FunctionDef *Variadic = Library.findPrototype("RtlInitializeSidEx");
  ASSERT_NE(Variadic, nullptr);
  EXPECT_TRUE(Variadic->Variadic);
  EXPECT_EQ(Variadic->Convention, CallingConvention::Cdecl);
  const FunctionDef *Fixed = Library.findPrototype("RtlInitializeSid");
  ASSERT_NE(Fixed, nullptr);
  EXPECT_EQ(Fixed->Convention, CallingConvention::Stdcall);
}

TEST(TypeParse, AnEnumerationOfNoValuesReadsBackWithItsType) {
  // `typedef enum _CLASS CLASS;` alone, as Microsoft's compilers take it and
  // phnt declares USERTHREADINFOCLASS.  C has no enumeration without
  // enumerators: it renders with its underlying type, which completes it.
  TypeLibrary Library;
  ASSERT_TRUE(parseCTypes("typedef enum _CLASS CLASS;\n"
                          "typedef struct _QUERY { CLASS Class; } QUERY;",
                          Library)
                  .ok());
  for (Language Lang : {Language::C, Language::Cpp}) {
    RenderOptions Render;
    Render.Lang = Lang;
    Render.Asserts = true;
    const std::string Text = renderTypes(Library, {}, Render);
    EXPECT_NE(Text.find("enum _CLASS : int32_t;"), std::string::npos) << Text;
    TypeLibrary Back;
    ParseOptions Read;
    Read.Lang = Lang;
    ASSERT_TRUE(parseTypes(Text, Back, Read).ok()) << Text;
    const LocalType *Class = Back.find("_CLASS");
    ASSERT_NE(Class, nullptr);
    ASSERT_TRUE(Class->Enum);
    EXPECT_TRUE(Class->Enum->Values.empty());
    EXPECT_EQ(Back.sizeOf(*makeNamed("QUERY", TypeKind::Typedef)), 4u);
  }
}

TEST(TypeParse, BareNamesKeepTheirRolesBesideCompoundDeclarators) {
  const auto Library = parsed(R"(
    #define LABEL item
    typedef unsigned int Word;
    struct Row { Word LABEL, *next; Word uint32_t : 2; Word cells[3]; };
    enum State { Active };
    void visit(Word Word, struct Row row, enum State state, Word (*fn)(Word));
  )");
  const auto &Fields = recordOf(Library, "Row").Members;
  ASSERT_EQ(Fields.size(), 4u);
  EXPECT_EQ(Fields[0].Name, "item");
  EXPECT_EQ(Fields[1].Type->Kind, TypeExprKind::Pointer);
  EXPECT_EQ(Fields[2].Name, "uint32_t");
  EXPECT_EQ(Fields[2].BitWidth, 2u);
  EXPECT_EQ(Fields[3].Type->Kind, TypeExprKind::Array);
  const auto *Visit = Library.findPrototype("visit");
  ASSERT_TRUE(Visit);
  ASSERT_EQ(Visit->Params.size(), 4u);
  EXPECT_EQ(Visit->Params[0].Name, "Word");
  EXPECT_EQ(Visit->Params[1].Type->Name, "Row");
  EXPECT_EQ(Visit->Params[2].Type->Name, "State");
  EXPECT_EQ(Visit->Params[3].Name, "fn");
  EXPECT_FALSE(
      parseFunctionDeclaration("void bad(Word sizeof);", Library).ok());
}

TEST(TypeParse, FreshHeaderSharesOnlyUnqualifiedLeavesWithinTheLibrary) {
  constexpr auto Source =
      "typedef unsigned long Count; int first(Count n, const Count *p);"
      "int second(volatile Count *p, Count n);";
  TypeLibrary First, Other;
  ASSERT_FALSE(readFreshHeader(Source, First));
  ASSERT_FALSE(
      readFreshHeader("typedef float Price; int price(Price p);", Other));
  const auto *A = First.findPrototype("first");
  const auto *B = First.findPrototype("second");
  const auto *C = Other.findPrototype("price");
  ASSERT_TRUE(A && B && C);
  ASSERT_EQ(A->Params.size(), 2u);
  ASSERT_EQ(B->Params.size(), 2u);
  ASSERT_EQ(C->Params.size(), 1u);
  EXPECT_EQ(A->Return, B->Return);
  EXPECT_EQ(A->Params[0].Type, B->Params[1].Type);
  EXPECT_EQ(A->Params[0].Type->Name, "Count");
  EXPECT_FALSE(A->Params[0].Type->Const);
  EXPECT_FALSE(A->Params[0].Type->Volatile);
  EXPECT_EQ(C->Params[0].Type->Name, "Price");
  ASSERT_TRUE(A->Params[1].Type->Element);
  ASSERT_TRUE(B->Params[0].Type->Element);
  EXPECT_TRUE(A->Params[1].Type->Element->Const);
  EXPECT_FALSE(A->Params[1].Type->Element->Volatile);
  EXPECT_TRUE(B->Params[0].Type->Element->Volatile);
  EXPECT_FALSE(B->Params[0].Type->Element->Const);
}

TEST(TypeParse, FreshHeaderReusesPlainPointersOnlyForTheSameType) {
  constexpr auto Source =
      "typedef unsigned long Count; typedef unsigned long Size;"
      "void plain(Count *a, Count *b, Size *c, int *d, int *e);"
      "void others(const Count *a, Count *const b, Count * __ptr32 c);";
  TypeLibrary Header, Other;
  ASSERT_FALSE(readFreshHeader(Source, Header));
  ASSERT_FALSE(readFreshHeader(Source, Other));
  const auto *Plain = Header.findPrototype("plain");
  const auto *Others = Header.findPrototype("others");
  const auto *Separate = Other.findPrototype("plain");
  ASSERT_TRUE(Plain && Others && Separate);
  ASSERT_EQ(Plain->Params.size(), 5u);
  ASSERT_EQ(Others->Params.size(), 3u);
  ASSERT_EQ(Separate->Params.size(), 5u);
  const auto &P = Plain->Params;
  EXPECT_EQ(P[0].Type, P[1].Type);
  EXPECT_NE(P[0].Type, P[2].Type);
  EXPECT_EQ(P[3].Type, P[4].Type);
  EXPECT_NE(P[0].Type, Separate->Params[0].Type);
  ASSERT_TRUE(Others->Params[0].Type->Element);
  EXPECT_TRUE(Others->Params[0].Type->Element->Const);
  EXPECT_TRUE(Others->Params[1].Type->Const);
  EXPECT_EQ(Others->Params[2].Type->PointerBytes, 4u);
  EXPECT_FALSE(P[0].Type->Const);
  EXPECT_EQ(P[0].Type->PointerBytes, 8u);
}

TEST(TypeParse, FreshHeaderBatchesKeepMacrosPackingAndDiagnostics) {
  constexpr auto Batch = neverd::limits::types::kFreshHeaderBatchTokens;
  std::string Source = "#define COUNT 7\n#pragma pack(push, 1)\n"
                       "typedef struct Packet Packet;\n";
  for (size_t I = 0; I < Batch / 2; ++I)
    Source += "int op" + std::to_string(I) + "(Packet *p);\n";
  Source += "struct Packet { char tag; int values[COUNT]; };\n"
            "#pragma pack(pop)\n"
            "struct Huge {\n";
  // The declaration itself spans a batch, and has many semicolons.
  for (size_t I = 0; I < Batch / 2; ++I)
    Source += "  int f" + std::to_string(I) + ";\n";
  Source += "};\nstruct Last { char c; int n; };\n";
  TypeLibrary Fresh, Whole;
  ParseOptions Options;
  Options.Origin = TypeOrigin::Header;
  ASSERT_TRUE(parseCTypes(Source, Whole, Options).ok());
  ASSERT_FALSE(readFreshHeader(Source, Fresh));
  RenderOptions Show;
  Show.Prototypes = true;
  EXPECT_EQ(renderTypes(Fresh, {}, Show), renderTypes(Whole, {}, Show));
  // A late lexical error still takes precedence over an earlier parse
  // error. The original line and column must survive a buffer reset.
  for (bool Lexical : {false, true}) {
    auto Bad = "int invalid(int a); double invalid(double a);\n" + Source;
    if (Lexical)
      Bad += "  /*";
    TypeLibrary Rejected, Private;
    const auto Errors = parseCTypes(Bad, Rejected, Options).Problems;
    ASSERT_FALSE(Errors.empty());
    const auto Error = readFreshHeader(Bad, Private);
    ASSERT_TRUE(Error);
    EXPECT_EQ(Error->Line, Errors.front().Line);
    EXPECT_EQ(Error->Column, Errors.front().Column);
    EXPECT_EQ(Error->Message, Errors.front().Message);
  }
}

TEST(TypeParse, FreshHeaderKeepsAliasPrecedenceAndDuplicateDiagnostics) {
  const llvm::StringRef Source = "typedef int result;\n"
                                 "result first(int a) __asm__(\"second\");\n"
                                 "double second(double b);\n"
                                 "result third(int c) __asm__(\"second\");\n";
  ParseOptions Options;
  Options.Origin = TypeOrigin::Header;
  TypeLibrary Edited, Fresh;
  const auto Edit = parseCTypes(Source, Edited, Options);
  ASSERT_TRUE(Edit.ok());
  EXPECT_EQ(Edit.Prototypes,
            (std::vector<std::string>{"first", "second", "third"}));
  ASSERT_FALSE(readFreshHeader(Source, Fresh));
  RenderOptions Show;
  Show.Prototypes = true;
  EXPECT_EQ(renderTypes(Fresh, {}, Show), renderTypes(Edited, {}, Show));

  const std::string Bad = Source.str() + "int second(int conflicting);";
  TypeLibrary Rejected, Unpublished;
  const auto Problems = parseCTypes(Bad, Rejected, Options).Problems;
  ASSERT_EQ(Problems.size(), 1u);
  const auto Error = readFreshHeader(Bad, Unpublished);
  ASSERT_TRUE(Error);
  EXPECT_EQ(Error->Line, Problems[0].Line);
  EXPECT_EQ(Error->Column, Problems[0].Column);
  EXPECT_EQ(Error->Message, Problems[0].Message);
  EXPECT_EQ(Rejected.size(), 0u);
  EXPECT_TRUE(Rejected.prototypes().empty());
}

TEST(TypeParse, ARoutineTakesItsPrototypeUnderItsAssemblerName) {
  // glibc's __REDIRECT gives strtol the name a program built with
  // _GNU_SOURCE imports it by, and C99 qualifies a parameter's array.
  TypeLibrary Library(DataModel::LP64);
  ASSERT_TRUE(
      parseCTypes(
          "extern long strtol(const char *__restrict __nptr, char "
          "**__restrict __endptr, int __base) __asm__ (\"\" "
          "\"__isoc23_strtol\") __attribute__ ((__nothrow__ , __leaf__));\n"
          "extern int getaddrinfo_a(int __mode, void *__list[__restrict], "
          "int __ent, void *__restrict __sig);\n"
          "extern int regexec(const void *__preg, const char *__String, "
          "unsigned long __nmatch, int __pmatch[__restrict __nmatch], "
          "int __eflags);",
          Library)
          .ok());
  for (const char *Name : {"strtol", "__isoc23_strtol"}) {
    const FunctionDef *Function = Library.findPrototype(Name);
    ASSERT_NE(Function, nullptr) << Name;
    ASSERT_EQ(Function->Params.size(), 3u) << Name;
    EXPECT_EQ(Function->Params[2].Name, "__base") << Name;
  }
  const FunctionDef *Lookup = Library.findPrototype("getaddrinfo_a");
  ASSERT_NE(Lookup, nullptr);
  ASSERT_EQ(Lookup->Params.size(), 4u);
  EXPECT_EQ(Library.sizeOf(*Lookup->Params[1].Type), 8u);
  // A parameter's array sized by another parameter is a pointer.
  const FunctionDef *Match = Library.findPrototype("regexec");
  ASSERT_NE(Match, nullptr);
  ASSERT_EQ(Match->Params.size(), 5u);
  EXPECT_EQ(Library.sizeOf(*Match->Params[3].Type), 8u);

  // musl's __REDIR declares a 32-bit program's stat again, with the type it
  // has, under the name of its 64-bit time.
  TypeLibrary Musl(DataModel::ILP32);
  ASSERT_TRUE(parseCTypes("struct stat { long long st_mtime; };\n"
                          "int stat(const char *__restrict, struct stat "
                          "*__restrict);\n"
                          "__typeof__(stat) stat __asm__(\"__stat_time64\");",
                          Musl)
                  .ok());
  for (const char *Name : {"stat", "__stat_time64"}) {
    const FunctionDef *Function = Musl.findPrototype(Name);
    ASSERT_NE(Function, nullptr) << Name;
    EXPECT_EQ(Function->Params.size(), 2u) << Name;
  }
  TypeLibrary Expression(DataModel::ILP32);
  EXPECT_FALSE(parseCTypes("__typeof__(1 + 2) three;", Expression).ok());
  // The long a Windows header declares, as the renderer keeps its name only
  // where the target gives it its width, reads back as that long there and
  // as the exact-width type elsewhere.
  for (const DataModel Model : {DataModel::LLP64, DataModel::LP64}) {
    TypeLibrary Chosen(Model);
    ASSERT_TRUE(parseCTypes("void tag(__typeof__(__builtin_choose_expr("
                            "sizeof(unsigned long) == 4, (unsigned long)0, "
                            "(uint32_t)0)) Tag);",
                            Chosen)
                    .ok());
    const FunctionDef *Tag = Chosen.findPrototype("tag");
    ASSERT_NE(Tag, nullptr);
    ASSERT_EQ(Tag->Params.size(), 1u);
    const TypeExprRef &Type = Tag->Params[0].Type;
    ASSERT_NE(Type, nullptr);
    EXPECT_EQ(Chosen.sizeOf(*Type), 4u);
    EXPECT_EQ(Type->Kind == TypeExprKind::Builtin &&
                  Type->TheBuiltin == Builtin::ULong,
              Model == DataModel::LLP64);
  }
  // It chooses between casts alone.
  EXPECT_FALSE(
      parseCTypes("__typeof__(__builtin_choose_expr(1, 2, 3)) x;", Expression)
          .ok());
  EXPECT_FALSE(parseCTypes("__typeof__(__builtin_choose_expr(sizeof(int) == "
                           "4, (int)0)) x;",
                           Expression)
                   .ok());

  // An x64 macOS program imports stat as stat$INODE64, which no C name
  // spells: the rendering gives it to stat as its assembler name, and the
  // reading takes both names back.
  TypeLibrary Darwin(DataModel::LP64);
  ASSERT_TRUE(parseCTypes("struct stat { long long st_size; };\n"
                          "int stat(const char *, struct stat *) "
                          "__asm(\"stat\" \"$INODE64\");",
                          Darwin)
                  .ok());
  ASSERT_NE(Darwin.findPrototype("stat$INODE64"), nullptr);
  RenderOptions Prototypes;
  Prototypes.Prototypes = true;
  const std::string Header = renderTypes(Darwin, {}, Prototypes);
  EXPECT_NE(Header.find("int32_t stat(const char *, struct stat *) "
                        "__asm__(\"stat$INODE64\");"),
            std::string::npos)
      << Header;
  EXPECT_NE(Header.find("2 prototypes"), std::string::npos) << Header;
  TypeLibrary Back(DataModel::LP64);
  ASSERT_TRUE(parseCTypes(Header, Back).ok());
  for (const char *Name : {"stat", "stat$INODE64"}) {
    const FunctionDef *Function = Back.findPrototype(Name);
    ASSERT_NE(Function, nullptr) << Name;
    EXPECT_EQ(Function->Params.size(), 2u) << Name;
  }
}

TEST(TypeParse, ATypedefOfSizeTKeepsItsName) {
  // size_t names the builtin of a pointer's width until the declarations
  // define it, as glibc's headers do; then a prototype names the typedef.
  TypeLibrary Library(DataModel::ILP32);
  ASSERT_TRUE(parseCTypes("void *early(size_t n);\n"
                          "typedef unsigned int size_t;\n"
                          "typedef int ssize_t;\n"
                          "ssize_t read(int fd, void *buf, size_t nbytes);",
                          Library)
                  .ok());
  const FunctionDef *Early = Library.findPrototype("early");
  ASSERT_NE(Early, nullptr);
  EXPECT_EQ(Early->Params[0].Type->Kind, TypeExprKind::Builtin);
  const FunctionDef *Read = Library.findPrototype("read");
  ASSERT_NE(Read, nullptr);
  EXPECT_EQ(Read->Return->Name, "ssize_t");
  EXPECT_EQ(Read->Params[2].Type->Name, "size_t");
  EXPECT_EQ(Library.sizeOf(*Read->Params[2].Type), 4u);
}

TEST(TypeParse, AnLP64ParameterPassesItsVaListByAddress) {
  // x86-64's va_list decays from an array, and AAPCS64 passes a record that
  // large by reference, under each name a C library gives it: glibc's
  // __gnuc_va_list, bionic's __va_list, musl's __isoc_va_list, Darwin's
  // __darwin_va_list.  Elsewhere it is a record local types do not hold.
  TypeLibrary Library(DataModel::LP64);
  ASSERT_TRUE(parseCTypes("int vprintf(const char *, __gnuc_va_list);\n"
                          "int vsyslog(int, const char *, __va_list);\n"
                          "int vfprintf(void *, const char *, "
                          "__isoc_va_list);\n"
                          "int vdprintf(int, const char *, "
                          "__darwin_va_list);",
                          Library)
                  .ok());
  for (const char *Name : {"vprintf", "vsyslog", "vfprintf", "vdprintf"}) {
    const FunctionDef *Function = Library.findPrototype(Name);
    ASSERT_NE(Function, nullptr) << Name;
    const TypeExpr &List = *Function->Params.back().Type;
    EXPECT_EQ(List.Kind, TypeExprKind::Pointer) << Name;
    EXPECT_EQ(Library.sizeOf(List), 8u) << Name;
  }
  TypeLibrary Record(DataModel::LP64);
  EXPECT_FALSE(
      parseCTypes("typedef __builtin_va_list __isoc_va_list;", Record).ok());
}

TEST(TypeParse, AnEnumeratorReadsPastItsAttributes) {
  // Darwin's headers mark an enumerator's availability, or its Swift name,
  // after the enumerator's name.
  TypeLibrary Library(DataModel::LP64);
  ASSERT_TRUE(
      parseCTypes(
          "typedef enum {\n"
          "  _CLOCK_REALTIME __attribute__((availability(macosx,introduced="
          "10.12))) = 0,\n"
          "  _CLOCK_MONOTONIC __attribute__((availability(macosx,introduced="
          "10.12))) = 6,\n"
          "  _CLOCK_NEXT __attribute__((swift_name(\"next\")))\n"
          "} clockid_t;\n"
          "int clock_gettime(clockid_t __clock_id, void *__tp);",
          Library)
          .ok());
  const LocalType *Clock = Library.resolve("clockid_t");
  ASSERT_NE(Clock, nullptr);
  ASSERT_EQ(Clock->Kind, TypeKind::Enum);
  ASSERT_EQ(Clock->Enum->Values.size(), 3u);
  EXPECT_EQ(Clock->Enum->Values[1].Name, "_CLOCK_MONOTONIC");
  EXPECT_EQ(Clock->Enum->Values[1].Value, 6u);
  EXPECT_EQ(Clock->Enum->Values[2].Value, 7u);
  ASSERT_NE(Library.findPrototype("clock_gettime"), nullptr);
}

TEST(TypeParse, ConvertsWithoutAProgram) {
  // A C header read and rendered as Rust and Go, and back.
  TypeLibrary Library;
  ASSERT_TRUE(parseCTypes("typedef LONG NTSTATUS;\n"
                          "typedef struct _PAIR { ULONG Low; LONG High; } "
                          "PAIR, *PPAIR;\n"
                          "NTSTATUS NTAPI Pair(PPAIR Out, ULONG Flags);",
                          Library)
                  .ok());
  for (Language Lang : {Language::Rust, Language::Go, Language::Cpp}) {
    RenderOptions Render;
    Render.Lang = Lang;
    Render.Asserts = true;
    TypeLibrary Back;
    ParseOptions Read;
    Read.Lang = Lang;
    const ParseResult Result =
        parseTypes(renderTypes(Library, {}, Render), Back, Read);
    EXPECT_TRUE(Result.ok()) << languageId(Lang).str();
    EXPECT_EQ(shapeOf(recordOf(Back, "_PAIR")), "struct{Low@0 High@4}");
  }
  RenderOptions Prototypes;
  Prototypes.Prototypes = true;
  const std::string Header = renderTypes(Library, {}, Prototypes);
  EXPECT_NE(Header.find("NTSTATUS Pair(PPAIR Out, uint32_t Flags);"),
            std::string::npos)
      << Header;
  TypeLibrary Back;
  ASSERT_TRUE(parseCTypes(Header, Back).ok());
  ASSERT_NE(Back.findPrototype("Pair"), nullptr);
  EXPECT_EQ(Back.findPrototype("Pair")->Params[1].Name, "Flags");
}

TEST(TypeParse, ExactLongDoublesReadBackAsTheProgramsOwn) {
  // The prelude declares the name twice, once for compilers whose long
  // double is as large; both read as the long double, which only the
  // program's of that size is.
  for (const auto &[Model, ABI] :
       {std::pair(DataModel::LP64, RecordABI::Itanium),
        std::pair(DataModel::ILP32, RecordABI::MinGW32),
        std::pair(DataModel::LLP64, RecordABI::Microsoft)}) {
    TypeLibrary Library(Model);
    Library.setRecordABI(ABI);
    ASSERT_TRUE(parseCTypes("typedef long double real;\n"
                            "struct L { char c; long double d; double e; "
                            "real r; };",
                            Library)
                    .ok());
    for (const BuiltinSpelling Spelling :
         {BuiltinSpelling::Portable, BuiltinSpelling::Windows}) {
      RenderOptions Render;
      Render.Spelling = Spelling;
      Render.Asserts = true;
      const std::string Header = renderTypes(Library, {}, Render);
      TypeLibrary Back(Model);
      Back.setRecordABI(ABI);
      const ParseResult Result = parseCTypes(Header, Back);
      ASSERT_TRUE(Result.ok()) << Header;
      const RecordDef &L = recordOf(Back, "L");
      ASSERT_EQ(L.Members.size(), 4u);
      ASSERT_TRUE(L.Members[1].Type);
      EXPECT_EQ(L.Members[1].Type->Kind, TypeExprKind::Builtin) << Header;
      // The portable spelling of a long double of eight bytes is a double.
      EXPECT_EQ(L.Members[1].Type->TheBuiltin,
                Spelling == BuiltinSpelling::Portable &&
                        Library.builtinBytes(Builtin::LongDouble) == 8
                    ? Builtin::Double
                    : Builtin::LongDouble);
      EXPECT_EQ(shapeOf(L), shapeOf(recordOf(Library, "L")));
      EXPECT_EQ(Back.types().size(), Library.types().size()) << Header;
    }
  }
  TypeLibrary Narrow(DataModel::LLP64);
  const ParseResult Wrong =
      parseCTypes("struct W { neverd_long_double_16 d; };", Narrow);
  ASSERT_EQ(Wrong.Problems.size(), 1u);
  EXPECT_EQ(Wrong.Problems[0].Message,
            "'neverd_long_double_16' is a long double of 16 bytes, where the "
            "program's is of 8");
}

TEST(TypeParse, HeaderPragmasNameTheSystemHeaderOfTheTypesAfterThem) {
  // A library of a system's headers names the header of each type, which
  // a C header of the program's includes on that system.
  TypeLibrary Library;
  ASSERT_TRUE(parseCTypes("struct before { int a; };\n"
                          "#pragma neverd_header(\"sys/stat.h\")\n"
                          "typedef struct { int x; } anon_t;\n"
                          "typedef struct tagged tagged;\n"
                          "struct tagged { int y; };\n"
                          "enum mode { MODE_A };\n"
                          "typedef enum mode mode;\n"
                          "#pragma neverd_header()\n"
                          "struct after { int z; };\n",
                          Library)
                  .ok());
  EXPECT_EQ(Library.find("before")->Header, "");
  EXPECT_EQ(Library.find("anon_t")->Header, "sys/stat.h");
  EXPECT_EQ(Library.find("tagged")->Header, "sys/stat.h");
  EXPECT_EQ(Library.find("after")->Header, "");
  // C names a record by its name alone where a typedef of the name lets it.
  EXPECT_TRUE(Library.find("anon_t")->TypedefNamed);
  EXPECT_TRUE(Library.find("tagged")->TypedefNamed);
  EXPECT_TRUE(Library.find("mode")->TypedefNamed);
  EXPECT_FALSE(Library.find("before")->TypedefNamed);
  TypeLibrary Wrong;
  const ParseResult Bad = parseCTypes(
      "#pragma neverd_header(stdio.h)\nstruct s { int a; };\n", Wrong);
  ASSERT_EQ(Bad.Problems.size(), 1u);
  EXPECT_EQ(Bad.Problems[0].Message,
            "#pragma neverd_header takes a header's name in quotes");
}

TEST(TypeParse, AHeadersOwnRenamesLeaveTheSystemsNames) {
  // A header NeverD renders names the system's types otherwise for another
  // system's compilers (#define X neverd_X); read back, they are the
  // system's.
  TypeLibrary Library(DataModel::LP64);
  ASSERT_TRUE(parseCTypes("#define __off_t neverd___off_t\n"
                          "typedef long __off_t;\n"
                          "struct file { __off_t offset; };\n",
                          Library)
                  .ok());
  EXPECT_NE(Library.find("__off_t"), nullptr);
  EXPECT_EQ(Library.find("neverd___off_t"), nullptr);
}

TEST(TypeParse, APackOfTheABIsOwnLimitIsNoPacking) {
  // The i386 System V ABI aligns long long to four, as pack(4) does; a
  // tighter pack stays the record's.
  TypeLibrary Library(DataModel::ILP32);
  Library.setRecordABI(RecordABI::I386SystemV);
  ASSERT_TRUE(parseCTypes("#pragma pack(push, 4)\n"
                          "struct loose { char c; long long q; };\n"
                          "#pragma pack(pop)\n"
                          "#pragma pack(push, 2)\n"
                          "struct tight { char c; long long q; };\n"
                          "#pragma pack(pop)\n",
                          Library)
                  .ok());
  EXPECT_EQ(recordOf(Library, "loose").Pack, 0u);
  EXPECT_EQ(recordOf(Library, "tight").Pack, 2u);
  EXPECT_EQ(shapeOf(recordOf(Library, "loose")), "struct{c@0 q@4}");
}

TEST(TypeParse, ARecordsTypedefRendersBeforeWhatNamesIt) {
  // EDK II's PEI notification: the record holds a function pointer whose
  // parameter is the record's typedef, which the rendering must declare
  // first; what holds the typedef by value still follows the record.
  TypeLibrary Library(DataModel::LP64);
  ASSERT_TRUE(parseCTypes("typedef struct _NOTIFY NOTIFY;\n"
                          "typedef int (*NOTIFY_ENTRY)(NOTIFY *Notify, "
                          "void *Ppi);\n"
                          "struct _NOTIFY { unsigned long Flags; "
                          "NOTIFY_ENTRY Notify; };\n"
                          "typedef struct { NOTIFY Inner; int Count; } "
                          "HOLDER;\n",
                          Library)
                  .ok());
  for (const LocalType *Root :
       {Library.find("NOTIFY"), Library.find("NOTIFY_ENTRY"),
        Library.find("_NOTIFY"), Library.find("HOLDER")}) {
    ASSERT_NE(Root, nullptr);
    const std::string Header = renderTypes(Library, {Root}, RenderOptions());
    TypeLibrary Back(DataModel::LP64);
    const ParseResult Read = parseCTypes(Header, Back);
    EXPECT_TRUE(Read.ok()) << Root->Name << ": "
                           << Read.Problems.front().Message << "\n"
                           << Header;
  }
  const std::string All = renderTypes(Library, {}, RenderOptions());
  EXPECT_LT(All.find("typedef struct _NOTIFY NOTIFY;"),
            All.find("(*NOTIFY_ENTRY)("))
      << All;
  TypeLibrary Back(DataModel::LP64);
  ASSERT_TRUE(parseCTypes(All, Back).ok()) << All;
  EXPECT_EQ(recordOf(Back, "HOLDER").Size, 24u);
}

TEST(TypeParse, ChecksStaticAssertions) {
  TypeLibrary Library;
  EXPECT_TRUE(parseCTypes(R"(
    struct A { char c; int i; };
    _Static_assert(sizeof(struct A) == 8, "A");
    _Static_assert(offsetof(struct A, i) == 0x4, "A.i");
  )",
                          Library)
                  .ok());
  const ParseResult Wrong = parseCTypes(
      "struct B { int i; };\n_Static_assert(sizeof(struct B) == 3, \"B\");",
      Library);
  ASSERT_EQ(Wrong.Problems.size(), 1u);
  EXPECT_EQ(Wrong.Problems[0].Line, 2u);
  EXPECT_EQ(Wrong.Problems[0].Message, "a static assertion fails: B");
}

TEST(TypeParse, SizesAMemberReachedThroughANullPointer) {
  // As RTL_FIELD_SIZE and RTL_SIZEOF_THROUGH_FIELD spell it.
  TypeLibrary Library;
  EXPECT_TRUE(parseCTypes(R"(
    typedef struct _A {
      char c;
      struct { short s; long long q; };
      struct { int i; char b[3]; } n;
    } A;
    typedef A __unaligned *PA, __unaligned *OTHER_PA;
    typedef PA ALIAS_PA;
    _Static_assert(sizeof(((A *)0)->q) == 8, "A.q");
    _Static_assert(sizeof(((PA)0)->q) == 8, "PA.q");
    _Static_assert(sizeof(((ALIAS_PA)0)->n.b) == 3, "ALIAS_PA.n.b");
    _Static_assert(sizeof(((OTHER_PA)0)->n.b) == 3, "OTHER_PA.n.b");
    _Static_assert(sizeof(((A *)0)->n.b) == 3, "A.n.b");
    _Static_assert(__builtin_offsetof(A, q) + sizeof(((A *)0)->q) == 24,
                   "A through q");
  )",
                          Library)
                  .ok());
  const ParseResult Missing = parseCTypes(
      "_Static_assert(sizeof(((A *)0)->z) == 1, \"A.z\");", Library);
  ASSERT_EQ(Missing.Problems.size(), 1u);
  EXPECT_EQ(Missing.Problems[0].Message, "no member 'z' to take the size of");
}

TEST(TypeParse, ReportsWhereAndChangesNothingOnAProblem) {
  TypeLibrary Library;
  const ParseResult Result = parseCTypes(
      "struct Good { int a; };\nstruct Bad {\n  DWORD x;\n};", Library);
  ASSERT_EQ(Result.Problems.size(), 1u);
  EXPECT_EQ(Result.Problems[0].Line, 3u);
  EXPECT_EQ(Result.Problems[0].Column, 3u);
  EXPECT_EQ(Result.Problems[0].Message, "'DWORD' names no type");
  // The whole source reads, or none of it.
  EXPECT_EQ(Library.find("Good"), nullptr);
}

TEST(TypeParse, ReportsAProblemOnceInATypedefOfARecord) {
  TypeLibrary Library;
  const ParseResult Result =
      parseCTypes("typedef struct _A {\n  PVOID p;\n  ULONG n;\n} A, *PA;\n"
                  "typedef struct _B { HANDLE h; } B;",
                  Library);
  // Each declaration's first problem, none from the declarators after the
  // body a problem left.
  ASSERT_EQ(Result.Problems.size(), 2u);
  EXPECT_EQ(Result.Problems[0].Line, 2u);
  EXPECT_EQ(Result.Problems[1].Line, 5u);
  EXPECT_EQ(Result.Problems[1].Message, "'HANDLE' names no type");
}

TEST(TypeParse, FixedEnumDeclarationSurvivesTheTypeInventoryRoundTrip) {
  TypeLibrary Original(DataModel::LLP64);
  ASSERT_TRUE(parseCTypes("typedef enum {} PropertyId;", Original).ok());
  TypeLibrary Recovered(DataModel::LLP64);
  const auto Result = parseCTypes(renderTypes(Original, {}, {}), Recovered);
  ASSERT_TRUE(Result.ok());
  EXPECT_EQ(Result.Types, (std::vector<std::string>{"PropertyId"}));
  const auto *Type = Recovered.find("PropertyId");
  ASSERT_TRUE(Type && Type->Enum);
  EXPECT_EQ(Type->Enum->Underlying, Builtin::Int);
  EXPECT_TRUE(Type->Enum->Values.empty());
}

TEST(TypeParse, ReadsCpp) {
  ParseOptions Options;
  Options.Lang = Language::Cpp;
  const TypeLibrary Library = parsed(R"(
    struct alignas(8) Point { int x; int y; };
    enum class Mode : unsigned short { Off, On };
    struct Shape { Point Origin; Mode Kind; };
    static_assert(sizeof(Shape) == 0x10, "Shape");
  )",
                                     Options);
  EXPECT_EQ(shapeOf(recordOf(Library, "Shape")), "struct{Origin@0 Kind@8}");
}

namespace {

/// Renders every type of \p Library as C with layout checks, reads it back,
/// and expects each record to lay out as it did: the same size and members.
void expectRoundTrip(const TypeLibrary &Library, Language Lang,
                     BuiltinSpelling Spelling = BuiltinSpelling::Windows) {
  RenderOptions Render;
  Render.Lang = Lang;
  Render.Spelling = Spelling;
  Render.Asserts = true;
  const std::string Source = renderTypes(Library, {}, Render);
  TypeLibrary Back(Library.dataModel());
  ParseOptions Options;
  Options.Lang = Lang;
  const ParseResult Result = parseTypes(Source, Back, Options);
  for (const SourceProblem &Problem : Result.Problems) {
    // Show the line a problem is on.
    llvm::SmallVector<llvm::StringRef, 0> Lines;
    llvm::StringRef(Source).split(Lines, '\n');
    ADD_FAILURE() << Problem.Line << ":" << Problem.Column << ": "
                  << Problem.Message << "\n  "
                  << (Problem.Line && Problem.Line <= Lines.size()
                          ? Lines[Problem.Line - 1].str()
                          : "");
    return;
  }
  unsigned Records = 0;
  for (const LocalType *Type : Library.types()) {
    if (!Type->Record || !Type->Record->Defined)
      continue;
    ++Records;
    const LocalType *Read = Back.find(Type->Name);
    ASSERT_NE(Read, nullptr) << Type->Name;
    ASSERT_TRUE(Read->Record) << Type->Name;
    EXPECT_EQ(Read->Record->Size, Type->Record->Size) << Type->Name;
    // The renderer's fillers move members and hold no data.
    std::string Expected = leaves(*Type->Record);
    std::string Actual;
    const std::string ReadLeaves = leaves(*Read->Record);
    for (llvm::StringRef Leaf : llvm::split(ReadLeaves, ' '))
      if (!Leaf.empty() && !Leaf.starts_with("__filler") &&
          !Leaf.starts_with("__size@") && !Leaf.starts_with("_filler") &&
          !Leaf.starts_with("_size@"))
        Actual += Leaf.str() + " ";
    EXPECT_EQ(Actual, Expected) << Type->Name;
  }
  EXPECT_GT(Records, 0u);
}

} // namespace

TEST(TypeParse, ReadsRust) {
  ParseOptions Options;
  Options.Lang = Language::Rust;
  const TypeLibrary Library = parsed(R"(
    use core::ffi::c_void;
    /// A device.
    #[repr(C)]
    #[derive(Clone, Copy)]
    pub struct Device {
        pub Kind: u16,
        pub Anonymous: Device_0,
        pub Next: *mut Device,
        pub Dispatch: Option<unsafe extern "system" fn(*mut Device, *mut c_void) -> i32>,
        /// Locked bit 0, Count bits 4..10
        pub _bitfield: u32,
    }
    #[repr(C)]
    pub union Device_0 {
        pub Value: u64,
        pub Bytes: [u8; 8],
    }
    impl Device {
        pub const fn Count(&self) -> i32 { ((self._bitfield << 21) as i32) >> 25 }
    }
    pub type Mode = i32;
    pub const Off: Mode = 0;
    pub const On: Mode = 0x10;
    #[repr(C, packed(1))]
    pub struct Packed { pub Tag: u8, pub Value: u32 }
    const _: () = assert!(core::mem::size_of::<Packed>() == 5);
  )",
                                     Options);
  const RecordDef &Device = recordOf(Library, "Device");
  EXPECT_EQ(shapeOf(Device), "struct{Kind@0 union@8{Value@0 Bytes@0} Next@16 "
                             "Dispatch@24 Locked@256b:1 Count@260b:7}");
  EXPECT_EQ(Library.find("Device_0"), nullptr);
  // The accessor reads Count signed.
  EXPECT_EQ(Device.Members[5].Type->TheBuiltin, Builtin::Int);
  EXPECT_EQ(Library.find("Mode")->Enum->Values[1].Value, 0x10u);
  EXPECT_EQ(recordOf(Library, "Packed").Size, 5u);
}

TEST(TypeParse, ReadsGo) {
  ParseOptions Options;
  Options.Lang = Language::Go;
  const TypeLibrary Library = parsed(R"(
    package types

    import "unsafe"

    // Device: 0x30 (48) bytes.
    type Device struct {
    	Kind      uint16
    	_         [6]byte
    	Anonymous Device_0
    	Next      *Device
    	Dispatch  uintptr
    	_bitfield uint32 // 0x20 Locked bit 0, Count bits 4..10
    	_         [4]byte
    	Name_     [8]byte // 0x28 uint64, unaligned
    }

    // Device_0: the anonymous union at Device+0x08, 0x8 bytes; read it
    // through its accessors.
    type Device_0 struct {
    	raw [1]uint64
    }

    func (s *Device_0) Value() *uint64 { return (*uint64)(unsafe.Pointer(s)) }
    func (s *Device_0) Bytes() *[8]uint8 { return (*[8]uint8)(unsafe.Pointer(s)) }
    func (s *Device) Count() int32 { return int32(s._bitfield<<21) >> 25 }
    func (s *Device) Name() *uint64 { return (*uint64)(unsafe.Pointer(&s.Name_)) }

    type Mode int32

    const (
    	Off Mode = 0
    	On  Mode = 0x10
    )

    // Packed: 0x5 (5) bytes, packed to 1.
    type Packed struct {
    	Tag    uint8
    	Value_ [4]byte // 0x1 uint32, unaligned
    }

    func (s *Packed) Value() *uint32 { return (*uint32)(unsafe.Pointer(&s.Value_)) }

    var _ = [1]int{}[unsafe.Sizeof(Packed{})-0x5]
  )",
                                     Options);
  const RecordDef &Device = recordOf(Library, "Device");
  EXPECT_EQ(shapeOf(Device),
            "struct{Kind@0 union@8{Value@0 Bytes@0} Next@16 Dispatch@24 "
            "Locked@256b:1 Count@260b:7 Name@40}");
  EXPECT_EQ(Library.find("Device_0"), nullptr);
  EXPECT_EQ(Device.Size, 48u);
  // The accessor reads Count signed.
  EXPECT_EQ(Device.Members[5].Type->TheBuiltin, Builtin::Int);
  EXPECT_EQ(Library.find("Mode")->Enum->Values[1].Value, 0x10u);
  const RecordDef &Packed = recordOf(Library, "Packed");
  EXPECT_EQ(Packed.Size, 5u);
  EXPECT_EQ(shapeOf(Packed), "struct{Tag@0 Value@1}");
}

TEST(TypeParse, ReadsBackTheFixtureAsRendered) {
  auto Library = importPDBTypes(NEVERD_TYPES_FIXTURES "/local_types.pdb");
  ASSERT_TRUE(bool(Library)) << llvm::toString(Library.takeError());
  for (BuiltinSpelling Spelling :
       {BuiltinSpelling::Portable, BuiltinSpelling::Windows,
        BuiltinSpelling::Keywords})
    expectRoundTrip(**Library, Language::C, Spelling);
  expectRoundTrip(**Library, Language::Cpp);
  expectRoundTrip(**Library, Language::Rust);
  expectRoundTrip(**Library, Language::Go);
}

namespace {

/// Each named member with the builtin it holds, through records in place
/// and arrays, if it holds one; not the renderers' fillers, which hold no
/// data.
void leafBuiltins(const RecordDef &Record,
                  std::map<std::string, std::optional<Builtin>> &Out) {
  for (const Member &Field : Record.Members) {
    const llvm::StringRef Name = Field.Name;
    if (!Field.Type || Name.starts_with("_filler") ||
        Name.starts_with("__filler") || Name.starts_with("_size") ||
        Name.starts_with("__size"))
      continue;
    if (Field.isAnonymous()) {
      leafBuiltins(*Field.Type->Record, Out);
      continue;
    }
    const TypeExpr *Type = Field.Type.get();
    while (Type->Kind == TypeExprKind::Array && Type->Element)
      Type = Type->Element.get();
    Out[Field.Name] = Type->Kind == TypeExprKind::Builtin
                          ? std::optional<Builtin>(Type->TheBuiltin)
                          : std::nullopt;
  }
}

/// \p Library rendered as \p Lang in Windows' names reads back with every
/// member of a Windows-named builtin of that builtin.
void expectWindowsNamesKept(const TypeLibrary &Library, Language Lang) {
  expectRoundTrip(Library, Lang, BuiltinSpelling::Windows);
  RenderOptions Render;
  Render.Lang = Lang;
  Render.Spelling = BuiltinSpelling::Windows;
  TypeLibrary Back(Library.dataModel());
  ParseOptions Read;
  Read.Lang = Lang;
  ASSERT_TRUE(parseTypes(renderTypes(Library, {}, Render), Back, Read).ok());
  unsigned Compared = 0;
  for (const LocalType *Type : Library.types()) {
    if (!Type->Record || !Type->Record->Defined)
      continue;
    std::map<std::string, std::optional<Builtin>> Original, ReadBack;
    leafBuiltins(*Type->Record, Original);
    leafBuiltins(recordOf(Back, Type->Name), ReadBack);
    std::string Expected, Actual;
    for (const auto &[Name, Held] : Original) {
      if (!Held || !windowsTypedef(*Held))
        continue;
      Expected += Name + ":" + builtinInfo(*Held).Windows + " ";
      const auto Found = ReadBack.find(Name);
      Actual += Name + ":" +
                (Found != ReadBack.end() && Found->second
                     ? builtinInfo(*Found->second).Windows
                     : "?") +
                " ";
      ++Compared;
    }
    EXPECT_EQ(Actual, Expected) << Type->Name;
  }
  EXPECT_GT(Compared, 0u);
}

} // namespace

TEST(TypeParse, RustAndGoInWindowsNamesKeepEachBuiltin) {
  // LONG and ULONG come back as themselves, where i32 and u32 would read
  // as int and unsigned int.
  auto Library = importPDBTypes(NEVERD_TYPES_FIXTURES "/local_types.pdb");
  ASSERT_TRUE(bool(Library)) << llvm::toString(Library.takeError());
  expectWindowsNamesKept(**Library, Language::Rust);
  expectWindowsNamesKept(**Library, Language::Go);

  // Without their aliases too, as a type is edited alone; and an alias that
  // would make one another width fails where it stands.
  ParseOptions Read;
  Read.Lang = Language::Rust;
  const TypeLibrary Alone = parsed(
      "#[repr(C)]\npub struct S { pub a: ULONG, pub b: UINT, pub c: CHAR }\n",
      Read);
  const RecordDef &S = recordOf(Alone, "S");
  ASSERT_EQ(S.Members.size(), 3u);
  EXPECT_EQ(S.Members[0].Type->TheBuiltin, Builtin::ULong);
  EXPECT_EQ(S.Members[1].Type->TheBuiltin, Builtin::UInt);
  EXPECT_EQ(S.Members[2].Type->TheBuiltin, Builtin::Char);
  EXPECT_EQ(Alone.find("ULONG"), nullptr);
  TypeLibrary Wrong;
  const ParseResult Result =
      parseTypes("#[repr(C)]\npub struct T { pub a: ULONG }\n"
                 "pub type ULONG = u64;\n",
                 Wrong, Read);
  ASSERT_EQ(Result.Problems.size(), 1u);
  EXPECT_EQ(Result.Problems[0].Line, 3u);
  EXPECT_EQ(Result.Problems[0].Column, 10u);
  EXPECT_EQ(Result.Problems[0].Message,
            "'ULONG' is the builtin of 4 bytes that Windows names so; an alias "
            "cannot make it another");

  // Go reads them so too, through an alias or a defined type.
  ParseOptions ReadGo;
  ReadGo.Lang = Language::Go;
  const TypeLibrary GoAlone = parsed(
      "package types\n\ntype S struct {\n\tA ULONG\n\tB UINT\n}\n", ReadGo);
  const RecordDef &GoS = recordOf(GoAlone, "S");
  ASSERT_EQ(GoS.Members.size(), 2u);
  EXPECT_EQ(GoS.Members[0].Type->TheBuiltin, Builtin::ULong);
  EXPECT_EQ(GoS.Members[1].Type->TheBuiltin, Builtin::UInt);
  TypeLibrary GoWrong;
  const ParseResult GoResult =
      parseTypes("package types\n\ntype ULONG uint64\n", GoWrong, ReadGo);
  ASSERT_EQ(GoResult.Problems.size(), 1u);
  EXPECT_EQ(GoResult.Problems[0].Line, 3u);
  EXPECT_EQ(GoResult.Problems[0].Message,
            "'ULONG' is the builtin of 4 bytes that Windows names so; a type "
            "cannot make it another");
}

TEST(TypeParseKernel, ReadsBackEveryKernelTypeAsRendered) {
  const char *Path = std::getenv("NEVERD_TYPES_NTKRNLMP");
  if (!Path)
    GTEST_SKIP() << "NEVERD_TYPES_NTKRNLMP is not set";
  auto Library = importPDBTypes(Path);
  ASSERT_TRUE(bool(Library)) << llvm::toString(Library.takeError());
  expectRoundTrip(**Library, Language::C);
  expectRoundTrip(**Library, Language::Rust);
  expectWindowsNamesKept(**Library, Language::Rust);
  expectRoundTrip(**Library, Language::Go);
  expectWindowsNamesKept(**Library, Language::Go);
}
