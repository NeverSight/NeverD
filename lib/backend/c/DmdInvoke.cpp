//===- DmdInvoke.cpp - Native DMD calls from C ----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Emit a small call frame whose unwind information the actual D runtime
/// reads. This keeps class matching, forced unwinding and exception ownership
/// in __dmd_personality_v0, without interpreting private Throwable fields.
///
//===----------------------------------------------------------------------===//

#include "DmdInvoke.h"

#include "neverd/backend/DmdCallSites.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/raw_ostream.h"

#include <cstddef>
#include <string>

namespace neverd {

std::string dmdInvokeName(va_t Entry) {
  return "neverd_dmd_invoke_" + llvm::utohexstr(Entry);
}

void writeDmdInvoke(llvm::raw_ostream &OS, const DmdCallSites &Plan) {
  if (Plan.Scopes.size() <= 1)
    return;
  const std::string Name = dmdInvokeName(Plan.Entry);
  const std::string L = ".L" + Name + "_";
  const unsigned Count = Plan.Scopes.front().Last;
  std::string Text;
  llvm::raw_string_ostream A(Text);

  // System V AMD64: thunk, context, scope, exception slot, selector slot.
  // The two output addresses have to survive the call and the unwind.
  A << ".pushsection .text,\"ax\",@progbits\n.p2align 4\n.local " << Name
    << "\n.type " << Name << ",@function\n"
    << Name << ":\n"
    << ".cfi_startproc\n.cfi_personality 0x9b," << L << "personality\n"
    << ".cfi_lsda 0x1b," << L << "lsda\n"
    << "pushq %r12\n.cfi_def_cfa_offset 16\n.cfi_offset %r12,-16\n"
       "pushq %r13\n.cfi_def_cfa_offset 24\n.cfi_offset %r13,-24\n"
       "subq $8,%rsp\n.cfi_def_cfa_offset 32\n"
       "movq %rcx,%r12\nmovq %r8,%r13\nmovq %rdi,%rax\nmovq %rsi,%rdi\n";
  for (unsigned I = 1; I <= Count; ++I)
    A << "cmpl $" << I << ",%edx\nje " << L << "call" << I << "\n";
  A << "ud2\n";
  for (unsigned I = 1; I <= Count; ++I)
    A << L << "call" << I << ":\ncallq *%rax\n"
      << L << "end" << I << ":\njmp " << L << "normal\n";
  // Return the actual landing independently of the selector. Multiple
  // scopes can name the same class or receive a cleanup selector of zero.
  for (unsigned I = 1; I <= Count; ++I)
    A << L << "landing" << I << ":\nmovl $" << I << ",%ecx\njmp " << L
      << "landed\n";
  A << L << "landed:\nmovq %rax,(%r12)\nmovq %rdx,(%r13)\nmovl %ecx,%eax\n"
    << "jmp " << L << "exit\n"
    << L << "normal:\nxorl %eax,%eax\n"
    << L
    << "exit:\naddq $8,%rsp\n.cfi_def_cfa_offset 24\n"
       "popq %r13\n.cfi_restore %r13\n.cfi_def_cfa_offset 16\n"
       "popq %r12\n.cfi_restore %r12\n.cfi_def_cfa_offset 8\n"
       "retq\n.cfi_endproc\n.size "
    << Name << ",.-" << Name << "\n.popsection\n";

  // The original no-action envelope makes a nonmatching exception pass
  // this frame. The interval of each scope includes all the nested calls.
  // Call-site values are ULEB128 offsets from the start of the procedure.
  A << ".pushsection .gcc_except_table,\"a\",@progbits\n.p2align 2\n"
    << L << "lsda:\n.byte 0xff,0x9b\n.uleb128 " << L << "types-" << L
    << "base\n"
    << L << "base:\n.byte 1\n.uleb128 " << L << "actions-" << L << "sites\n"
    << L << "sites:\n.uleb128 " << L << "call1-" << Name << "\n.uleb128 " << L
    << "end" << Count << "-" << L << "call1\n.byte 0,0\n";
  for (unsigned I = 1; I <= Count; ++I) {
    const auto &Scope = Plan.Scopes[I];
    A << ".uleb128 " << L << "call" << I << "-" << Name << "\n.uleb128 " << L
      << "end" << Scope.Last << "-" << L << "call" << I << "\n.uleb128 " << L
      << "landing" << I << "-" << Name << "\n";
    if (Scope.Filters.empty())
      A << ".byte 0\n";
    else
      A << ".uleb128 " << L << "act" << I << "-" << L << "actions+1\n";
  }
  // The next-action displacement is relative to the displacement itself.
  // Adjacent records need one byte even for a multi-byte selector.
  A << L << "actions:\n";
  for (unsigned I = 1; I <= Count; ++I) {
    const auto &Filters = Plan.Scopes[I].Filters;
    if (Filters.empty())
      continue;
    A << L << "act" << I << ":\n";
    for (size_t J = 0; J < Filters.size(); ++J)
      A << ".sleb128 " << Filters[J] << "\n.byte "
        << (J + 1 < Filters.size() ? 1 : 0) << "\n";
  }
  // The selector is the original one-based index counted backwards.
  // Indirect PC-relative references keep absolute relocations out of text.
  A << ".p2align 2\n";
  if (!Plan.Classes.empty())
    for (unsigned I = Plan.Classes.rbegin()->first; I; --I) {
      if (Plan.Classes.count(I))
        A << ".long " << L << "class" << I << "-.\n";
      else
        A << ".long 0\n";
    }
  A << L << "types:\n.popsection\n"
    << ".pushsection .data.rel.ro,\"aw\",@progbits\n.p2align 3\n"
    << L << "personality:\n.quad __dmd_personality_v0\n";
  for (const auto &[Index, Symbol] : Plan.Classes)
    A << L << "class" << Index << ":\n.quad " << Symbol << "\n";
  A << ".popsection\n";

  OS << "/* DMD unwind frame for 0x" << llvm::utohexstr(Plan.Entry)
     << ". Link with the original D runtime and ClassInfo definitions. */\n"
        "__asm__(\n";
  llvm::StringRef Rest(Text);
  while (!Rest.empty()) {
    const auto [Line, Tail] = Rest.split('\n');
    OS << "    \"";
    OS.write_escaped(Line);
    OS << "\\n\"\n";
    Rest = Tail;
  }
  OS << ");\n";
}

} // namespace neverd
