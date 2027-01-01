//===- NeverDCAPIDisasm.cpp - C API: disassembly --------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Disassembly functions: JSON array output and annotated text output.
///
//===----------------------------------------------------------------------===//

#include "BytecodeOperands.h"
#include "FunctionAuditReason.h"
#include "InstructionFlow.h"
#include "JSONText.h"
#include "KernelTextExport.h"
#include "ProcessorImage.h"
#include "RecoveredInstructions.h"
#include "SessionImpl.h"
#include "X86TextOutput.h"

#include "neverd/Limits.h"
#include "neverd/decode/NativeOperands.h"
#include "neverd/evm/analysis/EVMAnalyzer.h"
#include "neverd/ir/NdMemoryNames.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/LowInstructionOperations.h"
#include "neverd/sbf/analysis/SBFAnalyzer.h"
#include "neverd/sbf/analysis/SBFFunctionBody.h"
#include "neverd/sdk/Limits.h"
#include "neverd/support/Parallel.h"

#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/NativeFormatting.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <iterator>
#include <optional>
#include <vector>

// The Windows SDK spells its historical const qualifier with this macro.
#ifdef CONST
#undef CONST
#endif

using namespace neverd;
using namespace neverd::sdk;

namespace {
// Keep raw decoder operands available to clients such as the GUI's listing.
// Only the display field/text consumes the shared enum formatter.
/// \p Raw, the operands of the instruction at \p Addr, with the enumerators
/// the user chose naming the immediates \p Immediate types.
std::string enumOperands(
    Session &S, va_t Addr, llvm::StringRef Raw,
    llvm::function_ref<std::optional<NativeImmediate>(unsigned)> Immediate) {
  // An instruction without an enumerator keeps the decoder's text as is.
  const auto At = S.OperandFormats.find(Addr);
  if (At == S.OperandFormats.end() ||
      llvm::none_of(At->second, [](const auto &Entry) {
        return Entry.second.Base == "enum";
      }))
    return Raw.str();
  // Operands as clients count them: commas outside brackets, braces and
  // parentheses separate them.
  std::vector<std::string> Parts;
  size_t Start = 0;
  int Depth = 0;
  for (size_t N = 0; N <= Raw.size(); ++N) {
    const char C = N < Raw.size() ? Raw[N] : '\0';
    if (C == '[' || C == '{' || C == '(')
      ++Depth;
    else if ((C == ']' || C == '}' || C == ')') && Depth > 0)
      --Depth;
    if (N == Raw.size() || (C == ',' && Depth == 0)) {
      Parts.push_back(Raw.slice(Start, N).trim().str());
      Start = N + 1;
    }
  }
  bool Changed = false;
  for (const auto &[Index, Format] : At->second) {
    if (Format.Base != "enum" || Index >= Parts.size())
      continue;
    const auto O = Immediate(Index);
    if (!O)
      continue;
    const auto Previous = S.LastError;
    const auto Value = "0x" + llvm::utohexstr(O->Value);
    const char *Text = neverd_enum_value_json(
        &S, Format.Type.c_str(), Value.c_str(), O->Bits, Format.Delta != 0);
    S.LastError = Previous;
    if (!Text)
      continue;
    auto Parsed = llvm::json::parse(Text);
    neverd_free_string(Text);
    if (!Parsed) {
      llvm::consumeError(Parsed.takeError());
      continue;
    }
    const auto *Object = Parsed->getAsObject();
    if (const auto Name = Object ? Object->getString("text") : std::nullopt) {
      // An ARM-family immediate keeps its `#`.
      Parts[Index] =
          (llvm::StringRef(Parts[Index]).starts_with("#") ? "#" : "") +
          Name->str();
      Changed = true;
    }
  }
  if (!Changed)
    return Raw.str();
  std::string Result;
  for (const auto &Part : Parts) {
    if (!Result.empty())
      Result += ", ";
    Result += Part;
  }
  return Result;
}

std::string displayOperands(Session &S, const Decoder &D, const DecodedInsn &I,
                            llvm::StringRef Operands) {
  std::optional<NativeOperands> Facts;
  return enumOperands(S, I.Addr, Operands, [&](unsigned Index) {
    if (!Facts)
      Facts = describeNativeOperands(D, I, S.Img.Arch, false);
    return nativeImmediateAt(*Facts, I, S.Img.Arch, Index);
  });
}

struct InstructionText {
  llvm::StringRef Mnemonic;
  llvm::StringRef Operands;
};

InstructionText instructionText(const cs_insn *Raw, Arch A) {
  if (!Raw)
    return {};
  if (A == Arch::X64) {
    size_t Mnemonic, Operands;
    X86_textSize(Raw, &Mnemonic, &Operands);
    return {{Raw->mnemonic, Mnemonic}, {Raw->op_str, Operands}};
  }
  return {Raw->mnemonic, Raw->op_str};
}

std::string evmBytes(const evm::LowInstruction &Instruction) {
  std::string Bytes;
  for (uint8_t Byte : Instruction.Encoding)
    Bytes += llvm::utohexstr(Byte, /*LowerCase=*/true, evm::kHexDigitsPerByte);
  return Bytes;
}

std::string sbfBytes(const sbf::LowInstruction &Instruction) {
  std::string Bytes;
  for (uint8_t Byte : Instruction.Encoding)
    Bytes += llvm::utohexstr(Byte, /*LowerCase=*/true, evm::kHexDigitsPerByte);
  return Bytes;
}

llvm::BitVector functionSlots(const sbf::SBFProgram &Program,
                              const sbf::Function &Function) {
  llvm::BitVector Slots(Program.Low.Instructions.size());
  const sbf::FunctionBodyIndex FunctionBodies(Program);
  for (size_t BlockID : FunctionBodies.blocks(Function)) {
    if (BlockID >= Program.Low.Blocks.size())
      continue;
    const sbf::BasicBlock &Block = Program.Low.Blocks[BlockID];
    const size_t End =
        std::min(Block.EndSlot, static_cast<size_t>(Slots.size()));
    for (size_t Slot = Block.StartSlot; Slot < End; ++Slot)
      Slots.set(Slot);
  }
  return Slots;
}

template <typename Visitor>
void visitInstructionReferences(const BinaryImage &Img,
                                const InstructionFlow &Flow, Visitor Visit) {
  for (const InstructionRef &Ref : Flow.Refs)
    Visit(Ref);
  // A transfer through a slot the loader relocated to code reaches the
  // slot's pointer as loaded. Raw and recovered views share this authority.
  if (Flow.Kind == "icall" || Flow.Kind == "ijump")
    for (const InstructionRef &Ref : Flow.Refs)
      if (Ref.Kind == "read" && Img.CodePtrRelocSlots.count(Ref.To))
        if (const auto Target = relocatedPointer(Img, Ref.To))
          Visit(InstructionRef{*Target, Flow.Kind, 0});
}

// A listing consumes the decoder's borrowed text before the next decode.
// Schema keys are fixed literals. Dynamic text with escapes or
// non-ASCII bytes still goes through LLVM's normal JSON/UTF-8 handling.
class InstructionWriter {
  llvm::raw_ostream &OS;
  bool First = true;

  void key(llvm::StringLiteral Key) {
    if (!First)
      OS << ',';
    First = false;
    OS << '"' << Key << "\":";
  }

public:
  explicit InstructionWriter(llvm::raw_ostream &OS) : OS(OS) {}

  void text(llvm::StringLiteral Key, llvm::StringRef Value) {
    key(Key);
    if (llvm::all_of(Value, [](char C) {
          return llvm::isPrint(C) && C != '"' && C != '\\';
        }))
      OS << '"' << Value << '"';
    else
      OS << llvm::json::Value(Value);
  }

  void address(llvm::StringLiteral Key, va_t Address) {
    key(Key);
    OS << '"';
    llvm::write_hex(OS, Address, llvm::HexPrintStyle::PrefixUpper);
    OS << '"';
  }

  void bytes(llvm::ArrayRef<uint8_t> Bytes) {
    key("bytes");
    llvm::SmallString<2 * sizeof(cs_insn::bytes)> Hex;
    llvm::toHex(Bytes, /*LowerCase=*/true, Hex);
    OS << '"' << Hex << '"';
  }

  void number(llvm::StringLiteral Key, int64_t Value) {
    key(Key);
    OS << Value;
  }

  void null(llvm::StringLiteral Key) {
    key(Key);
    OS << "null";
  }

  void operandBits(const cs_x86 &Operands) {
    key("operand_bits");
    OS << '[';
    for (unsigned I = 0; I < Operands.op_count; ++I) {
      if (I)
        OS << ',';
      OS << Operands.operands[I].size * 8;
    }
    OS << ']';
  }

  void references(const BinaryImage &Img, const InstructionFlow &Flow,
                  llvm::ArrayRef<InstructionRef> Recovered) {
    key("refs");
    OS << '[';
    bool FirstRef = true;
    auto Write = [&](const InstructionRef &Ref) {
      if (!FirstRef)
        OS << ',';
      FirstRef = false;
      OS << '{';
      InstructionWriter Item(OS);
      Item.text("kind", Ref.Kind);
      if (Ref.Bytes)
        Item.number("size", Ref.Bytes);
      Item.address("to", Ref.To);
      OS << '}';
    };
    // Recovered facts already include relocated slot targets.
    if (Recovered.empty())
      visitInstructionReferences(Img, Flow, Write);
    else
      llvm::for_each(Recovered, Write);
    OS << ']';
  }
};

// An IR occurrence retains its text while more instructions are decoded.
// It requests only the basic fields, without listing-specific detail.
struct InstructionObject {
  llvm::json::Object &Row;
  void address(llvm::StringLiteral Key, va_t Address) {
    Row[Key] = vaHex(Address);
  }
  void bytes(llvm::ArrayRef<uint8_t> Bytes) {
    Row["bytes"] = llvm::toHex(Bytes, /*LowerCase=*/true);
  }
  void text(llvm::StringLiteral Key, llvm::StringRef Text) {
    Row[Key] = Text.str();
  }
};

template <typename Output>
void emitInstructionText(Session &S, const DecodedInsn &DI,
                         llvm::ArrayRef<uint8_t> Bytes, Output &Row,
                         llvm::StringRef FlowKind = {}) {
  Row.address("addr", DI.Addr);
  Row.bytes(Bytes);
  const InstructionText Text = instructionText(DI.Raw, S.Img.Arch);
  if (DI.Raw && !S.OperandFormats.empty()) {
    const auto Display = displayOperands(S, S.Dec, DI, Text.Operands);
    if (Display != Text.Operands)
      Row.text("display_op_str", Display);
  }
  if (!FlowKind.empty())
    Row.text("flow", FlowKind);
  Row.text("mnemonic", Text.Mnemonic);
  Row.text("op_str", Text.Operands);
}

// Emit in json::Object's canonical field order. Recovered facts must take
// precedence before output, not by replacing a second, materialized row.
void writeNativeInstruction(llvm::raw_ostream &OS, Session &S,
                            const DecodedInsn &DI,
                            llvm::ArrayRef<uint8_t> Bytes, unsigned Options,
                            InstructionFlowScratch &Scratch,
                            const LowInstructionBoundary *Boundary = nullptr) {
  const auto *Registers =
      (Options & NEVERD_DISASM_STACK) ? &getTargetRegInfo(S.Img.Arch) : nullptr;
  const bool IncludeFlow = Options & NEVERD_DISASM_FLOW;
  const auto Flow = IncludeFlow || Registers
                        ? Scratch.summarize(S.Img, S.Dec, DI, Registers)
                        : InstructionFlow{};
  llvm::StringRef Kind = Flow.Kind;
  std::optional<va_t> Target;
  if (Flow.Target != InvalidVA)
    Target = Flow.Target;
  llvm::ArrayRef<InstructionRef> Recovered;
  if (IncludeFlow && Boundary) {
    // Use only facts from the same original encoding and instruction mode.
    const auto &Facts = S.FunctionReferences->Instructions;
    auto Ref = std::lower_bound(
        Facts.begin(), Facts.end(), DI.Addr,
        [](const auto &Fact, va_t Address) { return Fact.Address < Address; });
    for (; Ref != Facts.end() && Ref->Address == DI.Addr; ++Ref) {
      if (Ref->Size == Bytes.size() && Ref->Mode == Boundary->Mode) {
        Recovered = Ref->Refs;
        break;
      }
    }
    if (isDirectBranchHead(DI.Addr, *Boundary)) {
      Kind = hasLowInstructionControlFlag(
                 Boundary->ControlFlags, LowInstructionControlFlag::Conditional)
                 ? "cjump"
                 : "jump";
      Target = *Boundary->Immediate;
    }
  }
  OS << '{';
  InstructionWriter Row(OS);
  emitInstructionText(S, DI, Bytes, Row,
                      IncludeFlow ? Kind : llvm::StringRef());
  if ((Options & NEVERD_DISASM_OPERANDS) &&
      (S.Img.Arch == Arch::X86 || S.Img.Arch == Arch::X64) && DI.Raw &&
      DI.Raw->detail)
    Row.operandBits(DI.Raw->detail->x86);
  if (IncludeFlow && (!Recovered.empty() || !Flow.Refs.empty()))
    Row.references(S.Img, Flow, Recovered);
  Row.number("size", Bytes.size());
  if (Registers) {
    const char *Base =
        Flow.Stack.Base && Registers->GetRegName
            ? Registers->GetRegName(*Flow.Stack.Base, Registers->PointerSize)
            : nullptr;
    if (Flow.Stack.Unknown || (Flow.Stack.Base && !Base)) {
      Row.null("sp");
    } else {
      Row.number("sp", Flow.Stack.Delta);
      if (Base)
        Row.text("sp_base", llvm::StringRef(Base).lower());
    }
  }
  if (IncludeFlow && Target)
    Row.address("target", *Target);
  OS << '}';
}

const LowFunc *recoveredFunction(Session &S, va_t Entry) {
  if (!S.Loaded || S.Img.Arch == Arch::EVM || S.Img.Arch == Arch::SBF) {
    S.setError("function disassembly requires a loaded native image");
    return nullptr;
  }
  // A partial LowIR view can still have exact instruction boundaries.
  const bool Prepared = neverd_prepare_function_view(&S, Entry, "cfg");
  if (S.Processor && !Prepared)
    return nullptr;
  Entry = S.Img.ppc64GlobalEntry(Entry);
  const LowFunc *Function = S.findLowFunc(Entry);
  if (Prepared && !Function)
    S.setError(missingPipelineFunctionReason(
        S.PipeResult, Entry,
        "no recovered native function at " + vaHex(Entry)));
  return Function;
}

} // namespace

llvm::SmallVector<PhysicalInstruction, 32>
neverd::sdk::recoveredInstructions(const LowFunc &Function, va_t FirstAddress) {
  llvm::SmallVector<PhysicalInstruction, 32> Boundaries;
  for (const LowBlock &Block : Function.Blocks)
    for (const LowInstructionBoundary &Boundary : Block.InstructionBoundaries) {
      if (isSyntheticTailCall(Block, Boundary))
        continue;
      Boundary.forEachPhysicalInstruction([&](va_t Address, uint16_t Size) {
        if (Address >= FirstAddress)
          Boundaries.push_back({Address, &Boundary, Size});
      });
    }
  // Overlapping blocks can name the same physical start. Keep the first
  // boundary in CFG order, including its decode mode and execution unit.
  const auto ByAddress = [](const auto &A, const auto &B) {
    return A.Address < B.Address;
  };
  const auto NotIncreasing = [](const auto &A, const auto &B) {
    return A.Address >= B.Address;
  };
  if (std::adjacent_find(Boundaries.begin(), Boundaries.end(), NotIncreasing) !=
      Boundaries.end()) {
    llvm::stable_sort(Boundaries, ByAddress);
    Boundaries.erase(std::unique(Boundaries.begin(), Boundaries.end(),
                                 [](const auto &A, const auto &B) {
                                   return A.Address == B.Address;
                                 }),
                     Boundaries.end());
  }
  return Boundaries;
}

bool neverd::sdk::isDirectBranchHead(va_t Address,
                                     const LowInstructionBoundary &Boundary) {
  return Address == Boundary.Address &&
         Boundary.Control == LowInstructionControl::Branch &&
         Boundary.Immediate &&
         !hasLowInstructionControlFlag(Boundary.ControlFlags,
                                       LowInstructionControlFlag::Indirect);
}

const uint8_t *
neverd::sdk::decodeRecoveredInstruction(Session &S, va_t Address, uint16_t Size,
                                        InstructionMode Mode,
                                        DecodedInsn &Instruction) {
  const auto *Bytes = S.Img.readVA(Address, Size);
  if (!Bytes || !Size || !S.Dec.selectMode(S.Img, Address, Mode)) {
    S.setError("recovered instruction has no matching readable bytes or mode");
    return nullptr;
  }
  if (S.Dec.decodeOne(Bytes, Size, Address, Instruction) != Size) {
    S.setError("recovered instruction boundary disagrees with the decoder");
    return nullptr;
  }
  return Bytes;
}

namespace {
llvm::json::Object irOperand(const NdVar &Value,
                             const TargetRegInfo &Registers) {
  llvm::json::Object Row{{"offset", vaHex(Value.Offset)}, {"size", Value.Size}};
  switch (Value.Space) {
  case VnodeSpace::REG:
    Row["space"] = "register";
    if (Registers.GetRegName)
      if (const char *Name = Registers.GetRegName(Value.Offset, Value.Size))
        Row["name"] = std::string(Name);
    break;
  case VnodeSpace::TEMP:
    Row["space"] = "temporary";
    break;
  case VnodeSpace::CONST:
    Row["space"] = "constant";
    switch (Value.Provenance) {
    case ConstantAddressProvenance::Unknown:
      break;
    case ConstantAddressProvenance::Scalar:
      Row["provenance"] = "scalar";
      break;
    case ConstantAddressProvenance::AddressFragment:
      Row["provenance"] = "address_fragment";
      break;
    case ConstantAddressProvenance::Address:
      Row["provenance"] = "address";
      break;
    case ConstantAddressProvenance::DataAddress:
      Row["provenance"] = "data_address";
      break;
    case ConstantAddressProvenance::CodeAddress:
      Row["provenance"] = "code_address";
      break;
    }
    if (Value.AddressOwnerVA != InvalidVA)
      Row["owner_address"] = vaHex(Value.AddressOwnerVA);
    break;
  case VnodeSpace::RAM:
    Row["space"] = "ram";
    break;
  case VnodeSpace::STACK:
    Row["space"] = "stack";
    break;
  }
  return Row;
}

llvm::json::Object irOperation(const LowOp &Op,
                               const TargetRegInfo &Registers) {
  llvm::json::Array Inputs;
  for (const NdVar &Input : llvm::ArrayRef(Op.Inputs).take_front(Op.NumInputs))
    Inputs.push_back(irOperand(Input, Registers));
  llvm::json::Object Row{{"addr", vaHex(Op.Addr)},
                         {"sequence", Op.Seq},
                         {"opcode", ndOpName(Op.Opcode)},
                         {"inputs", std::move(Inputs)},
                         {"output", nullptr}};
  if (Op.Output.Size)
    Row["output"] = irOperand(Op.Output, Registers);
  if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs && Op.Inputs[0].isConst())
    Row["intrinsic"] =
        std::string(intrinsicName(static_cast<Intrinsic>(Op.Inputs[0].Offset)));
  if (Op.MemoryOrdering != NdMemoryOrdering::None)
    Row["ordering"] = memoryOrderingName(Op.MemoryOrdering);
  if (Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
    Row["address_space"] = memoryAddressSpaceName(Op.MemoryAddressSpace);
  if (Op.ConsumesX87Argument)
    Row["consumes_x87_argument"] = true;
  if (Op.X87ScratchSlots)
    Row["x87_scratch_slots"] = Op.X87ScratchSlots;
  if (Op.X87ImportArguments)
    Row["x87_import_arguments"] = Op.X87ImportArguments;
  return Row;
}

bool prepareFunctionReferences(Session &S, va_t Entry) {
  if (S.FunctionReferences && S.FunctionReferences->Entry == Entry &&
      S.FunctionReferences->Revision == S.FunctionListRevision)
    return true;
  const FunctionPage Page = functionPage(S, Entry, 1);
  Session::FunctionReferenceIndex Index{Entry, S.FunctionListRevision, {}};
  if (!Page.Functions.empty() && Page.Functions.front()->Entry == Entry) {
    if (!decodeFunctionReferences(
            S, Page,
            [&](size_t, va_t Address, llvm::StringRef,
                const InstructionFlow &Flow, unsigned Size,
                InstructionMode Mode) {
              Session::FunctionReferenceIndex::Instruction Row{
                  Address, Size, Mode, {}};
              visitInstructionReferences(
                  S.Img, Flow,
                  [&](const InstructionRef &Ref) { Row.Refs.push_back(Ref); });
              if (!Row.Refs.empty())
                Index.Instructions.push_back(std::move(Row));
            })) {
      S.setError("failed to initialize a decoder for function references");
      return false;
    }
    llvm::stable_sort(Index.Instructions, [](const auto &A, const auto &B) {
      return A.Address < B.Address;
    });
  }
  S.FunctionReferences = std::move(Index);
  return true;
}

} // namespace

// ===--------------------------------------------------------------------===//
// Disassembly (JSON array)
// ===--------------------------------------------------------------------===//

const char *neverd_disasm_json(neverd_session_t Sess, neverd_va_t Addr,
                               int MaxInsns) {
  return neverd_disasm_json_ex(Sess, Addr, MaxInsns, 0);
}

const char *neverd_disasm_json_ex(neverd_session_t Sess, neverd_va_t Addr,
                                  int MaxInsns, unsigned Options) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  S->clearError();
  if (!S->Loaded) {
    S->setError("no binary loaded");
    return dupStr(std::string("[]"));
  }

  if (S->Processor) {
    auto Result = processorDisassembly(*S, Addr, MaxInsns, Options);
    if (!Result) {
      S->setError(llvm::toString(Result.takeError()));
      return dupStr("[]");
    }
    return dupStr(jsonToString(*Result));
  }

  if (S->Img.Arch == Arch::EVM) {
    if (!S->ensurePipeline() || !S->PipeResult.EVM)
      return dupStr(std::string("[]"));
    llvm::json::Array EVMInstructions;
    int Count = 0;
    for (const auto &Instruction : S->PipeResult.EVM->Low.Instructions) {
      if (Instruction.PC < Addr)
        continue;
      if (MaxInsns > 0 && Count >= MaxInsns)
        break;
      llvm::json::Object Object;
      Object["addr"] = vaHex(Instruction.PC);
      Object["size"] = static_cast<int64_t>(Instruction.Encoding.size());
      Object["mnemonic"] = std::string(Instruction.Info.Name);
      const std::string Operands = evm::formatImmediate(Instruction);
      Object["op_str"] = Operands;
      const std::string Display =
          enumOperands(*S, Instruction.PC, Operands, [&](unsigned Index) {
            return evmImmediate(Instruction, Index);
          });
      if (Display != Operands)
        Object["display_op_str"] = Display;
      Object["decode_status"] =
          evm::opcodeDecodeStatusName(Instruction.DecodeStatus);
      Object["immediate_status"] =
          evm::immediateDecodeStatusName(Instruction.ImmediateStatus);
      Object["bytes"] = evmBytes(Instruction);
      EVMInstructions.push_back(std::move(Object));
      ++Count;
    }
    return dupStr(jsonToString(llvm::json::Value(std::move(EVMInstructions))));
  }

  if (S->Img.Arch == Arch::SBF) {
    if (!S->ensurePipeline() || !S->PipeResult.SBF)
      return dupStr(std::string("[]"));
    llvm::json::Array Instructions;
    int Count = 0;
    llvm::BitVector SelectedSlots;
    if (MaxInsns <= 0)
      for (const sbf::Function &Function : S->PipeResult.SBF->High.Functions)
        if (Function.Address == Addr) {
          SelectedSlots = functionSlots(*S->PipeResult.SBF, Function);
          break;
        }
    for (const auto &Instruction : S->PipeResult.SBF->Low.Instructions) {
      if (Instruction.Address < Addr || Instruction.IsContinuation)
        continue;
      if (!SelectedSlots.empty() && !SelectedSlots.test(Instruction.Slot))
        continue;
      if (MaxInsns > 0 && Count >= MaxInsns)
        break;
      llvm::json::Object Object;
      Object["addr"] = vaHex(Instruction.Address);
      Object["size"] =
          static_cast<int64_t>(Instruction.SlotWidth * sbf::kInstructionSize);
      Object["mnemonic"] =
          Instruction.Info ? Instruction.Info->Mnemonic.str() : ".byte";
      // The operands alone: the mnemonic has its own field. An invalid slot
      // keeps the rule it breaks.
      const std::string Operands =
          Instruction.isInvalid() ? sbf::formatInstruction(Instruction)
          : Instruction.Info ? sbf::formatOperands(Instruction)
                             : "0x" + llvm::utohexstr(Instruction.RawOpcode);
      Object["op_str"] = jsonSafeText(Operands);
      const std::string Display =
          enumOperands(*S, Instruction.Address, Operands, [&](unsigned Index) {
            return sbfImmediate(Instruction, Index);
          });
      if (Display != Operands)
        Object["display_op_str"] = jsonSafeText(Display);
      Object["bytes"] = sbfBytes(Instruction);
      Instructions.push_back(std::move(Object));
      ++Count;
    }
    return dupStr(jsonToString(llvm::json::Value(std::move(Instructions))));
  }

  if (!S->synchronizeFunctions())
    return dupStr(std::string("[]"));

  // Aliases use the first listed extent, including zero.
  const auto *Listed = S->listedFunctionAt(Addr);
  const uint64_t Span = Listed ? Listed->Size : 0;
  uint64_t Limit =
      MaxInsns > 0
          ? static_cast<uint64_t>(MaxInsns)
          : (Span > 0 ? Span
                      : ::neverd::sdk::
                            kNeverDCAPIDisasmNeverdDisasmJsonExLimitDefault);

  // A linear listing needs no later edits. Finish each row while the
  // decoder still owns its text, without building and sorting a JSON tree.
  std::string Buf;
  llvm::raw_string_ostream OS(Buf);
  OS.SetBuffered();
  InstructionFlowScratch Scratch;
  bool First = true;
  OS << '[';
  const bool ModeKnown = decodeNativeRange(
      S->Img, S->Dec, Addr, Span, Limit,
      [&](const DecodedInsn &DI, const uint8_t *Bytes, int Sz) {
        if (!First)
          OS << ',';
        First = false;
        writeNativeInstruction(OS, *S, DI, llvm::ArrayRef(Bytes, Sz), Options,
                               Scratch);
        return true;
      });
  OS << ']';
  OS.flush();
  if (!ModeKnown)
    S->setError("unknown or conflicting instruction mode at address");

  return dupStr(Buf);
}

// ===--------------------------------------------------------------------===//
// Direct references (JSON object)
// ===--------------------------------------------------------------------===//

const char *neverd_function_disasm_json(neverd_session_t Sess,
                                        neverd_va_t Entry,
                                        neverd_va_t FirstAddress, int MaxInsns,
                                        unsigned Options) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  S->clearError();
  if (S->Processor) {
    auto Result = processorDisassembly(
        *S, FirstAddress, std::clamp(MaxInsns, 1, kMaxFunctionDisasmPage),
        Options, Entry);
    if (!Result) {
      S->setError(llvm::toString(Result.takeError()));
      return nullptr;
    }
    return dupStr(jsonToString(*Result));
  }
  const LowFunc *Function = recoveredFunction(*S, Entry);
  if (!Function)
    return nullptr;
  if ((Options & NEVERD_DISASM_FLOW) &&
      !prepareFunctionReferences(*S, Function->Entry))
    return nullptr;
  const auto Boundaries = recoveredInstructions(*Function, FirstAddress);
  const size_t Limit = std::clamp(MaxInsns, 1, kMaxFunctionDisasmPage);
  std::string Buf;
  llvm::raw_string_ostream OS(Buf);
  OS.SetBuffered();
  OS << "{\"instructions\":[";
  InstructionFlowScratch Scratch;
  auto At = Boundaries.begin();
  for (size_t Count = 0; At != Boundaries.end() && Count < Limit;
       ++At, ++Count) {
    const auto &Boundary = *At->Owner;
    const va_t Address = At->Address;
    const uint16_t Size = At->Size;
    DecodedInsn DI;
    const auto *Bytes =
        decodeRecoveredInstruction(*S, Address, Size, Boundary.Mode, DI);
    if (!Bytes) {
      OS.flush();
      return nullptr;
    }
    if (Count)
      OS << ',';
    writeNativeInstruction(OS, *S, DI, llvm::ArrayRef(Bytes, Size), Options,
                           Scratch, &Boundary);
  }
  OS << "],\"lift_complete\":"
     << (Function->hasCompleteInstructionLift() ? "true" : "false")
     << ",\"next_address\":";
  if (At == Boundaries.end())
    OS << "null";
  else
    OS << '"' << vaHex(At->Address) << '"';
  OS << '}';
  OS.flush();
  S->clearError();
  return dupStr(Buf);
}

const char *neverd_instruction_ir_json(neverd_session_t Sess, neverd_va_t Entry,
                                       neverd_va_t Address) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  S->clearError();
  const LowFunc *Function = recoveredFunction(*S, Entry);
  if (!Function)
    return nullptr;
  if (llvm::is_contained(Function->UnsupportedInstructionAddresses, Address)) {
    S->setError("unsupported instruction at " + vaHex(Address));
    return nullptr;
  }
  if (llvm::is_contained(Function->DecodeFailureAddresses, Address)) {
    S->setError("instruction decode failed at " + vaHex(Address));
    return nullptr;
  }

  const auto &Registers = getTargetRegInfo(S->Img.Arch);
  llvm::json::Array Occurrences;
  for (const LowBlock &Block : Function->Blocks) {
    if (Address < Block.StartAddr || Address >= Block.EndAddr)
      continue;
    if (S->Processor) {
      if (!S->Processor->Instructions.contains(Address))
        continue;
      auto Listing = processorDisassembly(*S, Address, 1, 0);
      if (!Listing) {
        S->setError(llvm::toString(Listing.takeError()));
        return nullptr;
      }
      auto &Row = *Listing->getAsArray()->front().getAsObject();
      Row["block"] = Block.Id;
      Row["mode"] = S->LoadedChoice.Processor;
      Row["unit_address"] = vaHex(Address);
      Row["unit_size"] = S->Processor->Instructions.at(Address).Size;
      llvm::json::Array Operations;
      for (const auto &Op : Block.Ops)
        if (Op.Addr == Address)
          Operations.push_back(irOperation(Op, Registers));
      Row["operations"] = std::move(Operations);
      Occurrences.push_back(std::move(Row));
      continue;
    }
    // Physical ranges can overlap between blocks. Within a block, execution
    // unit boundaries are ordered and contiguous.
    const auto &Units = Block.InstructionBoundaries;
    const auto End = std::upper_bound(
        Units.begin(), Units.end(), Address,
        [](va_t PC, const auto &Unit) { return PC < Unit.Address; });
    if (End == Units.begin())
      continue;
    const auto &Unit = *std::prev(End);
    uint16_t Size = 0;
    Unit.forEachPhysicalInstruction([&](va_t Start, uint16_t Bytes) {
      if (Start == Address)
        Size = Bytes;
    });
    if (!Size || isSyntheticTailCall(Block, Unit))
      continue;
    auto Ops = checkedInstructionOperations(Block, Unit);
    if (!Ops) {
      S->setError("inconsistent LowIR operation ownership at " +
                  vaHex(Address));
      return nullptr;
    }
    DecodedInsn DI;
    const auto *Bytes =
        decodeRecoveredInstruction(*S, Address, Size, Unit.Mode, DI);
    if (!Bytes)
      return nullptr;
    llvm::json::Object Row;
    InstructionObject Fields{Row};
    emitInstructionText(*S, DI, llvm::ArrayRef(Bytes, Size), Fields);
    Row["size"] = Size;
    Row["block"] = Block.Id;
    Row["mode"] = getInstructionModeName(Unit.Mode);
    Row["unit_address"] = vaHex(Unit.Address);
    Row["unit_size"] = Unit.Size;
    if (const auto &Slot = Unit.DelaySlot)
      Row["delay_slot"] =
          llvm::json::Object{{"addr", vaHex(Unit.Address + Slot->Offset)},
                             {"size", Slot->Size},
                             {"first_op", Slot->FirstOp},
                             {"op_count", Slot->OpCount}};
    llvm::json::Array Operations;
    for (const LowOp &Op : *Ops)
      Operations.push_back(irOperation(Op, Registers));
    Row["operations"] = std::move(Operations);
    Occurrences.push_back(std::move(Row));
  }
  if (Occurrences.empty()) {
    S->setError("no recovered instruction starts at " + vaHex(Address) +
                " in function " + vaHex(Function->Entry));
    return nullptr;
  }
  S->clearError();
  return dupStr(jsonToString(llvm::json::Object{
      {"schema_version", 1},
      {"function", vaHex(Function->Entry)},
      {"address", vaHex(Address)},
      {"architecture",
       S->Processor ? S->LoadedChoice.Processor : getArchName(S->Img.Arch)},
      {"analysis_only", Function->AnalysisOnly},
      {"lift_complete", Function->hasCompleteInstructionLift()},
      {"occurrences", std::move(Occurrences)}}));
}

const char *neverd_code_refs_json(neverd_session_t Sess, neverd_va_t FirstEntry,
                                  int MaxFunctions) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  S->clearError();
  if (!S->Loaded) {
    S->setError("no binary loaded");
    return nullptr;
  }
  if (S->Img.Arch == Arch::EVM || S->Img.Arch == Arch::SBF) {
    S->setError("direct references are only published for native images");
    return nullptr;
  }
  if (!S->synchronizeFunctions())
    return nullptr;
  const FunctionPage Page = functionPage(*S, FirstEntry, MaxFunctions);
  struct Ref {
    va_t From, To;
    llvm::StringRef Kind;
    unsigned Bytes = 0;
  };
  // Each function's references, merged in entry order.
  std::vector<std::vector<Ref>> Slots(Page.Functions.size());
  if (S->Processor) {
    for (size_t I = 0; I < Page.Functions.size(); ++I) {
      if (!prepareProcessorView(*S, Page.Functions[I]->Entry, "cfg"))
        return nullptr;
      for (const auto &[PC, Row] : S->Processor->Instructions)
        if (Row.Target)
          Slots[I].push_back({PC, *Row.Target, Row.Flow});
    }
  }
  const bool Decoded =
      S->Processor ||
      decodeFunctionReferences(
          *S, Page,
          [&](size_t Index, va_t Address, llvm::StringRef,
              const InstructionFlow &Flow, unsigned, InstructionMode) {
            auto &Out = Slots[Index];
            if (Flow.Target != InvalidVA && !Flow.Kind.empty() &&
                Flow.Kind != UnliftedFlow)
              Out.push_back({Address, Flow.Target, Flow.Kind});
            visitInstructionReferences(
                S->Img, Flow, [&](const InstructionRef &R) {
                  Out.push_back({Address, R.To, R.Kind, R.Bytes});
                });
          });
  if (!Decoded) {
    S->setError("failed to initialize a decoder for the image");
    return nullptr;
  }
  llvm::json::Array Refs;
  for (const auto &Slot : Slots)
    for (const Ref &R : Slot) {
      llvm::json::Array Row{vaHex(R.From), vaHex(R.To), R.Kind.str()};
      if (R.Bytes)
        Row.push_back(static_cast<int64_t>(R.Bytes));
      Refs.push_back(std::move(Row));
    }
  llvm::json::Object Result;
  Result["refs"] = std::move(Refs);
  Result["next_entry"] =
      Page.NextEntry ? llvm::json::Value(vaHex(*Page.NextEntry)) : nullptr;
  Result["function_count"] = static_cast<int64_t>(S->Functions.size());
  return dupStr(jsonToString(llvm::json::Value(std::move(Result))));
}

const char *neverd_pointer_refs_json(neverd_session_t Sess,
                                     neverd_va_t FirstSlot, int MaxSlots) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  S->clearError();
  if (!S->Loaded) {
    S->setError("no binary loaded");
    return nullptr;
  }
  const size_t Limit =
      static_cast<size_t>(std::clamp(MaxSlots, 1, kMaxDataSlotsPerQuery));
  // Both slot sets are ordered; walk them as one ascending sequence.
  const auto &Code = S->Img.CodePtrRelocSlots;
  const auto &Data = S->Img.DataPtrRelocSlots;
  auto CodeIt = Code.lower_bound(FirstSlot);
  auto DataIt = Data.lower_bound(FirstSlot);
  llvm::json::Array Refs;
  size_t Visited = 0;
  std::optional<va_t> Next;
  while (CodeIt != Code.end() || DataIt != Data.end()) {
    va_t Slot = 0;
    if (DataIt == Data.end() || (CodeIt != Code.end() && *CodeIt <= *DataIt)) {
      Slot = *CodeIt++;
      if (DataIt != Data.end() && *DataIt == Slot)
        ++DataIt;
    } else {
      Slot = *DataIt++;
    }
    if (Visited == Limit) {
      Next = Slot;
      break;
    }
    ++Visited;
    if (const auto Target = relocatedPointer(S->Img, Slot))
      Refs.push_back(llvm::json::Array{vaHex(Slot), vaHex(*Target), "offset"});
  }
  llvm::json::Object Result;
  Result["refs"] = std::move(Refs);
  Result["next_slot"] = Next ? llvm::json::Value(vaHex(*Next)) : nullptr;
  return dupStr(jsonToString(llvm::json::Value(std::move(Result))));
}

const char *neverd_candidate_pointer_refs_json(neverd_session_t Sess,
                                               neverd_va_t FirstSlot,
                                               int MaxSlots) {
  auto *S = toSession(Sess);
  if (!S)
    return nullptr;
  S->clearError();
  if (!S->Loaded) {
    S->setError("no binary loaded");
    return nullptr;
  }
  const auto &Table = candidateTablePointers(*S);
  auto It = Table.lower_bound(FirstSlot);
  llvm::json::Array Refs;
  const size_t Limit = std::clamp(MaxSlots, 1, kMaxDataSlotsPerQuery);
  for (; It != Table.end() && Refs.size() < Limit; ++It)
    Refs.push_back(llvm::json::Array{vaHex(It->first), vaHex(It->second),
                                     "candidate_offset"});
  llvm::json::Object Page{{"refs", std::move(Refs)}};
  Page["next_slot"] =
      It != Table.end() ? llvm::json::Value(vaHex(It->first)) : nullptr;
  return dupStr(jsonToString(llvm::json::Value(std::move(Page))));
}

int neverd_pointer_at(neverd_session_t Sess, neverd_va_t Address,
                      neverd_va_t *Slot, neverd_va_t *Target) {
  auto *S = toSession(Sess);
  if (!S || !S->Loaded)
    return 0;
  const va_t Size = S->Img.getPointerSize();
  // The nearest slot that starts at or before Address in either set.
  std::optional<va_t> Found;
  for (const auto *Slots :
       {&S->Img.CodePtrRelocSlots, &S->Img.DataPtrRelocSlots}) {
    auto It = Slots->upper_bound(Address);
    if (It != Slots->begin() && Address - *std::prev(It) < Size &&
        (!Found || *std::prev(It) > *Found))
      Found = *std::prev(It);
  }
  if (!Found)
    return 0;
  const auto Pointer = relocatedPointer(S->Img, *Found);
  if (!Pointer)
    return 0;
  if (Slot)
    *Slot = *Found;
  if (Target)
    *Target = *Pointer;
  return 1;
}

// ===--------------------------------------------------------------------===//
// Disassembly (annotated text)
// ===--------------------------------------------------------------------===//

const char *neverd_disasm_text(neverd_session_t Sess,
                               const char *FuncNameOrAddr, int Annotate) {
  auto *S = static_cast<Session *>(Sess);
  if (!S || !S->Loaded)
    return nullptr;

  if (S->Img.Arch == Arch::EVM) {
    if (!S->ensurePipeline() || !S->PipeResult.EVM)
      return nullptr;
    std::string Buffer;
    llvm::raw_string_ostream OS(Buffer);
    OS << "; " << kEVMEntrySymbolName << " (0x"
       << llvm::utohexstr(evm::kEntryPC) << ", " << S->Img.Raw.size()
       << " bytes)\n";
    for (const auto &Instruction : S->PipeResult.EVM->Low.Instructions) {
      OS << "  0x" << llvm::utohexstr(Instruction.PC) << "  ";
      const std::string Bytes = evmBytes(Instruction);
      OS << Bytes;
      if (Bytes.size() < kShortInstructionByteColumnWidth)
        OS.indent(kShortInstructionByteColumnWidth - Bytes.size());
      OS << " " << Instruction.Info.Name;
      const std::string Immediate = evm::formatImmediate(Instruction);
      if (!Immediate.empty())
        OS << " " << Immediate;
      const std::string Annotation = evm::formatDecodeAnnotation(Instruction);
      if (!Annotation.empty())
        OS << " ; " << Annotation;
      OS << "\n";
    }
    return dupStr(Buffer);
  }

  if (S->Img.Arch == Arch::SBF) {
    if (!S->ensurePipeline() || !S->PipeResult.SBF)
      return nullptr;
    std::string Buffer;
    llvm::raw_string_ostream OS(Buffer);
    const auto &Program = *S->PipeResult.SBF;
    const llvm::StringRef Identifier = FuncNameOrAddr ? FuncNameOrAddr : "";
    const sbf::Function *Function = sbf::findFunction(Program, Identifier);
    if (!Function) {
      S->setError("SBF function not found: " + Identifier.str());
      return nullptr;
    }
    const llvm::BitVector SelectedSlots = functionSlots(Program, *Function);
    OS << "; " << Function->Name << " (0x" << llvm::utohexstr(Function->Address)
       << ", " << SelectedSlots.count() * sbf::kInstructionSize << " bytes, "
       << sbf::versionDisplayName(Program.Low.TheVersion) << ")\n";
    for (const auto &Instruction : Program.Low.Instructions) {
      if (Instruction.IsContinuation || !SelectedSlots.test(Instruction.Slot))
        continue;
      OS << "  0x" << llvm::utohexstr(Instruction.Address) << "  ";
      const std::string Bytes = sbfBytes(Instruction);
      OS << Bytes;
      if (Bytes.size() < kShortInstructionByteColumnWidth)
        OS.indent(kShortInstructionByteColumnWidth - Bytes.size());
      OS << " " << sbf::formatInstruction(Instruction) << "\n";
    }
    return dupStr(Buffer);
  }

  if (!S->synchronizeFunctions())
    return nullptr;

  std::optional<FuncInfo> Function;
  const Symbol *Sym = nullptr;
  std::string FN(FuncNameOrAddr ? FuncNameOrAddr : "");
  if (FN.size() > 2 && (FN.substr(0, 2) == "0x" || FN.substr(0, 2) == "0X")) {
    llvm::StringRef Ref(FN);
    Ref = Ref.drop_front(2);
    va_t Addr = 0;
    if (!Ref.getAsInteger(16, Addr)) {
      for (const auto &F : S->Functions) {
        if (F.Entry == Addr) {
          Function = F;
          break;
        }
      }
      if (!Function)
        Sym = S->Img.findSymbolAt(Addr);
      // The list may hold only what loading found: code at an address no
      // function or symbol starts is still disassembled from there, as
      // decompilation of that address is.
      if (!Function && !Sym && S->Img.isCodeAddress(Addr))
        Function = FuncInfo{Addr, 0, "sub_" + llvm::utohexstr(Addr)};
    }
  } else {
    const auto Index = S->functionIndexNamed(FN);
    if (Index && S->Functions[*Index].Name == FN)
      Function = S->Functions[*Index];
    // A loader symbol still shows its original text after a user rename.
    // With neither exact spelling, share export and C-name alias lookup.
    else if (!(Sym = S->Img.findSymbol(FN)) && Index)
      Function = S->Functions[*Index];
    neverd_va_t KernelEntry = 0;
    if (!Function && !Sym && !FN.empty() &&
        nd_find_kernel_text_entry(Sess, FN.c_str(), &KernelEntry))
      Function = FuncInfo{KernelEntry, 0, FN};
    // A named PE export can point at a leaf with no unwind or symbol
    // metadata. Admit only an unambiguous, executable function entry.
    if (!Function && !Sym && !FN.empty() && S->Img.isCOFF()) {
      std::optional<va_t> Entry;
      for (const Export &Export : S->Img.Exports) {
        if (Export.Name != FN ||
            !S->Img.isFunctionEntryCandidateAt(Export.Addr))
          continue;
        if (Entry && *Entry != Export.Addr)
          return nullptr;
        Entry = Export.Addr;
      }
      if (Entry)
        Function = FuncInfo{*Entry, 0, FN};
    }
  }
  if (!Function) {
    if (!Sym)
      return nullptr;
    Function = FuncInfo{Sym->Addr, Sym->Size, Sym->Name};
  }

  if (S->Processor) {
    auto Listing = processorDisassemblyText(*S, Function->Entry);
    if (!Listing) {
      S->setError(llvm::toString(Listing.takeError()));
      return nullptr;
    }
    return dupStr(*Listing);
  }

  const Segment *Seg = nullptr;
  for (const auto &Sg : S->Img.Segments)
    if (Sg.contains(Function->Entry)) {
      Seg = &Sg;
      break;
    }
  if (!Seg)
    return nullptr;

  if (!S->Dec.init(S->Img))
    return nullptr;

  // The header states the extent the function list shows, not a missing or
  // coalesced symbol size.
  const uint64_t ShownSize = S->listedFunctionDisplaySize(Function->Entry);
  const uint64_t HeaderSize = ShownSize ? ShownSize : Function->Size;
  std::string Buf;
  llvm::raw_string_ostream OS(Buf);
  OS << "; " << Function->Name << " (0x" << llvm::utohexstr(Function->Entry)
     << ", " << HeaderSize << " bytes)\n";

  va_t Addr = Function->Entry;
  std::optional<InstructionMode> PathMode = S->Img.instructionModeAt(Addr);
  uint64_t Span = HeaderSize > 0 ? HeaderSize : 0x100;
  while (Addr >= Function->Entry && Addr - Function->Entry < Span &&
         Seg->contains(Addr)) {
    uint64_t Off64 = Addr - Seg->VA;
    // contains() only checks the VA span (Seg->Size), which can exceed the
    // materialized bytes; guard so Remain does not underflow into a huge
    // length.
    if (Off64 >= Seg->Data.size())
      break;
    size_t Off = static_cast<size_t>(Off64);
    const uint8_t *Bytes = Seg->Data.data() + Off;
    size_t Remain = static_cast<size_t>(std::min<uint64_t>(
        Seg->Size - Off64,
        std::min<uint64_t>(Seg->Data.size() - Off,
                           Span - (Addr - Function->Entry))));
    if (!S->Dec.selectMode(S->Img, Addr, PathMode)) {
      S->setError("unknown or conflicting instruction mode at address");
      break;
    }
    PathMode = S->Dec.currentMode();
    DecodedInsn Insn;
    int Sz = S->Dec.decodeOne(Bytes, Remain, Addr, Insn);
    if (Sz <= 0)
      break;
    if (S->Img.Arch == Arch::ARM &&
        S->Img.instructionModeAt(Addr + Sz - 1, S->Dec.currentMode()) !=
            S->Dec.currentMode())
      break;
    OS << "  0x" << llvm::utohexstr(Addr) << "  ";
    for (int I = 0; I < Sz && I < 8; ++I)
      OS << llvm::format("%02x ", Bytes[I]);
    for (int I = Sz; I < 8; ++I)
      OS << "   ";
    const InstructionText Text = instructionText(Insn.Raw, S->Img.Arch);
    OS << " " << Text.Mnemonic;
    if (!Text.Operands.empty()) {
      OS << "\t";
      if (S->OperandFormats.empty())
        OS << Text.Operands;
      else
        OS << displayOperands(*S, S->Dec, Insn, Text.Operands);
    }

    if (Annotate && !Text.Operands.empty()) {
      const llvm::StringRef OpStr = Text.Operands;
      auto HexPos = OpStr.find("0x");
      if (HexPos != std::string::npos) {
        size_t HexBegin = HexPos + 2;
        size_t HexEnd = HexBegin;
        while (HexEnd < OpStr.size() &&
               std::isxdigit(static_cast<unsigned char>(OpStr[HexEnd])))
          ++HexEnd;
        va_t OpAddr = 0;
        llvm::StringRef HexDigits(OpStr.data() + HexBegin, HexEnd - HexBegin);
        if (HexDigits.empty() || HexDigits.getAsInteger(16, OpAddr))
          OpAddr = 0;
        if (OpAddr > 0 && OpAddr != Addr) {
          const char *Ref = neverd_resolve_addr(Sess, OpAddr);
          if (Ref) {
            auto Parsed = llvm::json::parse(Ref);
            if (Parsed) {
              if (auto *RObj = Parsed->getAsObject()) {
                auto Type = RObj->getString("type").value_or("");
                if (Type == "function")
                  OS << " ; " << RObj->getString("name").value_or("");
                else if (Type == "import")
                  OS << " ; [import] " << RObj->getString("name").value_or("");
                else if (Type == "export")
                  OS << " ; [export] " << RObj->getString("name").value_or("");
                else if (Type == "string")
                  OS << " ; \"" << RObj->getString("value").value_or("")
                     << "\"";
              }
            }
            neverd_free_string(Ref);
          }
        }
      }
    }
    OS << "\n";
    if (static_cast<uint64_t>(Sz) > InvalidVA - Addr)
      break;
    Addr += Sz;
  }
  return dupStr(Buf);
}
