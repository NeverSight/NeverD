//===- MicrosoftDecorationTests.cpp - Types decorated names state ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/types/MicrosoftDecoration.h"
#include "neverd/types/TypeRender.h"

#include <gtest/gtest.h>
#include <memory>
#include <optional>
#include <string>

using namespace neverd::types;

namespace {

/// The C declaration of the function type \p Name states, as `f`, or
/// "none".  The names are clang's for the declarations in the comments.
std::string declared(const char *Name, unsigned PointerBytes = 8) {
  const std::optional<FunctionDef> Function =
      microsoftDecoratedFunction(Name, PointerBytes);
  if (!Function)
    return "none";
  const TypeLibrary Library(PointerBytes == 8 ? DataModel::LLP64
                                              : DataModel::ILP32);
  RenderOptions Options;
  Options.Lang = Language::C;
  Options.Spelling = BuiltinSpelling::Keywords;
  return TypeSpeller(Library, Options)
      .spell(*makeFunction(std::make_shared<FunctionDef>(*Function)), "f");
}

} // namespace

TEST(MicrosoftDecoration, AFunctionsNameStatesItsWholeType) {
  // double scale(double, float, short);
  EXPECT_EQ(declared("?scale@@YANNMF@Z"),
            "double __cdecl f(double, float, short)");
  // void none(void);
  EXPECT_EQ(declared("?none@@YAXXZ"), "void __cdecl f(void)");
  // wchar_t widen(char); bool flag(bool);
  EXPECT_EQ(declared("?widen@@YA_WD@Z"), "wchar_t __cdecl f(char)");
  EXPECT_EQ(declared("?flag@@YA_N_N@Z"), "bool __cdecl f(bool)");
  // void variadic(const char *, ...);
  EXPECT_EQ(declared("?variadic@@YAXPEBDZZ"),
            "void __cdecl f(const char *, ...)");
  // int callback(void *, unsigned int (*)(int));
  EXPECT_EQ(declared("?callback@@YAHPEAXP6AIH@Z@Z"),
            "int __cdecl f(void *, unsigned int (__cdecl *)(int))");
  // void refs(int &, const Item &): references are pointers in C.
  EXPECT_EQ(declared("?refs@@YAXAEAHAEBUItem@@@Z"),
            "void __cdecl f(int *, const struct Item *)");
  // Color tint(Color); int ns::walk(ns::Node *);
  EXPECT_EQ(declared("?tint@@YA?AW4Color@@W41@@Z"),
            "enum Color __cdecl f(enum Color)");
  EXPECT_EQ(declared("?walk@ns@@YAHPEAUNode@1@@Z"),
            "int __cdecl f(struct ns__Node *)");
  // Item byValue(Item): records by value are the library's to lay out.
  EXPECT_EQ(declared("?byValue@@YA?AUItem@@U1@@Z"),
            "struct Item __cdecl f(struct Item)");
}

TEST(MicrosoftDecoration, AMemberFunctionTakesItsObjectFirst) {
  // long Process::AddItem(Item *, unsigned long long);
  EXPECT_EQ(declared("?AddItem@Process@@QEAAJPEAUItem@@_K@Z"),
            "long __cdecl f(struct Process *this, struct Item *, unsigned "
            "long long)");
  // int Process::Count() const; virtual int Process::Virt(int);
  EXPECT_EQ(declared("?Count@Process@@QEBAHXZ"),
            "int __cdecl f(const struct Process *this)");
  EXPECT_EQ(declared("?Virt@Process@@UEAAHH@Z"),
            "int __cdecl f(struct Process *this, int)");
  // int Process::operator+(int);
  EXPECT_EQ(declared("??HProcess@@QEAAHH@Z"),
            "int __cdecl f(struct Process *this, int)");
  // static Process *Process::GetCurrent(int) takes no object.
  EXPECT_EQ(declared("?GetCurrent@Process@@SAPEAU1@H@Z"),
            "struct Process *__cdecl f(int)");
  // i386 states __thiscall and __stdcall, and 4-byte pointers.
  EXPECT_EQ(declared("?AddItem@Process@@QAEJPAUItem@@_K@Z", 4),
            "long __thiscall f(struct Process *this, struct Item *, "
            "unsigned long long)");
  EXPECT_EQ(declared("?callback@@YGHPAXP6AIH@Z@Z", 4),
            "int __stdcall f(void *, unsigned int (__cdecl *)(int))");
}

TEST(MicrosoftDecoration, ANameOfNoOrdinaryFunctionStatesNone) {
  // Constructors and destructors; a member function's record result, which
  // comes back through storage passed after `this`.
  EXPECT_EQ(declared("??0Process@@QEAA@H@Z"), "none");
  EXPECT_EQ(declared("??1Process@@QEAA@XZ"), "none");
  EXPECT_EQ(declared("?Make@Process@@QEAA?AUItem@@H@Z"), "none");
  // __vectorcall, and a member pointer's word.
  EXPECT_EQ(declared("?vec@@YQHH@Z"), "none");
  EXPECT_EQ(declared("?memberPtr@@YAHPEQProcess@@H@Z"), "none");
  // A variable, C names, and names that do not decode.
  EXPECT_EQ(declared("?g_value@@3HA"), "none");
  EXPECT_EQ(declared("printf"), "none");
  EXPECT_EQ(declared("_Sleep@4"), "none");
  EXPECT_EQ(declared("?x"), "none");
  EXPECT_EQ(declared("?scale@@YANNMF@Zjunk"), "none");
}
