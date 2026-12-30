//===- X86RepStateAsm.h - Owned REP completion assembly -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// One fallback template owns the DF window and full register completion.
/// The local branch preserves MPX bounds. No stack scratch or memory probe
/// is inserted around the actual REP access.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_LLVM_X86_X86REPSTATEASM_H
#define NEVERD_BACKEND_LLVM_X86_X86REPSTATEASM_H

#include "neverd/ir/intrinsics/X86/X86RepState.h"

#include <optional>
#include <string>
#include <vector>

namespace neverd {

inline constexpr char X86RepAsmMarker[] = "# neverd-rep-state-v1:";

struct X86RepAsm {
  Intrinsic Id;
  uint32_t Descriptor;
  uint16_t WordBytes;
  X86RepControl Control;
  X86RepContract Contract;
  std::string Text;
  std::string Constraints;
  std::vector<std::string> OutputConstraints;
  std::vector<std::string> InputConstraints;
};

/// LLVM owns an exact AT&T template. In exported C the same instructions
/// can share a function with either dialect of GNU extended asm. Preserve
/// the marker, control flow and constraints; vary only their spelling.
inline std::string x86RepAsmText(const X86RepAsm &P, bool BothDialects) {
  const auto Spell = [&](const std::string &Att, const std::string &Intel) {
    return BothDialects ? "{" + Att + "|" + Intel + "}" : Att;
  };
  const auto &C = P.Contract;
  const auto &Control = P.Control;
  const auto Df = std::to_string(P.OutputConstraints.size() + 3);
  std::string Text = X86RepAsmMarker + std::string(C.Name) + ":" +
                     std::to_string(P.Descriptor) + "\n\tcld\n\t" +
                     Spell("testl", "test") + " $" + Df + ",$" + Df +
                     "\n\trepne; je 1f\n\tstd\n\t1:\n\t";
  const auto MaskFlags = [&] {
    const auto Mask = std::to_string(X86RepFlagsMask);
    return Spell("andl $$" + Mask + ",%eax", "and eax," + Mask);
  };
  if (C.Compare) {
    const bool Wide = P.WordBytes == 8;
    if (P.Id == Intrinsic::X86RepScasState)
      Text += (Wide ? Spell("xchgq %rax,%rdx", "xchg rdx,rax")
                    : Spell("xchgl %eax,%edx", "xchg edx,eax")) +
              "\n\t";
    Text += MaskFlags() + "\n\t" + Spell("addb $$127,%al", "add al,127") +
            "\n\tsahf\n\t";
    if (P.Id == Intrinsic::X86RepScasState)
      Text += (Wide ? Spell("movq %rdx,%rax", "mov rax,rdx")
                    : Spell("movl %edx,%eax", "mov eax,edx")) +
              "\n\t";
  }
  if (Control.Segment)
    Text += ".byte " + std::to_string(Control.Segment) + "\n\t";
  if (Control.AddressBytes != P.WordBytes)
    Text += Control.AddressBytes == 4 ? "addr32 " : "addr16 ";
  Text += Control.NotEqual ? "repne " : "rep ";
  Text += C.Name;
  Text += Control.ElementBytes == 8   ? "q"
          : Control.ElementBytes == 4 ? Spell("l", "d")
          : Control.ElementBytes == 2 ? "w"
                                      : "b";
  if (C.Compare)
    Text += "\n\tlahf\n\tseto " + Spell("%al", "al") + "\n\t" + MaskFlags();
  return Text + "\n\tcld";
}

inline std::optional<X86RepAsm> x86RepAsm(Intrinsic Id, Arch A,
                                          uint32_t Descriptor) {
  const auto C = x86RepContract(Id);
  const auto Control = x86RepControl(Id, A, Descriptor);
  if (!C || !Control)
    return std::nullopt;
  X86RepAsm P{
      Id,       Descriptor, static_cast<uint16_t>(A == Arch::X64 ? 8 : 4),
      *Control, *C,         {},
      {},       {},         {}};
  if (Id == Intrinsic::X86RepMovsState || Id == Intrinsic::X86RepCmpsState) {
    P.OutputConstraints = {"={si}", "={di}", "={cx}"};
    P.InputConstraints = {"0", "1", "2", "r"};
  } else if (Id == Intrinsic::X86RepLodsState) {
    P.OutputConstraints = {"={si}", "={cx}", "={ax}"};
    P.InputConstraints = {"0", "1", "2", "r"};
  } else {
    P.OutputConstraints = {C->Source ? "={si}" : "={di}", "={cx}"};
    P.InputConstraints = {"0", "1", C->Port ? "{dx}" : "{ax}", "r"};
  }
  if (C->Compare) {
    P.OutputConstraints.push_back("={ax}");
    if (Id == Intrinsic::X86RepScasState) {
      P.InputConstraints[2] = "2";
      P.OutputConstraints.push_back("={dx}");
    }
    P.InputConstraints.push_back("3");
  }
  P.Text = x86RepAsmText(P, /*BothDialects=*/false);
  for (const auto &Constraint : P.OutputConstraints)
    P.Constraints += Constraint + ',';
  for (const auto &Constraint : P.InputConstraints)
    P.Constraints += Constraint + ',';
  P.Constraints += "~{memory},~{dirflag},~{flags}";
  return P;
}

inline std::string x86RepNativeName(Intrinsic Id, Arch A) {
  const auto C = x86RepContract(Id);
  if (!C || (A != Arch::X86 && A != Arch::X64))
    return {};
  return "llvm.x86.rep." + std::string(C->Name) + ".state" +
         (A == Arch::X86 ? "32" : "");
}

} // namespace neverd

#endif // NEVERD_BACKEND_LLVM_X86_X86REPSTATEASM_H
