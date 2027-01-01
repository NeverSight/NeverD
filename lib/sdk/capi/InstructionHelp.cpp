//===- InstructionHelp.cpp - Built-in instruction reference ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Find the entry a listing's mnemonic names and write it in a language.
///
/// The reference is data (resources/isa), not code: a file of entries per
/// instruction-set family, and one shared file of the labels, categories and
/// spelling notes every reply uses, each text in every interface language.
/// This file knows only how a family spells its mnemonics: which entry `jz`,
/// `addseq`, `vpaddd`, `bne+`, `c.addi` or `push20` is, and what the spelling
/// adds to it.
///
//===----------------------------------------------------------------------===//

#include "InstructionHelp.h"

#include "JSONText.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/ErrorHandling.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace neverd::sdk::instruction_help {
namespace {

using llvm::json::Array;
using llvm::json::Object;
using llvm::json::Value;

constexpr int SchemaVersion = 1;

// The reference's documents, embedded by cmake/NeverDEmbedBytes.cmake.
constexpr unsigned char CommonData[] = {
#include "common.json.inc"
};
constexpr unsigned char X86Data[] = {
#include "x86.json.inc"
};
constexpr unsigned char ARM64Data[] = {
#include "arm64.json.inc"
};
constexpr unsigned char ARMData[] = {
#include "arm.json.inc"
};
constexpr unsigned char MIPSData[] = {
#include "mips.json.inc"
};
constexpr unsigned char RISCVData[] = {
#include "riscv.json.inc"
};
constexpr unsigned char PPCData[] = {
#include "ppc.json.inc"
};
constexpr unsigned char EVMData[] = {
#include "evm.json.inc"
};
constexpr unsigned char SBFData[] = {
#include "sbf.json.inc"
};
constexpr unsigned char JVMData[] = {
#include "jvm.json.inc"
};
constexpr unsigned char DEXData[] = {
#include "dex.json.inc"
};
constexpr unsigned char PythonData[] = {
#include "python.json.inc"
};
constexpr unsigned char LuaData[] = {
#include "lua.json.inc"
};
constexpr unsigned char LuaJITData[] = {
#include "luajit.json.inc"
};
constexpr unsigned char LuauData[] = {
#include "luau.json.inc"
};
constexpr unsigned char LuaStackData[] = {
#include "luastack.json.inc"
};
constexpr unsigned char WasmData[] = {
#include "wasm.json.inc"
};
constexpr unsigned char CILData[] = {
#include "cil.json.inc"
};
constexpr unsigned char AVRData[] = {
#include "avr.json.inc"
};
constexpr unsigned char M68KData[] = {
#include "m68k.json.inc"
};
constexpr unsigned char SPARCData[] = {
#include "sparc.json.inc"
};
constexpr unsigned char XtensaData[] = {
#include "xtensa.json.inc"
};
constexpr unsigned char SPUData[] = {
#include "spu.json.inc"
};

template <size_t N> llvm::StringRef bytes(const unsigned char (&Data)[N]) {
  return llvm::StringRef(reinterpret_cast<const char *>(Data), N);
}

struct FamilyInfo {
  Family Id;
  llvm::StringLiteral Key;
  llvm::StringLiteral Name;
  llvm::StringRef Source;
};

llvm::ArrayRef<FamilyInfo> familyTable() {
  static const FamilyInfo Table[] = {
      {Family::X86, "x86", "x86 / x86-64", bytes(X86Data)},
      {Family::ARM64, "arm64", "AArch64", bytes(ARM64Data)},
      {Family::ARM, "arm", "ARM (A32/T32)", bytes(ARMData)},
      {Family::MIPS, "mips", "MIPS", bytes(MIPSData)},
      {Family::RISCV, "riscv", "RISC-V", bytes(RISCVData)},
      {Family::PPC, "ppc", "PowerPC", bytes(PPCData)},
      {Family::EVM, "evm", "EVM", bytes(EVMData)},
      {Family::SBF, "sbf", "Solana SBF", bytes(SBFData)},
      {Family::JVM, "jvm", "JVM", bytes(JVMData)},
      {Family::DEX, "dex", "Dalvik / DEX", bytes(DEXData)},
      {Family::Python, "python", "CPython bytecode", bytes(PythonData)},
      {Family::Lua, "lua", "Lua", bytes(LuaData)},
      {Family::LuaJIT, "luajit", "LuaJIT", bytes(LuaJITData)},
      {Family::Luau, "luau", "Luau", bytes(LuauData)},
      {Family::LuaStack, "luastack", "Classic Lua", bytes(LuaStackData)},
      {Family::Wasm, "wasm", "WebAssembly", bytes(WasmData)},
      {Family::CIL, "cil", "CIL", bytes(CILData)},
      {Family::AVR, "avr", "AVR", bytes(AVRData)},
      {Family::M68K, "m68k", "M68000", bytes(M68KData)},
      {Family::SPARC, "sparc", "SPARC", bytes(SPARCData)},
      {Family::Xtensa, "xtensa", "Xtensa", bytes(XtensaData)},
      {Family::SPU, "spu", "Cell SPU", bytes(SPUData)},
  };
  return Table;
}

const FamilyInfo &infoOf(Family F) {
  for (const FamilyInfo &Info : familyTable())
    if (Info.Id == F)
      return Info;
  llvm_unreachable("every instruction-set family has a table row");
}

//===----------------------------------------------------------------------===//
// The embedded documents
//===----------------------------------------------------------------------===//

struct Database {
  Object Common;
  std::vector<Object> Families; // Parallel to familyTable().
  std::string Error;            // Why the documents do not load, else empty.
};

std::optional<Object> parseDocument(llvm::StringRef Name, llvm::StringRef Text,
                                    std::string &Error) {
  auto Parsed = llvm::json::parse(Text);
  if (!Parsed) {
    Error = (Name + ": " + llvm::toString(Parsed.takeError())).str();
    return std::nullopt;
  }
  Object *Root = Parsed->getAsObject();
  if (!Root) {
    Error = (Name + ": the document is not an object").str();
    return std::nullopt;
  }
  if (Root->getInteger("schema_version") != SchemaVersion) {
    Error = (Name + ": unsupported schema_version").str();
    return std::nullopt;
  }
  return std::move(*Root);
}

Database load() {
  Database DB;
  auto Common = parseDocument("common", bytes(CommonData), DB.Error);
  if (!Common)
    return DB;
  DB.Common = std::move(*Common);
  for (const FamilyInfo &Info : familyTable()) {
    auto Family = parseDocument(Info.Key, Info.Source, DB.Error);
    if (!Family)
      return DB;
    DB.Families.push_back(std::move(*Family));
  }
  return DB;
}

const Database &database() {
  static const Database DB = load();
  return DB;
}

const Object *entriesOf(const Database &DB, Family F) {
  const FamilyInfo *Table = familyTable().data();
  const size_t Index = static_cast<size_t>(&infoOf(F) - Table);
  return DB.Families[Index].getObject("entries");
}

//===----------------------------------------------------------------------===//
// Text
//===----------------------------------------------------------------------===//

std::string lower(llvm::StringRef Text) {
  std::string Result = Text.lower();
  return Result;
}

/// \p Texts is `{language: text}`: the text in \p Language, else the English
/// one, recording in \p Fallback that English stood in.
std::string localized(const Value *Texts, llvm::StringRef Language,
                      bool &Fallback) {
  const Object *Map = Texts ? Texts->getAsObject() : nullptr;
  if (!Map)
    return {};
  if (auto Text = Map->getString(Language))
    return Text->str();
  if (auto Text = Map->getString("en")) {
    if (Language != "en")
      Fallback = true;
    return Text->str();
  }
  return {};
}

/// \p Text with each `{name}` it holds replaced by the value given for it.
std::string
substitute(llvm::StringRef Text,
           llvm::ArrayRef<std::pair<llvm::StringRef, std::string>> Values) {
  std::string Result;
  size_t I = 0;
  while (I < Text.size()) {
    if (Text[I] == '{') {
      const size_t Close = Text.find('}', I);
      if (Close != llvm::StringRef::npos) {
        const llvm::StringRef Name = Text.slice(I + 1, Close);
        const auto *Found = llvm::find_if(
            Values, [&](const auto &Value) { return Value.first == Name; });
        if (Found != Values.end()) {
          Result += Found->second;
          I = Close + 1;
          continue;
        }
      }
    }
    Result += Text[I++];
  }
  return Result;
}

Object labelsFor(const Database &DB, llvm::StringRef Language) {
  Object Result;
  bool Fallback = false;
  if (const Object *Labels = DB.Common.getObject("labels"))
    for (const auto &Label : *Labels)
      Result[llvm::StringRef(Label.first)] =
          localized(&Label.second, Language, Fallback);
  return Result;
}

std::string labelText(const Database &DB, llvm::StringRef Id,
                      llvm::StringRef Language) {
  bool Fallback = false;
  if (const Object *Labels = DB.Common.getObject("labels"))
    return localized(Labels->get(Id), Language, Fallback);
  return {};
}

std::string groupName(const Database &DB, llvm::StringRef Group,
                      llvm::StringRef Language) {
  bool Fallback = false;
  if (const Object *Groups = DB.Common.getObject("groups"))
    return localized(Groups->get(Group), Language, Fallback);
  return {};
}

//===----------------------------------------------------------------------===//
// How a family spells its mnemonics
//===----------------------------------------------------------------------===//

using Notes = llvm::SmallVector<std::string, 4>;

/// One reading of a mnemonic: the entry it would be, the spelling notes that
/// reading adds, and the number a numbered entry (`push20`) stands for.
struct Candidate {
  std::string Key;
  Notes Spelling;
  std::string Variant;
};
using Candidates = std::vector<Candidate>;

void add(Candidates &Out, llvm::StringRef Key, Notes Spelling = {},
         llvm::StringRef Variant = {}) {
  Out.push_back({Key.str(), std::move(Spelling), Variant.str()});
}

Notes with(Notes Spelling, llvm::StringRef Note) {
  Spelling.push_back(Note.str());
  return Spelling;
}

/// The A32/T32 and AArch64 condition codes; `hs` and `lo` are `cs` and `cc`.
constexpr llvm::StringLiteral Conditions[] = {
    "eq", "ne", "cs", "hs", "cc", "lo", "mi", "pl", "vs",
    "vc", "hi", "ls", "ge", "lt", "gt", "le", "al"};

bool isCondition(llvm::StringRef Text) {
  return llvm::is_contained(Conditions, Text);
}

/// The spelling note of a condition code: `hs` is read as `cs`, `lo` as `cc`.
std::string conditionNote(llvm::StringRef Condition) {
  if (Condition == "hs")
    return "cond.cs";
  if (Condition == "lo")
    return "cond.cc";
  return ("cond." + Condition).str();
}

bool allDigits(llvm::StringRef Text) {
  return !Text.empty() && llvm::all_of(Text, llvm::isDigit);
}

Candidates x86Candidates(llvm::StringRef Base) {
  Candidates Out;
  add(Out, Base);
  // vpaddd is the AVX form of paddd.
  if (Base.size() > 3 && Base.starts_with('v'))
    add(Out, Base.drop_front(), {"x86.vex"});
  return Out;
}

/// The Armv8.1 atomics that take a memory ordering and an access size as
/// letters after the operation: ldaddalb is ldadd, acquire-release, one byte.
constexpr llvm::StringLiteral AtomicOperations[] = {
    "ldadd",  "ldclr",  "ldeor", "ldset", "ldsmax", "ldsmin", "ldumax",
    "ldumin", "stadd",  "stclr", "steor", "stset",  "stsmax", "stsmin",
    "stumax", "stumin", "swp",   "casp",  "cas"};

/// The atomics that take the ordering letters only, with no access size: the
/// 128-bit forms of Armv9.4 (ldclrpal) and the Translation Hardening forms
/// (rcwscaspal), whose `s` selects the software checks and `p` a register
/// pair.
constexpr llvm::StringLiteral OrderedOperations[] = {
    "ldclrp",   "ldsetp",   "swpp",    "rcwcas",   "rcwcasp",
    "rcwclr",   "rcwclrp",  "rcwscas", "rcwscasp", "rcwsclr",
    "rcwsclrp", "rcwset",   "rcwsetp", "rcwsset",  "rcwssetp",
    "rcwsswp",  "rcwsswpp", "rcwswp",  "rcwswpp"};

/// Reads the memory ordering that follows an atomic's operation: `a` (acquire),
/// `l` (release) or `al` (both). Returns the spelling note, if there is one.
Notes consumeOrdering(llvm::StringRef &Rest) {
  Notes Written;
  if (Rest.consume_front("al"))
    Written.push_back("arm64.acqrel");
  else if (Rest.consume_front("a"))
    Written.push_back("arm64.acquire");
  else if (Rest.consume_front("l"))
    Written.push_back("arm64.release");
  return Written;
}

/// FEAT_MOPS: the memory copy and memory set instructions come in three
/// stages. The stage letter (`p`, `m` or `e`) follows the operation and the
/// option letters follow the stage: cpyfprtwn is cpyfp (forward-only copy,
/// prologue) with unprivileged reads and non-temporal writes, setgmtn is setgm
/// with unprivileged, non-temporal writes. The bare spellings are entries
/// (or aliases) of their own.
void mopsCandidates(llvm::StringRef Base, Candidates &Out) {
  static constexpr llvm::StringLiteral Operations[] = {"cpyf", "cpy", "setg",
                                                       "set"};
  for (const llvm::StringLiteral Operation : Operations) {
    llvm::StringRef Rest = Base;
    if (!Rest.consume_front(Operation) || Rest.empty() ||
        llvm::StringRef("pme").find(Rest.front()) == llvm::StringRef::npos)
      continue;
    const std::string Key = (Operation + Rest.take_front(1)).str();
    Rest = Rest.drop_front();
    Notes Written;
    if (Operation.starts_with("cpy")) {
      // rt, wt or t make the reads, the writes or both unprivileged; rn, wn or
      // n make them non-temporal.
      if (Rest.consume_front("rt"))
        Written.push_back("arm64.mops.rt");
      else if (Rest.consume_front("wt"))
        Written.push_back("arm64.mops.wt");
      else if (Rest.consume_front("t"))
        Written.push_back("arm64.mops.t");
      if (Rest.consume_front("rn"))
        Written.push_back("arm64.mops.rn");
      else if (Rest.consume_front("wn"))
        Written.push_back("arm64.mops.wn");
      else if (Rest.consume_front("n"))
        Written.push_back("arm64.mops.n");
    } else {
      // A set has writes only: t makes them unprivileged, n non-temporal.
      if (Rest.consume_front("t"))
        Written.push_back("arm64.mops.set.t");
      if (Rest.consume_front("n"))
        Written.push_back("arm64.mops.set.n");
    }
    if (Rest.empty() && !Written.empty())
      add(Out, Key, Written);
    return;
  }
}

Candidates arm64Candidates(llvm::StringRef Base) {
  Candidates Out;
  add(Out, Base);
  const auto [Head, Condition] = Base.split('.');
  // b.nv and bc.nv print the condition code 0b1111, which behaves like al.
  if ((Head == "b" || Head == "bc") &&
      (isCondition(Condition) || Condition == "nv"))
    add(Out, (Head + ".cond").str(), {conditionNote(Condition)});
  for (const llvm::StringLiteral Operation : AtomicOperations) {
    llvm::StringRef Rest = Base;
    if (!Rest.consume_front(Operation) || Rest.empty())
      continue;
    Notes Written = consumeOrdering(Rest);
    if (Rest == "b")
      Written.push_back("arm64.byte");
    else if (Rest == "h")
      Written.push_back("arm64.half");
    else if (!Rest.empty())
      continue;
    add(Out, Operation, Written);
    break;
  }
  for (const llvm::StringLiteral Operation : OrderedOperations) {
    llvm::StringRef Rest = Base;
    if (!Rest.consume_front(Operation) || Rest.empty())
      continue;
    Notes Written = consumeOrdering(Rest);
    if (!Rest.empty() || Written.empty())
      continue;
    add(Out, Operation, Written);
    break;
  }
  mopsCandidates(Base, Out);
  return Out;
}

/// The A32/T32 instructions that cannot be conditional. A name that ends like
/// one of their condition-suffixed spellings is read another way: `sbcs` is
/// `sbc` with the S suffix, never `sb` with the `cs` condition.
constexpr llvm::StringLiteral NeverConditional[] = {"sb",  "ssbb", "pssbb",
                                                    "dmb", "dsb",  "isb"};

Candidates armCandidates(llvm::StringRef Base) {
  Candidates Out;
  add(Out, Base);
  // ".w" and ".n" pick the Thumb-2 and 16-bit Thumb encodings; the vector
  // data types after the dot (".f32", ".i8") change no entry.
  const auto [Stem, Qualifier] = Base.split('.');
  Notes Written;
  if (Qualifier == "w")
    Written.push_back("arm.wide");
  else if (Qualifier == "n")
    Written.push_back("arm.narrow");
  if (!Qualifier.empty())
    add(Out, Stem, Written);
  // addseq is add, S, eq: unified syntax writes the S before the condition.
  for (const llvm::StringLiteral Condition : Conditions) {
    if (Stem.size() <= Condition.size() || !Stem.ends_with(Condition))
      continue;
    const llvm::StringRef Rest = Stem.drop_back(Condition.size());
    if (llvm::is_contained(NeverConditional, Rest))
      continue;
    const Notes Conditional = with(Written, conditionNote(Condition));
    add(Out, Rest, Conditional);
    if (Rest.size() > 1 && Rest.ends_with('s'))
      add(Out, Rest.drop_back(), with(Conditional, "arm.s"));
  }
  if (Stem.size() > 1 && Stem.ends_with('s'))
    add(Out, Stem.drop_back(), with(Written, "arm.s"));
  return Out;
}

Candidates mipsCandidates(llvm::StringRef Base) {
  Candidates Out;
  add(Out, Base);
  // add.s, add.d, add.ps: one entry per operation, the format after the dot.
  const auto [Stem, Format] = Base.rsplit('.');
  if (!Stem.empty() && (Format == "s" || Format == "d" || Format == "ps" ||
                        Format == "w" || Format == "l")) {
    const std::string Note = ("mips.fmt." + Format).str();
    add(Out, (Stem + ".fmt").str(), {Note});
    if (Stem.starts_with("c."))
      add(Out, "c.cond.fmt", {Note});
  }
  return Out;
}

Candidates riscvCandidates(llvm::StringRef Base) {
  Candidates Out;
  add(Out, Base);
  llvm::StringRef Stem = Base;
  Notes Written;
  // c.addi is the 16-bit encoding of addi.
  if (Stem.consume_front("c.")) {
    Written.push_back("riscv.compressed");
    add(Out, Stem, Written);
  }
  // amoadd.w.aqrl: the ordering bits follow the width.
  struct Ordering {
    llvm::StringLiteral Suffix;
    llvm::StringLiteral Note;
  };
  static constexpr Ordering Orderings[] = {
      {".aqrl", "riscv.aqrl"}, {".aq", "riscv.aq"}, {".rl", "riscv.rl"}};
  for (const Ordering &Order : Orderings) {
    if (Stem.ends_with(Order.Suffix)) {
      Stem = Stem.drop_back(Order.Suffix.size());
      Written.push_back(Order.Note.str());
      add(Out, Stem, Written);
      break;
    }
  }
  // fadd.s, fadd.d: one entry per operation, the precision after the dot.
  if (Stem.size() > 2 && Stem[Stem.size() - 2] == '.') {
    const char Format = Stem.back();
    if (Format == 's' || Format == 'd' || Format == 'h' || Format == 'q') {
      const std::string Note = std::string("riscv.fmt.") + Format;
      add(Out, (Stem.drop_back(2) + ".fmt").str(), with(Written, Note));
    }
  }
  // mop.r.5, mop.rr.3, cmop.7 and c.mop.7: the may-be-operations of Zimop and
  // Zcmop come in numbered sets, so each set is one entry and the number after
  // the last dot is its variant.
  struct NumberedSet {
    llvm::StringLiteral Spelling;
    llvm::StringLiteral Key;
  };
  static constexpr NumberedSet Sets[] = {{"mop.r", "mop.r"},
                                         {"mop.rr", "mop.rr"},
                                         {"cmop", "cmop"},
                                         {"c.mop", "cmop"}};
  for (const NumberedSet &Set : Sets) {
    llvm::StringRef Number = Base;
    if (Number.consume_front(Set.Spelling) && Number.consume_front(".") &&
        allDigits(Number))
      add(Out, Set.Key, {}, Number);
  }
  return Out;
}

Candidates ppcCandidates(llvm::StringRef Base) {
  Candidates Out;
  add(Out, Base);
  llvm::StringRef Stem = Base;
  Notes Written;
  // bne+ and bne- hint which way the branch usually goes.
  if (Stem.consume_back("+"))
    Written.push_back("ppc.hint.taken");
  else if (Stem.consume_back("-"))
    Written.push_back("ppc.hint.nottaken");
  // add. also records the result in CR0.
  if (Stem.consume_back("."))
    Written.push_back("ppc.record");
  if (!Written.empty())
    add(Out, Stem, Written);
  // addo also records signed overflow in XER.
  if (Stem.size() > 2 && Stem.ends_with('o'))
    add(Out, Stem.drop_back(), with(Written, "ppc.overflow"));
  // beql, bctrl and bdnzl are the branch with the link bit set, beqa and bla
  // the branch with the absolute bit set.
  if (Stem.size() > 1 && Stem.starts_with('b')) {
    llvm::StringRef Branch = Stem;
    Notes Spelling = Written;
    if (Branch.consume_back("a")) {
      Spelling.push_back("ppc.absolute");
      add(Out, Branch, Spelling);
    }
    if (Branch.size() > 1 && Branch.consume_back("l")) {
      Spelling.push_back("ppc.link");
      add(Out, Branch, Spelling);
    }
  }
  return Out;
}

Candidates evmCandidates(llvm::StringRef Base) {
  Candidates Out;
  add(Out, Base);
  // push20, dup3, swap16, log2: one entry for the family, the number after.
  for (const llvm::StringRef Stem : {"push", "dup", "swap", "log"}) {
    llvm::StringRef Number = Base;
    if (Number.consume_front(Stem) && allDigits(Number))
      add(Out, Stem, {}, Number);
  }
  return Out;
}

Candidates avrCandidates(llvm::StringRef Base) {
  Candidates Out;
  add(Out, Base);
  return Out;
}

Candidates m68kCandidates(llvm::StringRef Base) {
  Candidates Out;
  add(Out, Base);
  // move.b, add.w, and.l: the listing prints the operand size after the name.
  struct Size {
    llvm::StringLiteral Suffix;
    llvm::StringLiteral Note;
  };
  static constexpr Size Sizes[] = {
      {".b", "m68k.size.b"}, {".w", "m68k.size.w"}, {".l", "m68k.size.l"}};
  for (const Size &Item : Sizes) {
    if (Base.ends_with(Item.Suffix) && Base.size() > Item.Suffix.size()) {
      add(Out, Base.drop_back(Item.Suffix.size()), {Item.Note.str()});
      break;
    }
  }
  return Out;
}

Candidates sparcCandidates(llvm::StringRef Base) {
  Candidates Out;
  add(Out, Base);
  // ba,a,pn, ba,pn and ba,a: the listing prints annul and prediction after
  // commas.
  llvm::StringRef Stem = Base;
  Notes Written;
  if (Stem.consume_back(",a,pn")) {
    Written.push_back("sparc.annul");
    Written.push_back("sparc.predict");
  } else if (Stem.consume_back(",pn")) {
    Written.push_back("sparc.predict");
  } else if (Stem.consume_back(",a")) {
    Written.push_back("sparc.annul");
  }
  if (!Written.empty())
    add(Out, Stem, Written);
  return Out;
}

Candidates xtensaCandidates(llvm::StringRef Base) {
  Candidates Out;
  add(Out, Base);
  return Out;
}

Candidates spuCandidates(llvm::StringRef Base) {
  Candidates Out;
  add(Out, Base);
  // bie, bid, hbrp and syncc: the listing prints interrupt, prefetch and
  // channel-sync suffixes after the name.
  if (Base == "hbrp") {
    add(Out, "hbr", {"spu.prefetch"});
    return Out;
  }
  if (Base == "syncc") {
    add(Out, "sync", {"spu.channel.sync"});
    return Out;
  }
  static constexpr llvm::StringLiteral Interrupt[] = {
      "bi", "biz", "binz", "bihz", "bihnz", "bisl", "bisled", "iret"};
  if (Base.ends_with("e") || Base.ends_with("d")) {
    llvm::StringRef Stem = Base.drop_back();
    for (llvm::StringLiteral Name : Interrupt) {
      if (Stem == Name) {
        add(Out, Stem, {Base.ends_with("e") ? "spu.interrupt.enable"
                                            : "spu.interrupt.disable"});
        break;
      }
    }
  }
  return Out;
}

Candidates candidatesFor(Family F, llvm::StringRef Base) {
  switch (F) {
  case Family::X86:
    return x86Candidates(Base);
  case Family::ARM64:
    return arm64Candidates(Base);
  case Family::ARM:
    return armCandidates(Base);
  case Family::MIPS:
    return mipsCandidates(Base);
  case Family::RISCV:
    return riscvCandidates(Base);
  case Family::PPC:
    return ppcCandidates(Base);
  case Family::EVM:
    return evmCandidates(Base);
  case Family::SBF:
  case Family::JVM:
  case Family::DEX:
  case Family::Python:
  case Family::Lua:
  case Family::LuaJIT:
  case Family::Luau:
  case Family::LuaStack:
  case Family::Wasm:
  case Family::CIL: {
    Candidates Out;
    add(Out, Base);
    return Out;
  }
  case Family::AVR:
    return avrCandidates(Base);
  case Family::M68K:
    return m68kCandidates(Base);
  case Family::SPARC:
    return sparcCandidates(Base);
  case Family::Xtensa:
    return xtensaCandidates(Base);
  case Family::SPU:
    return spuCandidates(Base);
  }
  llvm_unreachable("every instruction-set family spells its mnemonics");
}

//===----------------------------------------------------------------------===//
// Entries
//===----------------------------------------------------------------------===//

/// A candidate that names an entry, with the entry an alias leads to.
struct Resolved {
  const Candidate *Reading = nullptr;
  const Object *Entry = nullptr;
  std::string AliasOf; // The entry's own key when the reading is an alias.
  std::string Error;
};

constexpr int MaxAliasHops = 4;

Resolved resolve(const Object &Entries, const Candidates &Readings) {
  Resolved Result;
  for (const Candidate &Reading : Readings) {
    const Object *Entry = Entries.getObject(Reading.Key);
    if (!Entry)
      continue;
    std::string Key = Reading.Key;
    int Hops = 0;
    while (auto Target = Entry->getString("alias")) {
      if (++Hops > MaxAliasHops) {
        Result.Error = "alias chain of '" + Reading.Key + "' is too long";
        return Result;
      }
      Key = Target->str();
      Entry = Entries.getObject(Key);
      if (!Entry) {
        Result.Error = "alias '" + Reading.Key + "' names a missing entry";
        return Result;
      }
    }
    Result.Reading = &Reading;
    Result.Entry = Entry;
    if (Key != Reading.Key)
      Result.AliasOf = Key;
    return Result;
  }
  return Result;
}

Object failure(Object Reply, llvm::StringRef Reason, std::string Message) {
  Reply["found"] = false;
  Reply["reason"] = Reason.str();
  Reply["message"] = std::move(Message);
  return Reply;
}

/// The note \p Id in \p Language; empty when the shared document has none.
std::string noteText(const Database &DB, llvm::StringRef Id,
                     llvm::StringRef Language, bool &Fallback) {
  const Object *Modifiers = DB.Common.getObject("modifiers");
  return localized(Modifiers ? Modifiers->get(Id) : nullptr, Language,
                   Fallback);
}

/// The note to write for the spelling note \p Id on an entry of \p Group. The
/// dot of a PowerPC mnemonic records its result somewhere else for each kind of
/// instruction: CR0 for the integer ones, CR1 for floating point and CR6 for
/// the vector compares. The entry's group tells which one this reader asked
/// about, so the normalizer need not know.
llvm::StringRef noteFor(llvm::StringRef Id, llvm::StringRef Group) {
  if (Id == "ppc.record") {
    if (Group == "float")
      return "ppc.record.fp";
    if (Group == "simd")
      return "ppc.record.vector";
  }
  return Id;
}

Value listOf(const Object &Entry, llvm::StringRef Field) {
  Array Result;
  if (const Array *Items = Entry.getArray(Field))
    for (const Value &Item : *Items)
      Result.push_back(Item);
  return Result;
}

Object examplesEntry(const Object &Example, llvm::StringRef Language,
                     const std::string &Variant, bool &Fallback) {
  Object Result;
  if (auto Assembly = Example.getString("asm"))
    Result["asm"] = jsonSafeText(substitute(*Assembly, {{"n", Variant}}));
  // The machine state before and after, as ordered [name, value] pairs: the
  // author puts the result first, which an object's keys could not keep.
  for (const llvm::StringRef State : {"before", "after"})
    if (const Array *Values = Example.getArray(State))
      Result[State] = Array(*Values);
  const std::string Note = localized(Example.get("note"), Language, Fallback);
  if (!Note.empty())
    Result["note"] = Note;
  return Result;
}

/// The reply for a resolved reading: the entry in \p Language.
Object entryReply(const Database &DB, const Resolved &Found,
                  llvm::StringRef Language, std::string &Error) {
  const Object &Entry = *Found.Entry;
  const std::string &Variant = Found.Reading->Variant;
  const std::pair<llvm::StringRef, std::string> Number[] = {{"n", Variant}};
  bool Fallback = false;

  Object Result;
  Result["mnemonic"] = Found.Reading->Key;
  if (!Found.AliasOf.empty())
    Result["alias_of"] = Found.AliasOf;
  if (!Variant.empty())
    Result["variant"] = Variant;
  if (auto Group = Entry.getString("group")) {
    Result["group"] = Group->str();
    Result["group_name"] = groupName(DB, *Group, Language);
  }
  Result["summary"] =
      substitute(localized(Entry.get("summary"), Language, Fallback), Number);
  if (auto Operation = Entry.getString("operation"))
    Result["operation"] = substitute(*Operation, Number);
  if (const Array *Forms = Entry.getArray("forms")) {
    Array Items;
    for (const Value &Form : *Forms)
      if (auto Text = Form.getAsString())
        Items.push_back(substitute(*Text, Number));
    Result["forms"] = std::move(Items);
  }
  if (const Object *Flags = Entry.getObject("flags"))
    Result["flags"] = Object(*Flags);
  if (const Array *Tips = Entry.getArray("tips")) {
    Array Items;
    for (const Value &Tip : *Tips)
      Items.push_back(substitute(localized(&Tip, Language, Fallback), Number));
    Result["tips"] = std::move(Items);
  }
  if (const Array *Examples = Entry.getArray("examples")) {
    Array Items;
    for (const Value &Example : *Examples)
      if (const Object *Fields = Example.getAsObject())
        Items.push_back(examplesEntry(*Fields, Language, Variant, Fallback));
    Result["examples"] = std::move(Items);
  }
  Result["see"] = listOf(Entry, "see");

  Array Spelling;
  const llvm::StringRef Group = Entry.getString("group").value_or("");
  for (const std::string &Written : Found.Reading->Spelling) {
    const llvm::StringRef Id = noteFor(Written, Group);
    const std::string Text = noteText(DB, Id, Language, Fallback);
    if (Text.empty()) {
      Error = "spelling note '" + Id.str() +
              "' is missing from the shared document";
      return Result;
    }
    Spelling.push_back(Text);
  }
  Result["notes"] = std::move(Spelling);
  Result["fallback"] = Fallback;
  return Result;
}

/// The reply for a prefix word written before the mnemonic, or null when the
/// word is not a prefix the family documents.
std::optional<Object> prefixReply(const Object &Entries, llvm::StringRef Word,
                                  llvm::StringRef Language) {
  const Object *Entry = Entries.getObject(Word);
  if (!Entry || Entry->getString("kind") != llvm::StringRef("prefix"))
    return std::nullopt;
  bool Fallback = false;
  Object Result;
  Result["mnemonic"] = Word.str();
  Result["summary"] = localized(Entry->get("summary"), Language, Fallback);
  Result["fallback"] = Fallback;
  return Result;
}

Object baseReply(llvm::StringRef Architecture, llvm::StringRef Language) {
  Object Reply;
  Reply["schema_version"] = SchemaVersion;
  Reply["architecture"] = jsonSafeText(Architecture);
  Reply["language"] = Language.str();
  return Reply;
}

} // namespace

std::optional<Family> familyOf(llvm::StringRef Architecture) {
  const std::string Name = lower(Architecture.trim());
  const llvm::StringRef S = Name;
  if (S == "x86" || S == "x86_64" || S == "x86-64" || S == "x64" ||
      S == "amd64" || S == "i386" || S == "i686" || S == "ia32")
    return Family::X86;
  if (S == "aarch64" || S == "arm64")
    return Family::ARM64;
  if (S == "arm" || S == "arm32" || S == "thumb")
    return Family::ARM;
  if (S.starts_with("mips"))
    return Family::MIPS;
  if (S.starts_with("riscv") || S.starts_with("rv32") || S.starts_with("rv64"))
    return Family::RISCV;
  if (S.starts_with("powerpc") || S.starts_with("ppc"))
    return Family::PPC;
  if (S == "evm")
    return Family::EVM;
  if (S == "sbf")
    return Family::SBF;
  if (S == "jvm" || S == "java" || S == "class")
    return Family::JVM;
  if (S == "dex" || S == "dalvik" || S == "smali")
    return Family::DEX;
  if (S == "python" || S == "cpython" || S == "pyc")
    return Family::Python;
  if (S == "luajit" || S.starts_with("luajit"))
    return Family::LuaJIT;
  if (S == "luau" || S.starts_with("luau"))
    return Family::Luau;
  if (S == "luastack" || S == "lua-stack" || S == "lua40" || S == "lua4")
    return Family::LuaStack;
  if (S == "lua" || S.starts_with("lua5") || S.starts_with("lua-5"))
    return Family::Lua;
  if (S == "wasm" || S == "wasm32" || S == "wasm64" || S == "webassembly")
    return Family::Wasm;
  if (S == "cil" || S == "msil" || S == "il" || S == "dotnet")
    return Family::CIL;
  if (S == "avr")
    return Family::AVR;
  if (S == "m68k" || S == "m68000")
    return Family::M68K;
  if (S == "sparc" || S == "sparcv9" || S == "sparc64")
    return Family::SPARC;
  if (S == "xtensa" || S == "xtensa-call0" || S.starts_with("xtensa"))
    return Family::Xtensa;
  if (S == "spu")
    return Family::SPU;
  return std::nullopt;
}

llvm::ArrayRef<llvm::StringLiteral> languages() {
  static constexpr llvm::StringLiteral Table[] = {
#define NEVERD_HELP_LANGUAGE(Code) Code,
#include "InstructionHelpLanguages.def"
  };
  return Table;
}

std::string canonicalLanguage(llvm::StringRef Language) {
  std::string Text = lower(Language.trim());
  std::replace(Text.begin(), Text.end(), '_', '-');
  // ja_JP.UTF-8 and de_DE@euro name the language by what comes before.
  if (const size_t Suffix = Text.find_first_of(".@");
      Suffix != std::string::npos)
    Text.resize(Suffix);
  if (Text.empty() || Text == "c" || Text == "posix")
    return "en";
  for (const llvm::StringLiteral Code : languages())
    if (lower(Code) == Text)
      return Code.str();
  const llvm::StringRef Name = Text;
  if (Name.starts_with("zh")) {
    // Traditional where the region or script says so; Simplified otherwise.
    llvm::SmallVector<llvm::StringRef, 4> Parts;
    Name.split(Parts, '-');
    for (const llvm::StringRef Part : Parts)
      if (Part == "tw" || Part == "hk" || Part == "mo" || Part == "hant")
        return "zh-TW";
    return "zh-CN";
  }
  const llvm::StringRef Primary = Name.split('-').first;
  for (const llvm::StringLiteral Code : languages())
    if (lower(Code) == Primary)
      return Code.str();
  return "en";
}

Object lookup(llvm::StringRef Architecture, llvm::StringRef Mnemonic,
              llvm::StringRef Language) {
  const std::string Lang = canonicalLanguage(Language);
  Object Reply = baseReply(Architecture, Lang);
  Reply["requested"] = jsonSafeText(Mnemonic);

  const Database &DB = database();
  if (!DB.Error.empty())
    return failure(std::move(Reply), "data_error",
                   "the instruction reference does not load: " + DB.Error);
  Reply["labels"] = labelsFor(DB, Lang);

  const std::optional<Family> F = familyOf(Architecture);
  if (!F)
    return failure(std::move(Reply), "unsupported_architecture",
                   substitute(labelText(DB, "unsupported_architecture", Lang),
                              {{"architecture", jsonSafeText(Architecture)}}));
  const FamilyInfo &Info = infoOf(*F);
  Reply["family"] = Info.Key.str();
  Reply["family_name"] = Info.Name.str();
  const Object *Entries = entriesOf(DB, *F);
  if (!Entries)
    return failure(std::move(Reply), "data_error",
                   "the " + Info.Key.str() + " reference has no entries");

  // The listing's mnemonic text: prefix words, then the mnemonic proper.
  std::string Text = lower(Mnemonic);
  std::replace(Text.begin(), Text.end(), '\t', ' ');
  llvm::SmallVector<llvm::StringRef, 4> Words;
  llvm::StringRef(Text).split(Words, ' ', -1, /*KeepEmpty=*/false);
  const auto notFound = [&](llvm::StringRef Reason) {
    return failure(std::move(Reply), Reason,
                   substitute(labelText(DB, "not_found", Lang),
                              {{"mnemonic", jsonSafeText(Mnemonic.trim())},
                               {"family", Info.Name.str()}}));
  };
  if (Words.empty())
    return notFound("no_entry");

  const Candidates Readings = candidatesFor(*F, Words.back());
  const Resolved Found = resolve(*Entries, Readings);
  if (!Found.Error.empty())
    return failure(std::move(Reply), "data_error", Found.Error);
  if (!Found.Entry)
    return notFound("no_entry");

  std::string Error;
  Object Entry = entryReply(DB, Found, Lang, Error);
  if (!Error.empty())
    return failure(std::move(Reply), "data_error", std::move(Error));

  Array Prefixes;
  for (const llvm::StringRef Word : llvm::ArrayRef(Words).drop_back())
    if (auto Prefix = prefixReply(*Entries, Word, Lang))
      Prefixes.push_back(std::move(*Prefix));
  Reply["found"] = true;
  Reply["prefixes"] = std::move(Prefixes);
  Reply["entry"] = std::move(Entry);
  return Reply;
}

Object list(llvm::StringRef Architecture, llvm::StringRef Language) {
  const std::string Lang = canonicalLanguage(Language);
  Object Reply = baseReply(Architecture, Lang);

  const Database &DB = database();
  if (!DB.Error.empty())
    return failure(std::move(Reply), "data_error",
                   "the instruction reference does not load: " + DB.Error);
  Reply["labels"] = labelsFor(DB, Lang);

  const std::optional<Family> F = familyOf(Architecture);
  if (!F)
    return failure(std::move(Reply), "unsupported_architecture",
                   substitute(labelText(DB, "unsupported_architecture", Lang),
                              {{"architecture", jsonSafeText(Architecture)}}));
  const FamilyInfo &Info = infoOf(*F);
  Reply["family"] = Info.Key.str();
  Reply["family_name"] = Info.Name.str();
  const Object *Entries = entriesOf(DB, *F);
  if (!Entries)
    return failure(std::move(Reply), "data_error",
                   "the " + Info.Key.str() + " reference has no entries");

  std::vector<llvm::StringRef> Keys;
  for (const auto &Entry : *Entries)
    Keys.push_back(llvm::StringRef(Entry.first));
  llvm::sort(Keys);

  Array Items;
  for (const llvm::StringRef Key : Keys) {
    const Object *Entry = Entries->getObject(Key);
    if (!Entry)
      continue;
    Object Item;
    Item["mnemonic"] = Key.str();
    if (auto Target = Entry->getString("alias")) {
      Item["alias_of"] = Target->str();
    } else {
      bool Fallback = false;
      if (auto Group = Entry->getString("group")) {
        Item["group"] = Group->str();
        Item["group_name"] = groupName(DB, *Group, Lang);
      }
      if (Entry->getString("kind") == llvm::StringRef("prefix"))
        Item["prefix"] = true;
      Item["summary"] = substitute(
          localized(Entry->get("summary"), Lang, Fallback), {{"n", "n"}});
    }
    Items.push_back(std::move(Item));
  }
  Reply["found"] = true;
  Reply["count"] = static_cast<int64_t>(Items.size());
  Reply["entries"] = std::move(Items);
  return Reply;
}

} // namespace neverd::sdk::instruction_help
