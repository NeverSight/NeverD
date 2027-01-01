//===- X86LinuxNativeFrame.cpp - Physical Linux transfers ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The control page is entered by RET with no caller PC. In particular a C
/// prologue, even one that later restores ESP, corrupts the peer's frame.
//===----------------------------------------------------------------------===//

#include "neverd/ir/med/X86/X86LinuxNativeFrame.h"

#include "XenCall.h"

#include "neverd/ir/med/X86/X86LinuxCall.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/DirectBranch.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/loader/X86LinuxPatchSites.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Endian.h"

#include <algorithm>
#include <capstone/capstone.h>
#include <cstdint>
#include <iterator>
#include <string>

namespace neverd {
namespace {
const Symbol *linked(const BinaryImage &Image, va_t PC) {
  const auto *S = Image.findSymbolAt(PC);
  return S && !S->IsSection && !S->IsBoundaryGuess &&
                 S->Origin == NameOrigin::Stated && Image.isCodeAddress(PC)
             ? S
             : nullptr;
}

// Decoder handles are pooled. ATT syntax also changes operand order;
// never switch a handle that a later lift will use.
class FrameDecoder {
  csh Handle = 0;
  cs_insn *Insn = nullptr;

public:
  explicit FrameDecoder(cs_mode Mode) {
    if (cs_open(CS_ARCH_X86, Mode, &Handle) == CS_ERR_OK &&
        cs_option(Handle, CS_OPT_DETAIL, CS_OPT_ON) == CS_ERR_OK &&
        cs_option(Handle, CS_OPT_SYNTAX, CS_OPT_SYNTAX_ATT) == CS_ERR_OK)
      Insn = cs_malloc(Handle);
  }

  FrameDecoder(const FrameDecoder &) = delete;
  FrameDecoder &operator=(const FrameDecoder &) = delete;
  ~FrameDecoder() {
    if (Insn)
      cs_free(Insn, 1);
    if (Handle)
      cs_close(&Handle);
  }

  const cs_insn *read(const uint8_t *&Cursor, size_t &Left, uint64_t &PC) {
    if (!Insn || !cs_disasm_iter(Handle, &Cursor, &Left, &PC, Insn) ||
        !Insn->detail)
      return nullptr;
    return Insn;
  }
};

void appendInstruction(std::string &Text, const cs_insn &I) {
  Text += I.mnemonic;
  if (*I.op_str) {
    Text += ' ';
    Text += I.op_str;
  }
}

// arch/x86/kernel/relocate_kernel_32.S. Keep the two RET destinations,
// both page swaps and the peer's returning edge together. Labels must be
// recomputed by the assembler: even a different encoding of a short jump
// moves the CALL/POP used to find the physical control page.
std::string controlPage(const BinaryImage &Image, const Symbol &Entry) {
  const auto Size = Entry.Size;
  if (Size < 3 || Size > 4096 || !Image.isCodeRange(Entry.Addr, Size) ||
      Image.hasBytePatchIn(Entry.Addr, Size))
    return {};
  const auto *Code = Image.readVA(Entry.Addr, Size);
  if (!Code || Code[0] != 0x6a || Code[1] != 0 || Code[2] != 0x52)
    return {};

  const auto End = Entry.Addr + Size;
  const auto *Virtual = linked(Image, End);
  if (!Virtual || Virtual->Name != "virtual_mapped")
    return {};
  FrameDecoder D(CS_MODE_32);
  va_t Resume = InvalidVA, Page = InvalidVA, Swap = InvalidVA;
  unsigned Returns = 0, Swaps = 0;
  bool Peer = false, NewStack = false, VirtualPC = false;
  llvm::SmallDenseMap<va_t, unsigned, 4> Targets;
  unsigned NextLabel = 1, ResumeLabel = 0;
  std::string Text = "0:";
  auto *Cursor = Code;
  size_t Left = Size;
  uint64_t Next = Entry.Addr;
  while (Left) {
    const auto PC = Next;
    const auto *Bytes = Cursor;
    const auto *I = D.read(Cursor, Left, Next);
    if (!I)
      return {};
    const auto &X = I->detail->x86;
    Text += "\n\t";
    if (auto It = Targets.find(PC); It != Targets.end()) {
      Text += std::to_string(It->second) + ": ";
      Targets.erase(It);
    }
    const auto Local = [&](va_t Address) {
      auto [It, Fresh] = Targets.try_emplace(Address, NextLabel);
      NextLabel += Fresh;
      return std::to_string(It->second) + "f";
    };
    if (I->id == X86_INS_CALL && X.op_count == 1 &&
        X.operands[0].type == X86_OP_IMM) {
      const va_t To = uint32_t(X.operands[0].imm);
      if (To == Next) {
        if (!Peer || Resume != InvalidVA || End - Next < 7 ||
            Bytes[I->size] != 0x5b || Bytes[I->size + 1] != 0x81 ||
            Bytes[I->size + 2] != 0xeb)
          return {};
        Resume = To;
        Page =
            uint32_t(To - llvm::support::endian::read32le(Bytes + I->size + 3));
        const auto *Base = linked(Image, Page);
        if (!Base || Base->Name != "relocate_kernel" || Page >= Entry.Addr ||
            Base->Size != Entry.Addr - Page)
          return {};
        Text += "calll " + Local(To);
        ResumeLabel = Targets.lookup(To);
      } else {
        const auto *Helper = linked(Image, To);
        if (!Helper || Helper->Name != "swap_pages" ||
            Image.functionHasBytePatch(To) || Swaps > 1 ||
            (Swaps && (Swap != To || Page == InvalidVA)))
          return {};
        Swap = To;
        ++Swaps;
        Text += "calll swap_pages";
      }
    } else if (I->id == X86_INS_JE || I->id == X86_INS_JNE ||
               I->id == X86_INS_JMP) {
      if (X.op_count != 1 || X.operands[0].type != X86_OP_IMM)
        return {};
      const va_t To = uint32_t(X.operands[0].imm);
      if (To < Next || To >= End)
        return {};
      Text += std::string(I->mnemonic) + " " + Local(To);
    } else if (Resume != InvalidVA && PC == Resume + 1) {
      // Use the emitted label, not the original offset of the CALL/POP.
      Text += "subl $(" + std::to_string(ResumeLabel) + "b-0b+" +
              std::to_string(Entry.Addr - Page) + "), %ebx";
    } else {
      switch (I->id) {
      case X86_INS_MOV:
        if (X.op_count == 2 && X.operands[0].type == X86_OP_MEM &&
            X.operands[1].type == X86_OP_REG &&
            X.operands[1].reg == X86_REG_ESP)
          NewStack = true;
        break;
      case X86_INS_CALL:
        if (!NewStack || Returns != 1 || Peer || X.op_count != 1 ||
            X.operands[0].type != X86_OP_REG ||
            X.operands[0].reg != X86_REG_EDX)
          return {};
        Peer = true;
        break;
      case X86_INS_ADD:
        if (Page != InvalidVA && X.op_count == 2 &&
            X.operands[0].type == X86_OP_IMM &&
            uint32_t(X.operands[0].imm) == End - Page &&
            X.operands[1].type == X86_OP_REG &&
            X.operands[1].reg == X86_REG_EAX)
          VirtualPC = true;
        break;
      case X86_INS_RET:
        if (X.op_count ||
            (Returns == 0 ? Swaps != 1 || NewStack
                          : Returns != 1 || Swaps != 2 || !VirtualPC))
          return {};
        ++Returns;
        break;
      case X86_INS_PUSH:
      case X86_INS_POP:
      case X86_INS_OR:
      case X86_INS_AND:
      case X86_INS_XOR:
      case X86_INS_TEST:
      case X86_INS_LEA:
      case X86_INS_INT3:
        break;
      default:
        return {};
      }
      appendInstruction(Text, *I);
    }
  }
  if (!Targets.empty())
    return {};
  return Returns == 2 && Code[Size - 1] == 0xcc && Code[Size - 2] == 0xc3
             ? Text
             : std::string{};
}

// arch/x86/kernel/ftrace_64.S. The register save area is live across
// global inner labels. Keep a single patchable call and a single restore
// per path; never turn a fallthrough into a C call pushing another PC.
std::string traceFrame(const BinaryImage &Image, const Symbol &Entry) {
  // The save area spans several separately selectable ELF labels.
  // Relocate fallthrough as JMP, including TEST -> JNE: a CALL would
  // displace the flags slot even if its callee had no C prologue.
  const llvm::StringRef Name = Entry.Name;
  const bool Regs = Name.starts_with("ftrace_regs_");
  const bool Flags = Name == "ftrace_regs_caller_jmp";
  const bool Setup = Name == (Regs ? "ftrace_regs_caller" : "ftrace_caller");
  const bool Ops = Name.ends_with("_caller_op_ptr");
  const auto *Owner =
      Image.findSymbol(Regs ? "ftrace_regs_caller" : "ftrace_caller");
  if (!Owner || !Owner->IsFunc || Owner->Origin != NameOrigin::Stated ||
      Owner->IsBoundaryGuess || Entry.Addr < Owner->Addr ||
      Entry.Addr - Owner->Addr >= Owner->Size ||
      !Image.isCodeRange(Owner->Addr, Owner->Size) ||
      Image.hasBytePatchIn(Owner->Addr, Owner->Size))
    return {};
  const auto End = Owner->Addr + Owner->Size;
  const auto *Exit =
      Image.findSymbol(Regs ? "ftrace_regs_caller_end" : "ftrace_caller_end");
  if (!Exit || Exit->Addr <= Entry.Addr || Exit->Addr >= End ||
      Exit->Origin != NameOrigin::Stated || Exit->IsBoundaryGuess)
    return {};
  const Symbol *Fallthrough = nullptr;
  if (Setup || Ops || (Regs && !Flags)) {
    const auto Next =
        Setup ? (Regs ? "ftrace_regs_caller_op_ptr" : "ftrace_caller_op_ptr")
        : Ops ? (Regs ? "ftrace_regs_call" : "ftrace_call")
              : "ftrace_regs_caller_jmp";
    Fallthrough = Image.findSymbol(Next);
    if (!Fallthrough || Fallthrough->Origin != NameOrigin::Stated ||
        Fallthrough->IsBoundaryGuess || Fallthrough->Addr <= Entry.Addr ||
        Fallthrough->Addr >= Exit->Addr)
      return {};
  }
  size_t Left = (Fallthrough ? Fallthrough->Addr : End) - Entry.Addr;
  const auto *Cursor = Image.readVA(Entry.Addr, Left);
  if (!Cursor)
    return {};
  FrameDecoder D(CS_MODE_64);
  uint64_t Next = Entry.Addr;
  va_t Alternate = InvalidVA;
  unsigned Returns = 0;
  bool LoadedOps = false;
  unsigned Prev = X86_INS_INVALID;
  std::string Text;
  const auto First = Flags    ? X86_INS_JNE
                     : Ops    ? X86_INS_MOV
                     : !Setup ? X86_INS_CALL
                     : Regs   ? X86_INS_PUSHFQ
                              : X86_INS_SUB;
  while (Left) {
    const auto PC = Next;
    const auto *I = D.read(Cursor, Left, Next);
    if (!I)
      return {};
    const auto &X = I->detail->x86;
    if (PC != Entry.Addr)
      Text += "\n\t";
    if (PC == Alternate)
      Text += "1: ";
    if (PC == Entry.Addr && I->id != First)
      return {};
    switch (I->id) {
    case X86_INS_JNE:
      if (!Flags || PC != Entry.Addr || X.op_count != 1 ||
          X.operands[0].type != X86_OP_IMM)
        return {};
      Alternate = X.operands[0].imm;
      if (Alternate <= Exit->Addr || Alternate >= End)
        return {};
      Text += "jne 1f";
      break;
    case X86_INS_CALL:
    case X86_INS_JMP: {
      if (X.op_count != 1 || X.operands[0].type != X86_OP_IMM)
        return {};
      const auto *To = linked(Image, X.operands[0].imm);
      if (I->id == X86_INS_CALL) {
        if (PC != Entry.Addr || !To || To->Name != "ftrace_stub")
          return {};
        Text += "callq ftrace_stub";
      } else {
        if (!To || To->Name != "__x86_return_thunk" ||
            (Flags && Prev != X86_INS_POPFQ) ||
            (!Returns && PC != Exit->Addr) ||
            Next != (Flags && !Returns ? Alternate : End))
          return {};
        ++Returns;
        Text += "jmp __x86_return_thunk";
      }
      break;
    }
    case X86_INS_MOV:
    case X86_INS_LEA:
    case X86_INS_ADD:
    case X86_INS_SUB:
    case X86_INS_TEST:
    case X86_INS_PUSHFQ:
    case X86_INS_POPFQ: {
      // Apart from the one relocatable global, all memory operands must
      // be relative to the inherited stack. No numeric image addresses.
      bool Global = false;
      for (unsigned J = 0; J < X.op_count; ++J) {
        const auto &Op = X.operands[J];
        if (Op.type != X86_OP_MEM)
          continue;
        if (Op.mem.index != X86_REG_INVALID ||
            Op.mem.segment != X86_REG_INVALID)
          return {};
        if (Op.mem.base == X86_REG_RSP)
          continue;
        if (!Ops || PC != Entry.Addr || Op.mem.base != X86_REG_RIP || J ||
            Op.size != 8 || X.op_count != 2 ||
            X.operands[1].type != X86_OP_REG ||
            X.operands[1].reg != X86_REG_RDX)
          return {};
        const auto *Data = Image.findSymbolAt(Next + Op.mem.disp);
        if (!Data || Data->Name != "function_trace_op" || Data->IsFunc ||
            Data->Origin != NameOrigin::Stated || Data->Size != 8 ||
            !Image.isDataAddress(Data->Addr))
          return {};
        Global = LoadedOps = true;
      }
      if (Global)
        Text += "movq function_trace_op(%rip), %rdx";
      else
        appendInstruction(Text, *I);
      break;
    }
    default:
      return {};
    }
    Prev = I->id;
  }
  if (Fallthrough) {
    if (Ops != LoadedOps || (Regs && !Setup && !Ops && Prev != X86_INS_TEST))
      return {};
    Text += "\n\tjmp " + Fallthrough->Name;
  } else if (Returns != (Flags ? 2u : 1u))
    return {};
  return Text;
}

// The entry paths below run before a C frame exists. Operate on the linked
// instruction span, not the set of blocks the caller happened to select.
// Accept only the transfers of that frame. Every other branch must land
// on a decoded local instruction; data operands must be relocatable.
enum class EntryFrame {
  None,
  Syscall,
  SafeStack,
  Exception,
  Failsafe,
  Paranoid,
  Nmi,
  Suspend
};

EntryFrame entryFrame(llvm::StringRef Name) {
  if (Name == "entry_SYSCALL_64" || Name == "entry_SYSCALL_compat")
    return EntryFrame::Syscall;
  if (Name == "entry_SYSCALL_64_safe_stack" ||
      Name == "entry_SYSCALL_compat_safe_stack")
    return EntryFrame::SafeStack;
  if (Name == "asm_exc_debug" || Name == "asm_exc_machine_check" ||
      Name == "asm_exc_vmm_communication")
    return EntryFrame::Exception;
  if (Name == "xen_failsafe_callback")
    return EntryFrame::Failsafe;
  if (Name == "paranoid_exit")
    return EntryFrame::Paranoid;
  if (Name == "nmi_no_fsgsbase" || Name == "nmi_swapgs" ||
      Name == "nmi_restore")
    return EntryFrame::Nmi;
  if (Name == "do_suspend_lowlevel")
    return EntryFrame::Suspend;
  return EntryFrame::None;
}

const Symbol *stated(const BinaryImage &Image, llvm::StringRef Name) {
  const auto *S = Image.findSymbol(Name);
  return S && !S->IsSection && !S->IsBoundaryGuess &&
                 S->Origin == NameOrigin::Stated
             ? S
             : nullptr;
}

struct Transfer {
  unsigned Opcode;
  llvm::StringRef Label;
};

std::string entryAssembly(const BinaryImage &Image, const Symbol &S,
                          EntryFrame Frame) {
  const llvm::StringRef Name = S.Name;
  const bool Compat = Name.starts_with("entry_SYSCALL_compat");
  const bool VC = Name == "asm_exc_vmm_communication";
  const Symbol *Owner = &S, *Fallthrough = nullptr;
  llvm::SmallVector<Transfer, 8> Edges;
  // Prove the external calls and branches in instruction order, including
  // both sides of the saved-CS test. No input symbol is pasted into asm.
  switch (Frame) {
  case EntryFrame::Syscall:
  case EntryFrame::SafeStack: {
    const bool Safe = Frame == EntryFrame::SafeStack;
    if (Safe)
      Owner =
          stated(Image, Compat ? "entry_SYSCALL_compat" : "entry_SYSCALL_64");
    Fallthrough =
        stated(Image, Safe ? (Compat ? "entry_SYSCALL_compat_after_hwframe"
                                     : "entry_SYSCALL_64_after_hwframe")
                           : (Compat ? "entry_SYSCALL_compat_safe_stack"
                                     : "entry_SYSCALL_64_safe_stack"));
    if (!Fallthrough || !Image.isCodeAddress(Fallthrough->Addr))
      return {};
    break;
  }
  case EntryFrame::Exception:
    Edges.push_back({X86_INS_CALL, "paranoid_entry"});
    if (VC)
      Edges.push_back({X86_INS_CALL, "vc_switch_off_ist"});
    Edges.push_back({X86_INS_CALL,
                     VC ? "kernel_exc_vmm_communication" : Name.drop_front(4)});
    Edges.push_back({X86_INS_JMP, "paranoid_exit"});
    Edges.push_back({X86_INS_CALL, "error_entry"});
    Edges.push_back({X86_INS_CALL, VC ? "user_exc_vmm_communication"
                                   : Name == "asm_exc_debug"
                                       ? "noist_exc_debug"
                                       : "noist_exc_machine_check"});
    Edges.push_back({X86_INS_JMP, "error_return"});
    break;
  case EntryFrame::Failsafe:
    Edges = {{X86_INS_JMP, "asm_exc_general_protection"},
             {X86_INS_JMP, "error_return"}};
    break;
  case EntryFrame::Paranoid:
    Edges = {{X86_INS_JMP, "restore_regs_and_return_to_kernel"},
             {X86_INS_JNE, "restore_regs_and_return_to_kernel"},
             {X86_INS_JMP, "restore_regs_and_return_to_kernel"}};
    break;
  case EntryFrame::Nmi:
    Owner = stated(Image, "asm_exc_nmi");
    break;
  case EntryFrame::Suspend:
    Edges = {{X86_INS_CALL, "save_processor_state"},
             {X86_INS_CALL, "x86_acpi_enter_sleep_state"},
             {X86_INS_JMP, "restore_processor_state"}};
    break;
  case EntryFrame::None:
    return {};
  }
  if (!Owner || S.Addr < Owner->Addr || S.Addr - Owner->Addr >= Owner->Size ||
      !Image.isCodeRange(Owner->Addr, Owner->Size) ||
      Image.hasBytePatchIn(Owner->Addr, Owner->Size))
    return {};
  const va_t End = Fallthrough ? Fallthrough->Addr : Owner->Addr + Owner->Size;
  if (End <= S.Addr || End > Owner->Addr + Owner->Size)
    return {};
  size_t Left = End - S.Addr;
  const auto *Cursor = Image.readVA(S.Addr, Left);
  if (!Cursor)
    return {};

  // A forward reference is consumed only at an instruction boundary.
  llvm::SmallDenseMap<va_t, unsigned, 8> Labels;
  unsigned ID = 0, Edge = 0, Pushes = 0, Pops = 0, PerCpu = 0;
  auto Local = [&](va_t To) {
    auto [It, New] = Labels.try_emplace(To, ID + 1);
    ID += New;
    return std::to_string(It->second) + "f";
  };
  FrameDecoder Decoder(CS_MODE_64);
  std::string Text;
  uint64_t Next = S.Addr;
  unsigned Last = X86_INS_INVALID;
  va_t Resume = InvalidVA, Split = InvalidVA;
  unsigned Context = 0;
  bool Stack = false, Flags = false, Swapped = false;
  while (Left) {
    const auto PC = Next;
    const auto *I = Decoder.read(Cursor, Left, Next);
    if (!I)
      return {};
    const auto &X = I->detail->x86;
    if (PC != S.Addr)
      Text += "\n\t";
    if (auto It = Labels.find(PC); It != Labels.end()) {
      Text += std::to_string(It->second) + ": ";
      Labels.erase(It);
    }
    if (PC == S.Addr) {
      if ((Frame == EntryFrame::Syscall && I->id != X86_INS_SWAPGS) ||
          (Frame == EntryFrame::Failsafe && I->id != X86_INS_MOV) ||
          (Frame == EntryFrame::Paranoid && I->id != X86_INS_JMP) ||
          (Frame == EntryFrame::Nmi &&
           I->id != (Name == "nmi_restore"  ? X86_INS_POP
                     : Name == "nmi_swapgs" ? X86_INS_SWAPGS
                                            : X86_INS_TEST)))
        return {};
    }
    const unsigned Prev = Last;
    Last = I->id;
    switch (I->id) {
    case X86_INS_JMP:
    case X86_INS_JNE:
    case X86_INS_JAE:
    case X86_INS_CALL: {
      if (X.op_count != 1 || X.operands[0].type != X86_OP_IMM)
        return {};
      const va_t To = X.operands[0].imm;
      Text += I->mnemonic;
      Text += ' ';
      if (To >= Next && To < End && I->id != X86_INS_CALL) {
        if (Frame == EntryFrame::Suspend && To != Resume)
          return {};
        if (Frame == EntryFrame::Exception || Frame == EntryFrame::Nmi ||
            Frame == EntryFrame::Failsafe) {
          if (I->id != X86_INS_JNE ||
              Prev != (Frame == EntryFrame::Failsafe ? X86_INS_CMP
                                                     : X86_INS_TEST) ||
              (Split != InvalidVA && Split != To))
            return {};
          Split = To;
        }
        Text += Local(To);
      } else {
        if (Edge >= Edges.size() || Edges[Edge].Opcode != I->id)
          return {};
        const auto Target = Edges[Edge++].Label;
        const auto *Dest = linked(Image, To);
        if (!Dest || Dest->Name != Target || Image.functionHasBytePatch(To) ||
            (Target == "error_entry" && PC != Split))
          return {};
        Text += Target;
      }
      continue;
    }
    case X86_INS_PUSH:
      ++Pushes;
      break;
    case X86_INS_POP:
      ++Pops;
      break;
    case X86_INS_MOV:
      if (X.op_count != 2)
        return {};
      Stack |=
          X.operands[1].type == X86_OP_REG && X.operands[1].reg == X86_REG_RSP;
      break;
    case X86_INS_SWAPGS:
      Swapped = true;
      break;
    case X86_INS_POPFQ:
      Flags = true;
      break;
    case X86_INS_PUSHFQ:
    case X86_INS_NOP:
    case X86_INS_CLD:
    case X86_INS_STD:
    case X86_INS_ADD:
    case X86_INS_SUB:
    case X86_INS_SHR:
    case X86_INS_AND:
    case X86_INS_XOR:
    case X86_INS_TEST:
    case X86_INS_CMP:
    case X86_INS_BT:
    case X86_INS_BTR:
    case X86_INS_BTS:
    case X86_INS_WRMSR:
    case X86_INS_WRGSBASE:
      break;
    case X86_INS_IRETQ:
      if (Frame != EntryFrame::Nmi || Left)
        return {};
      break;
    default:
      return {};
    }

    // The resume address is both stored and branched to. Refer to the same
    // assembler label even if a branch changes width when reassembled.
    if (Frame == EntryFrame::Suspend && I->id == X86_INS_MOV &&
        X.operands[0].type == X86_OP_IMM && X.operands[0].size == 8) {
      const va_t To = X.operands[0].imm;
      const auto &Out = X.operands[1];
      if (Out.type == X86_OP_REG && Out.reg == X86_REG_RAX) {
        const auto *Data = stated(Image, "saved_context");
        if (!Data || Data->Addr != To || Data->IsFunc ||
            !Image.isDataAddress(To) || (++Context == 2 && PC != Resume))
          return {};
        Text += "movq $saved_context, %rax";
      } else {
        const auto *Data = stated(Image, "saved_rip");
        if (Resume != InvalidVA || To < Next || To >= End || !Data ||
            Out.type != X86_OP_MEM || Out.mem.base != X86_REG_RIP ||
            Out.mem.index || Out.mem.segment ||
            Next + Out.mem.disp != Data->Addr ||
            !Image.isDataAddress(Data->Addr))
          return {};
        Resume = To;
        Text += "movq $" + Local(To) + ", saved_rip(%rip)";
      }
      continue;
    }
    bool Relocated = false;
    for (unsigned J = 0; J != X.op_count; ++J) {
      const auto &Op = X.operands[J];
      if (Op.type == X86_OP_IMM && Op.size == 8 && Op.imm != int32_t(Op.imm))
        return {};
      if (Op.type != X86_OP_MEM)
        continue;
      const auto &M = Op.mem;
      if (M.index)
        return {};
      if (!M.segment &&
          (M.base == X86_REG_RSP ||
           (Frame == EntryFrame::Suspend && M.base == X86_REG_RAX)))
        continue;
      if (M.base || Relocated)
        return {};
      if (M.segment == X86_REG_GS) {
        // Keep GS-relative operands tied to the linked per-CPU object,
        // never to this kernel's per-CPU layout.
        const bool Tlb = I->id == X86_INS_BT || I->id == X86_INS_BTR;
        const bool Save = J || I->id == X86_INS_PUSH;
        const auto *Data = stated(Image, Tlb    ? "cpu_tlbstate"
                                         : Save ? "cpu_tss_rw"
                                                : "cpu_current_top_of_stack");
        if (!Data || Data->IsFunc || uint64_t(M.disp) < Data->Addr ||
            Op.size > Data->Size ||
            uint64_t(M.disp) - Data->Addr > Data->Size - Op.size)
          return {};
        const auto Offset = uint64_t(M.disp) - Data->Addr;
        const auto Operand =
            "%gs:" + Data->Name + (Offset ? "+" + std::to_string(Offset) : "");
        if (Tlb && J == 1 && X.operands[0].type == X86_OP_REG &&
            X.operands[0].reg == X86_REG_RAX)
          Text += std::string(I->mnemonic) + " %rax, " + Operand;
        else if (I->id == X86_INS_PUSH && Op.size == 8)
          Text += "pushq " + Operand;
        else if (I->id == X86_INS_MOV && Op.size == 8 &&
                 X.operands[1 - J].type == X86_OP_REG &&
                 X.operands[1 - J].reg == X86_REG_RSP)
          Text += Save ? "movq %rsp, " + Operand : "movq " + Operand + ", %rsp";
        else
          return {};
        ++PerCpu;
      } else if (Frame == EntryFrame::Suspend && !M.segment && J == 1 &&
                 I->id == X86_INS_MOV && Op.size == 8 &&
                 X.operands[0].type == X86_OP_REG) {
        const auto *Data = Image.findSymbolAt(M.disp);
        if (!Data || Data->IsFunc || Data->IsBoundaryGuess ||
            Data->Origin != NameOrigin::Stated ||
            !Image.isDataAddress(M.disp) ||
            (Data->Name != "saved_rsp" && Data->Name != "saved_rbp" &&
             Data->Name != "saved_rdi" && Data->Name != "saved_rsi" &&
             Data->Name != "saved_rbx"))
          return {};
        const auto Reg = llvm::StringRef(I->op_str).split(',').first;
        if (!Reg.starts_with("%") ||
            Reg.drop_front() != llvm::StringRef(Data->Name).drop_front(6))
          return {};
        Text += "movq " + Reg.str() + ", " + Data->Name;
      } else
        return {};
      Relocated = true;
    }
    if (!Relocated)
      appendInstruction(Text, *I);
  }
  if (!Labels.empty() || Edge != Edges.size())
    return {};
  switch (Frame) {
  case EntryFrame::Syscall:
    if (!Stack || Last != X86_INS_MOV || PerCpu != (Compat ? 1u : 2u))
      return {};
    break;
  case EntryFrame::SafeStack:
    if (Pushes != 5 || Last != X86_INS_PUSH || PerCpu != (Compat ? 0u : 1u))
      return {};
    break;
  case EntryFrame::Nmi:
    if (Pops != 15 || Last != X86_INS_IRETQ ||
        (Name != "nmi_restore" && !Swapped) ||
        (Name == "nmi_no_fsgsbase" && Split == InvalidVA))
      return {};
    break;
  case EntryFrame::Exception:
    if (!Stack || Pushes != (VC ? 0u : 1u) || Last != X86_INS_JMP)
      return {};
    break;
  case EntryFrame::Failsafe:
    if (Split == InvalidVA || Pushes != 17 || Last != X86_INS_JMP)
      return {};
    break;
  case EntryFrame::Paranoid:
    if (!Swapped || PerCpu != 2 || Last != X86_INS_JMP)
      return {};
    break;
  case EntryFrame::Suspend:
    if (!Flags || !Stack || Context != 2 || Last != X86_INS_JMP)
      return {};
    break;
  case EntryFrame::None:
    return {};
  }
  if (Fallthrough)
    Text += "\n\tjmp " + Fallthrough->Name;
  return Text;
}

std::string physicalReturn(const BinaryImage &Image, va_t PC, uint64_t Size) {
  const auto Len = getDirectBranchLength(Image.Arch);
  if ((Size != 1 && Size != Len) || !isX86LinuxPlainReturn(Image, PC))
    return {};
  const auto *Code = Image.readVA(PC, Size);
  if (!Code)
    return {};
  if (Size == 1)
    return Code[0] == 0xc3 ? "ret" : "";
  const auto Jump = decodeDirectBranch(Image.Arch, Image.Mode, Code, Len, PC,
                                       {.Jumps = true});
  if (Jump && Jump->target())
    if (const auto *To = linked(Image, *Jump->target());
        To && To->Name == "__x86_return_thunk")
      return "jmp __x86_return_thunk";
  return {};
}

// arch/x86/kernel/cpu/amd.c: the empty side of ALTERNATIVE is not a
// pure operation. Prove the register setup and the replacement together,
// then retain the linked choice instead of picking a CPU feature at lift time.
std::string dividerFrame(const BinaryImage &Image, const Symbol &Entry) {
  const auto Alt = x86LinuxSingleAlternative(Image, Entry);
  // Only a feature test (possibly inverted), never a direct-call fixup.
  if (!Alt || Alt->Feature >> 17 || Alt->SiteSize != Alt->ReplacementSize)
    return {};
  const va_t After = Alt->Site + Alt->SiteSize;
  const auto Return =
      physicalReturn(Image, After, Entry.Addr + Entry.Size - After);
  auto *Replacement = Image.readVA(Alt->Replacement, Alt->ReplacementSize);
  auto *Code = Image.readVA(Entry.Addr, Entry.Size);
  if (!Replacement || !Code || Return.empty())
    return {};
  const bool Wide = Image.Arch == Arch::X64;
  FrameDecoder D(Wide ? CS_MODE_64 : CS_MODE_32);
  size_t Left = Alt->ReplacementSize;
  uint64_t PC = Alt->Replacement;
  const auto *Div = D.read(Replacement, Left, PC);
  if (!Div || Left || Div->id != X86_INS_DIV)
    return {};
  const auto &X = Div->detail->x86;
  if (X.op_count != 1 || X.operands[0].type != X86_OP_REG ||
      X.operands[0].size != 4)
    return {};
  const auto Divisor = X.operands[0].reg;
  if (Divisor != X86_REG_ECX &&
      !(Wide && (Divisor == X86_REG_EDI || Divisor == X86_REG_ESI ||
                 (Divisor >= X86_REG_R8D && Divisor <= X86_REG_R11D))))
    return {};
  std::string Selected;
  appendInstruction(Selected, *Div);

  // FrameDecoder uses AT&T operand order. Only full 32-bit writes can
  // establish the three inputs. A value read before its definition is
  // unknown, not an implicit zero.
  llvm::SmallDenseMap<unsigned, uint32_t, 4> Values;
  std::string Text;
  PC = Entry.Addr;
  Left = Alt->Site - PC;
  while (Left) {
    const auto *I = D.read(Code, Left, PC);
    if (!I)
      return {};
    if (I->address != Entry.Addr ||
        I->id != (Wide ? X86_INS_ENDBR64 : X86_INS_ENDBR32)) {
      const auto &Args = I->detail->x86;
      if (Args.op_count != 2 || Args.operands[1].type != X86_OP_REG ||
          Args.operands[1].size != 4)
        return {};
      const auto Dest = Args.operands[1].reg;
      if ((Dest != X86_REG_EAX && Dest != X86_REG_EDX && Dest != Divisor) ||
          Values.contains(Dest))
        return {};
      const auto &Src = Args.operands[0];
      if (I->id == X86_INS_XOR && Src.type == X86_OP_REG && Src.reg == Dest)
        Values[Dest] = 0;
      else if (I->id == X86_INS_MOV && Src.type == X86_OP_IMM)
        Values[Dest] = uint32_t(Src.imm);
      else if (I->id == X86_INS_MOV && Src.type == X86_OP_REG &&
               Values.contains(Src.reg))
        Values[Dest] = Values.lookup(Src.reg);
      else
        return {};
    }
    appendInstruction(Text, *I);
    Text += "\n\t";
  }
  if (Values.size() != 3 || Values.lookup(X86_REG_EAX) ||
      Values.lookup(X86_REG_EDX) || Values.lookup(Divisor) != 1)
    return {};
  Left = Alt->SiteSize;
  Text += "661:";
  while (Left) {
    const auto *I = D.read(Code, Left, PC);
    if (!I || I->id != X86_INS_NOP)
      return {};
    // A two-byte NOP can disassemble as just 'nop'. Retain the precise
    // patch span, even when the assembler would choose a shorter encoding.
    for (unsigned J = 0; J < I->size; ++J)
      Text += "\n\t.byte " + std::to_string(I->bytes[J]);
  }
  Text += "\n662:\n\t.pushsection .altinstructions,\"a\""
          "\n\t.long 661b - .\n\t.long 663f - .\n\t";
  Text += Alt->FeatureBytes == 2 ? ".short " : ".long ";
  Text += std::to_string(Alt->Feature);
  Text += "\n\t.byte 662b-661b, 664f-663f\n\t.popsection"
          "\n\t.pushsection .altinstr_replacement,\"ax\"\n663:\n\t";
  return Text + Selected + "\n664:\n\t.popsection\n\t" + Return;
}
} // namespace

bool x86LinuxVerwSelector(const BinaryImage &Image, va_t Entry,
                          llvm::StringRef Name) {
  if (Name != "x86_verw_sel" || Image.Arch != Arch::X64 || !Image.isELF() ||
      Image.IsRelocatable || !isLinuxKernelTypeImage(Image))
    return false;
  // arch/x86/entry/entry.S emits __KERNEL_DS followed by INT3 padding
  // to the next cache line. A name alone is not evidence of data.
  const auto *S = linked(Image, Entry);
  if (!S || S->Name != Name || S->IsFunc || S->Size != 64 || Entry % S->Size ||
      !Image.isCodeRange(Entry, S->Size) ||
      Image.hasBytePatchIn(Entry, S->Size))
    return false;
  const auto *Bytes = Image.readVA(Entry, S->Size);
  return Bytes && llvm::support::endian::read16le(Bytes) == 0x18 &&
         std::all_of(Bytes + 2, Bytes + S->Size,
                     [](uint8_t V) { return V == 0xcc; });
}

// arch/x86/lib/atomic64_cx8_32.S: EBX is not a second argument. It
// supplies both low halves of a locked self-compare/exchange. Preserve
// the physical scratch value and the memory operation, including on a
// compare hit; a plain load or a made-up expected value would not do.
std::string i386LinuxECXFrame(const BinaryImage &Image, va_t Entry,
                              llvm::StringRef Name) {
  if (Name != "atomic64_read_cx8" || Image.Arch != Arch::X86 ||
      !Image.isELF() || Image.IsRelocatable || !isLinuxKernelTypeImage(Image))
    return {};
  constexpr uint8_t Read[] = {0x89, 0xd8, 0x89, 0xca, 0xf0, 0x0f, 0xc7, 0x09};
  const auto *S = linked(Image, Entry);
  if (!S || S->Name != Name || !S->IsFunc || S->Size <= sizeof(Read) ||
      !Image.isCodeRange(Entry, S->Size) ||
      Image.hasBytePatchIn(Entry, S->Size))
    return {};
  const auto *Code = Image.readVA(Entry, sizeof(Read));
  if (!Code || !std::equal(std::begin(Read), std::end(Read), Code))
    return {};
  const auto Return =
      physicalReturn(Image, Entry + sizeof(Read), S->Size - sizeof(Read));
  if (Return.empty())
    return {};
  return "movl %ebx, %eax\n\tmovl %ecx, %edx\n\tlock cmpxchg8b (%ecx)\n\t" +
         Return;
}

// The i386 variadic projection uses cdecl, even under -mregparm=3. Save
// nonvolatile registers before loading the selector and the mandatory first
// payload. Never read past the caller's argument list for a short operation.
static std::string i386XenFrame(llvm::StringRef Target) {
  std::string Code = "pushl %ebx\n\tpushl %esi\n\tpushl %edi"
                     "\n\tmovl 16(%esp), %eax\n\tmovl 20(%esp), %ebx";
  const auto FinishAt = [&](unsigned Words) {
    for (unsigned Op = 0; Op <= xen::Mca; ++Op)
      if (xen::payloadWords(Arch::X86, Op) == Words)
        Code += "\n\tcmpl $" + std::to_string(Op) + ", %eax\n\tje 1f";
  };
  FinishAt(1);
  Code += "\n\tmovl 24(%esp), %ecx";
  FinishAt(2);
  Code += "\n\tcmpl $" + std::to_string(xen::SchedOp) +
          ", %eax\n\tjne 2f"
          "\n\tcmpl $" +
          std::to_string(xen::Shutdown) +
          ", %ebx\n\tje 2f"
          "\n\tcmpl $" +
          std::to_string(xen::PinOverride) +
          ", %ebx\n\tjbe 1f\n2:\n\tmovl 28(%esp), %edx";
  FinishAt(3);
  // Unknown selectors retain all five words. A local call keeps the
  // trampoline's jump and marker adjacent and gives us a restore point.
  return Code +
         "\n\tmovl 32(%esp), %esi\n\tmovl 36(%esp), %edi"
         "\n1:\n\tcall 3f\n\tpopl %edi\n\tpopl %esi\n\tpopl %ebx"
         "\n\tret\n3:\n\tjmp " +
         Target.str() + "\n\tud1l %esp, %ecx";
}

std::string x86LinuxNativeFrame(const BinaryImage &Image, va_t Entry,
                                llvm::StringRef Name) {
  if (Image.Arch == Arch::X86)
    if (auto Read = i386LinuxECXFrame(Image, Entry, Name); !Read.empty())
      return Read;
  const bool Restore = Image.Arch == Arch::X86 && Name == "identity_mapped";
  const bool StackJump =
      Image.Arch == Arch::X64 && (Name == "__x86_indirect_its_thunk_rsp" ||
                                  Name == "__x86_indirect_thunk_rsp");
  const bool Trace =
      Image.Arch == Arch::X64 &&
      (Name == "ftrace_caller" || Name == "ftrace_caller_op_ptr" ||
       Name == "ftrace_call" || Name == "ftrace_regs_caller" ||
       Name == "ftrace_regs_caller_op_ptr" || Name == "ftrace_regs_call" ||
       Name == "ftrace_regs_caller_jmp");
  const auto Frame =
      Image.Arch == Arch::X64 ? entryFrame(Name) : EntryFrame::None;
  const bool Xen = Name == "__SCT__xen_hypercall";
  const bool Divider = Name == "amd_clear_divider";
  const bool Probe = Name == "__fentry__" && Image.X86LinuxSites &&
                     Image.X86LinuxSites->hasFtraceSites(Image);
  if ((!Restore && !StackJump && !Trace && !Xen && !Probe && !Divider &&
       Frame == EntryFrame::None) ||
      !Image.isELF() || Image.IsRelocatable || !isLinuxKernelTypeImage(Image))
    return {};
  const auto *S = linked(Image, Entry);
  if (!S || S->Name != Name)
    return {};
  if (Divider)
    return dividerFrame(Image, *S);
  // CONFIG_DYNAMIC_FTRACE initially uses a bare return. A C empty body
  // lets a compiler delete calls to the probe in the same translation
  // unit. Keep the actual register-preserving return or its linked thunk.
  if (Probe)
    return S->IsFunc ? physicalReturn(Image, Entry, S->Size) : std::string{};
  if (Xen) {
    const auto Target = x86LinuxXenTarget(Image, *S);
    if (Target.empty())
      return {};
    if (Image.Arch == Arch::X86)
      return i386XenFrame(Target);
    // Translate the C projection (selector, ...) to the Xen register
    // order. MOVs do not disturb flags or the caller's return address.
    // The static-call UD1 signature stays immediately after the jump.
    return "movq %rdi, %rax\n\tmovq %rsi, %rdi\n\tmovq %rdx, %rsi"
           "\n\tmovq %rcx, %rdx\n\tmovq %r8, %r10\n\tmovq %r9, %r8"
           "\n\tjmp " +
           Target.str() + "\n\tud1l %esp, %ecx";
  }
  if (Frame != EntryFrame::None)
    return entryAssembly(Image, *S, Frame);
  if (Restore)
    return controlPage(Image, *S);
  if (Trace)
    return traceFrame(Image, *S);
  // A prologue would change the jump destination itself.
  if ((!S->Size || S->Size == 2) && Image.isCodeRange(Entry, 2) &&
      !Image.hasBytePatchIn(Entry, 2)) {
    const auto *Code = Image.readVA(Entry, 2);
    if (Code && Code[0] == 0xff && Code[1] == 0xe4)
      return "jmpq *%rsp";
  }
  return {};
}
} // namespace neverd
