//===- InlineAssemblyView.cpp - Native x86 text for F5 -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Produce both readings from the same bytes, not by reversing operands in
/// a C template. Do not substitute compiler scaffolding for a machine op.
//===----------------------------------------------------------------------===//

#include "InlineAssemblyView.h"

#include "../../../backend/c/CIdentifier.h"
#include "../InstructionFlow.h"
#include "../SessionImpl.h"

#include "neverd/backend/c/render/HighC/HighCIntrinsicRender.h"
#include "neverd/backend/llvm/X86/X86ScalarSystemNative.h"

#include "llvm/ADT/STLExtras.h"

namespace neverd::sdk::x86 {
namespace {

std::string instruction(const cs_insn &I) {
  std::string Text = I.mnemonic;
  if (*I.op_str)
    Text += std::string(" ") + I.op_str;
  return Text;
}

/// Only a single instruction statement or the renderer's segment access
/// expression. Keep the assignment, comments and all surrounding C. In
/// particular a helper can emit several asm statements for one source VA.
llvm::StringRef assemblyFragment(llvm::StringRef Line,
                                 llvm::StringRef IntelMnemonic,
                                 llvm::StringRef ATTMnemonic) {
  if (!Line.consume_back(";") || Line.count("__asm") != 1)
    return {};
  if (!Line.starts_with("__asm")) {
    auto [Name, RHS] = Line.split(" = ");
    if (Name.empty() || !llvm::all_of(Name, isCProjectionIdentifierByte) ||
        !RHS.contains("__asm") ||
        !(RHS.starts_with("NEVERD_X86_SEGMENT_MOVE(") ||
          RHS.starts_with("__extension__ ({ uint")))
      return {};
    Line = RHS;
  }
  llvm::StringRef Body = Line.drop_front(Line.find("__asm"));
  if (Body.consume_front("__asm { ")) {
    if (!Body.consume_back(" }") || Body.contains(';'))
      return {};
  } else {
    if (!Body.consume_front("__asm__ volatile(\"") &&
        !Body.consume_front("__asm__(\""))
      return {};
    Body = Body.split('"').first;
    if (Body.contains('\\') || Body.contains(';'))
      return {};
  }
  const auto Mnemonic = Body.split(' ').first;
  if (Mnemonic != IntelMnemonic && Mnemonic != ATTMnemonic)
    return {};
  return Line;
}

/// The scalar call is an expression, not an asm statement. Keep its C value
/// and annotate only a complete call, never a substring of a larger operation.
const X86ScalarSystemNative *scalarCall(llvm::StringRef &Line) {
  if (!Line.ends_with(");") || Line.count(';') != 1)
    return nullptr;
  if (!Line.consume_front("(void)") && !Line.consume_front("return ")) {
    auto [Name, RHS] = Line.split(" = ");
    if (!Name.empty() && !RHS.empty() &&
        llvm::all_of(Name, isCProjectionIdentifierByte))
      Line = RHS;
  }
  auto [Name, Args] = Line.split('(');
  if (!Name.starts_with("__") || !Args.consume_back(");") || Args.empty() ||
      Args.contains("/*") || Args.contains("//") ||
      Args.find_first_of("\"'{}") != llvm::StringRef::npos)
    return nullptr;
  // A bit-preserving cast is part of the operand, not a second operation.
  // Check every reserved spelling, including those inside the cast itself.
  for (size_t At = Args.find("__"); At != llvm::StringRef::npos;
       At = Args.find("__", At + 1))
    if ((At && isCProjectionIdentifierByte(Args[At - 1])) ||
        !Args.drop_front(At).starts_with("__builtin_bit_cast("))
      return nullptr;
  // Exclude a longer expression ending in some other call, or a second
  // effect folded onto the same row. Casts can have nested parentheses.
  unsigned Depth = 0, Count = 1;
  for (char C : Args) {
    if (C == '(')
      ++Depth;
    if (C == ')') {
      if (!Depth)
        return nullptr;
      --Depth;
    }
    if (C == ',' && !Depth)
      ++Count;
  }
  for (const auto &Op : X86ScalarSystemNativeInventory)
    if (!Depth && Count == Op.arguments() && Name == Op.Microsoft)
      return &Op;
  return nullptr;
}

} // namespace

InlineAssemblyView::~InlineAssemblyView() {
  if (Other)
    cs_free(Other, 1);
  if (ATT)
    cs_close(&ATT);
}

const cs_insn *InlineAssemblyView::att(Arch Target, va_t Address,
                                       llvm::ArrayRef<uint8_t> Bytes,
                                       unsigned Id) {
  if (!ATT) {
    const auto Mode = Target == Arch::X64 ? CS_MODE_64 : CS_MODE_32;
    if (cs_open(CS_ARCH_X86, Mode, &ATT) != CS_ERR_OK)
      return {};
    if (cs_option(ATT, CS_OPT_SYNTAX, CS_OPT_SYNTAX_ATT) != CS_ERR_OK) {
      cs_close(&ATT);
      return {};
    }
  }
  if (!Other)
    Other = cs_malloc(ATT);
  const uint8_t *Data = Bytes.data();
  size_t Size = Bytes.size();
  if (!Other || !cs_disasm_iter(ATT, &Data, &Size, &Address, Other) ||
      Other->size != Bytes.size() || Other->id != Id)
    return nullptr;
  return Other;
}

std::optional<AssemblySpelling>
InlineAssemblyView::spell(Session &S, llvm::ArrayRef<va_t> Addresses,
                          llvm::StringRef Line, bool Partial) {
  Line = Line.trim();
  const bool Comment = Partial && Line.starts_with("/* ");
  if (!Comment && !Line.contains("__"))
    return {};
  const bool Asm = Line.contains("__asm");
  const auto *Scalar = Partial || Asm ? nullptr : scalarCall(Line);
  if (!Scalar && (Addresses.size() != 1 || (!Comment && !Asm)))
    return {};
  if (Partial && Line.starts_with("__asm { .byte ")) {
    // No trusted size: use the one byte already identified by the listing.
    const auto Source = Line.split(';').first;
    auto Byte = Source;
    if (!Byte.consume_front("__asm { ") || !Byte.consume_back(" }"))
      return {};
    return AssemblySpelling{Source.str(), Source.str(),
                            "__asm__ volatile(\"" + Byte.str() + "\")"};
  }
  std::optional<AssemblySpelling> Result;
  for (va_t Address : Addresses) {
    bool Decoded = false;
    decodeNativeRange(
        S.Img, S.Dec, Address, 0, 1,
        [&](const DecodedInsn &DI, const uint8_t *Bytes, int Size) {
          if (!DI.Raw ||
              !att(S.Img.Arch, Address, {Bytes, size_t(Size)}, DI.Raw->id))
            return false;
          Decoded = true;
          if (Scalar && llvm::StringRef(Other->mnemonic) != Scalar->Mnemonic)
            return false;
          const auto Intel = instruction(*DI.Raw);
          const auto GNU = instruction(*Other);
          if (Scalar) {
            // A consumer (e.g. TEST) may share the result's line. Never
            // choose arbitrarily between two reads of the same width.
            if (Result)
              Decoded = false;
            else
              Result = AssemblySpelling{Line.str(),
                                        Line.str() + " /* " + Intel + " */",
                                        Line.str() + " /* " + GNU + " */"};
            return false;
          }
          if (Comment) {
            const auto Hint = "/* " + vaHex(Address) + ": ";
            if (Line.starts_with(Hint + Intel + " */"))
              Result = AssemblySpelling{Hint + Intel, Hint + Intel, Hint + GNU};
            return false;
          }
          const auto Block = renderX86AsmStatement(Intel.c_str(), {});
          const auto Source = Partial ? Line.split(';').first
                                      : assemblyFragment(Line, DI.Raw->mnemonic,
                                                         Other->mnemonic);
          if (!Source.empty() && (!Partial || Source == Block))
            Result = AssemblySpelling{Source.str(), Block,
                                      "__asm__ volatile(\"" + GNU + "\")"};
          return false;
        });
    if (!Decoded)
      return {};
  }
  return Result;
}

} // namespace neverd::sdk::x86
