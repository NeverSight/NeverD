//===- LinuxKernelWarnings.cpp - Checked guest WARN sites ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "LinuxKernelWarnings.h"

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"
#include "LinuxKernelReader.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
namespace j = llvm::json;
using namespace limits::emulation;

// include/asm-generic/bug.h. Deliberately require verbose records and
// TAINT_WARN. In the older form __warn_printk emits the diagnostic and the
// following trap identifies it. The newer x86 static call carries the entry.
constexpr uint16_t Warn = (9 << 8) | 1, Once = 2, Done = 4, NoCutHere = 8,
                   Args = 16;
constexpr uint32_t WarnBit = 1 << 9;

llvm::Error literal(ExecutionBackend &CPU, KernelServices &Services,
                    const KernelLayout &Layout, uint64_t Address,
                    llvm::StringRef Text) {
  auto *R = Layout.range(Address);
  if (!R || R->CodeSize || Text.size() + 1 > R->Size - (Address - R->Guest))
    return failure("kernel warning literal outside module data");
  auto Writable = CPU.canAccess(Address, Text.size() + 1, Write);
  if (!Writable)
    return Writable.takeError();
  if (*Writable)
    return failure("writable kernel warning literal");
  auto Actual = Services.string(CPU, Address, Text.size() + 1);
  if (!Actual)
    return Actual.takeError();
  if (*Actual != Text)
    return failure("kernel warning literal mismatch");
  return llvm::Error::success();
}

llvm::Expected<uint64_t> returnAddress(ExecutionBackend &CPU,
                                       const IntegerABIInfo &Info,
                                       uint64_t &Transferred) {
  if (Info.Architecture == GuestArchitecture::AArch64)
    return CPU.reg(AArch64Register::X30);
  auto SP = CPU.readRegister(Info.StackPointer);
  if (!SP)
    return SP.takeError();
  return readKernelPointer(CPU, (*SP)[0], Transferred,
                           "warning return address");
}

llvm::Expected<uint64_t> argument(ExecutionBackend &CPU,
                                  const IntegerABIInfo &Info,
                                  uint64_t &Transferred) {
  // The variadic printk wrapper is stack-only on i386, even with regparm.
  if (Info.Architecture == GuestArchitecture::X86) {
    auto SP = CPU.readRegister(Info.StackPointer);
    if (!SP)
      return SP.takeError();
    if ((*SP)[0] > UINT32_MAX - 7)
      return failure("invalid i386 warning stack");
    return readKernelPointer(CPU, (*SP)[0] + 4, Transferred, "warning format");
  }
  auto A = CPU.readRegister(Info.Arguments[0]);
  if (!A)
    return A.takeError();
  return (*A)[0];
}

// Verify the original *direct* call. A matching stack word, gate address,
// or UD2/BRK byte sequence in another function is never sufficient.
llvm::Error checkInstructions(ExecutionBackend &CPU, KernelServices &Services,
                              const KernelLayout &Layout, uint64_t PC,
                              bool WithFormat, uint64_t Target) {
  auto &Bytes = Services.Transferred;
  if (CPU.architecture() == GuestArchitecture::AArch64) {
    if (PC < 4 || PC % 4 || !Layout.executable(PC - 4, 8))
      return failure("invalid arm64 warning location");
    auto Call = readKernelWord<uint32_t>(CPU, PC - 4, Bytes, "warning call");
    if (!Call)
      return Call.takeError();
    auto Trap = readKernelWord<uint32_t>(CPU, PC, Bytes, "warning trap");
    if (!Trap)
      return Trap.takeError();
    if ((*Call >> 26) != 0x25 ||
        PC - 4 + llvm::SignExtend64<28>(uint64_t(*Call) << 2) != Target ||
        *Trap != 0xd4210000) // brk #BUG_BRK_IMM
      return failure("arm64 warning BL/BRK mismatch");
    return llvm::Error::success();
  }
  uint64_t Call = WithFormat ? PC : PC - 5;
  if (PC < 5 || !Layout.executable(Call, WithFormat ? 5 : 7))
    return failure("invalid x86 warning location");
  auto Op = readKernelWord<uint8_t>(CPU, Call, Bytes, "warning call");
  if (!Op)
    return Op.takeError();
  auto Delta =
      readKernelWord<int32_t>(CPU, Call + 1, Bytes, "warning displacement");
  if (!Delta)
    return Delta.takeError();
  if (*Op != 0xe8 || Call + 5 + *Delta != Target)
    return failure("x86 warning CALL mismatch");
  if (!WithFormat) {
    auto Trap = readKernelWord<uint16_t>(CPU, PC, Bytes, "warning trap");
    if (!Trap)
      return Trap.takeError();
    if (*Trap != 0x0b0f)
      return failure("x86 warning UD2 mismatch");
  }
  return llvm::Error::success();
}
} // namespace

llvm::Expected<KernelWarnings> KernelWarnings::decode(const j::Value &Input,
                                                      GuestArchitecture ISA) {
  const auto *O = Input.getAsObject();
  if (!O)
    return failure("expected a kernel_warnings object");
  if (auto E = keys(*O, {"layout", "panic_on_warn", "sites"}))
    return std::move(E);
  KernelWarnings W;
  auto Layout = O->getString("layout");
  W.Absolute = Layout == "absolute";
  W.WithFormat = Layout == "relative-format";
  if (Layout != "relative" && !(W.Absolute && ISA == GuestArchitecture::X86) &&
      !(W.WithFormat && ISA == GuestArchitecture::X64))
    return failure("unsupported kernel_warnings layout for architecture");
  auto Panic = O->getBoolean("panic_on_warn");
  if (!Panic)
    return failure("kernel_warnings requires boolean panic_on_warn");
  W.Panic = *Panic;
  const auto *List = O->getArray("sites");
  if (!List || List->empty() || List->size() > 64)
    return failure("kernel_warnings requires 1 to 64 sites");
  for (const auto &V : *List) {
    const auto *S = V.getAsObject();
    if (!S)
      return failure("expected a kernel warning site");
    if (auto E = keys(*S, {"offset", "file", "line", "message"}))
      return std::move(E);
    auto Offset = number(S->get("offset"), "warning offset");
    if (!Offset)
      return Offset.takeError();
    auto Line = number(S->get("line"), "warning line");
    if (!Line)
      return Line.takeError();
    auto File = S->getString("file"), Message = S->getString("message");
    if (*Offset > UINT32_MAX || *Offset % W.stride() || !*Line ||
        *Line > UINT16_MAX || !File || !Message || File->empty() ||
        Message->empty() || File->size() > kLinuxKernelMaxLogBytes ||
        Message->size() > kLinuxKernelMaxLogBytes || File->contains('\0') ||
        Message->contains('\0') || Message->contains('%'))
      return failure("invalid kernel warning site or nonliteral message");
    if (llvm::any_of(W.Sites,
                     [&](const Site &I) { return I.Offset == *Offset; }))
      return failure("duplicate kernel warning site");
    W.Sites.push_back(
        {File->str(), Message->str(), uint32_t(*Offset), uint16_t(*Line)});
  }
  return W;
}

llvm::StringRef KernelWarnings::importName() const {
  return WithFormat ? "__SCT__WARN_trap" : "__warn_printk";
}

bool KernelWarnings::handles(llvm::StringRef Name) const {
  return Name == importName();
}

llvm::Error KernelWarnings::bind(const modules::ModuleImage &Module,
                                 const KernelLayout &Layout,
                                 KernelServices &Services,
                                 ExecutionBackend &CPU) {
  const auto *Table = Module.image().getSectionByName("__bug_table");
  if (!Table || Table->isExecutable() || !Table->isWritable() ||
      !Table->FileSz || Table->FileSz != Table->Size || Table->Size % stride())
    return failure("kernel_warnings requires a writable verbose __bug_table");
  auto R = llvm::find_if(Layout.Ranges, [&](const ImageRange &Range) {
    return !Range.CodeSize && Range.Original == Table->VA &&
           Range.Size == Table->Size;
  });
  if (R == Layout.Ranges.end())
    return failure("unmapped kernel __bug_table");
  for (const auto &[Address, Gate] : Layout.Imports)
    if (handles(Gate.Name))
      Target = Address;
  if (!Target)
    return failure("missing module warning import " + importName());
  for (auto &I : Sites) {
    if (I.Offset > R->Size - stride())
      return failure("warning site outside __bug_table");
    I.Address = R->Guest + I.Offset;
    if (auto E = validate(CPU, Services, Layout, I, true))
      return E;
    if (llvm::any_of(Sites, [&](const Site &Other) {
          return &I != &Other && Other.PC == I.PC;
        }))
      return failure("ambiguous kernel warning PC");
  }
  return llvm::Error::success();
}

llvm::Error KernelWarnings::validate(ExecutionBackend &CPU,
                                     KernelServices &Services,
                                     const KernelLayout &Layout, Site &I,
                                     bool Initial) {
  // Each s32 displacement is relative to its own field. Re-read the
  // writable record at dispatch, including the state of BUGFLAG_DONE.
  auto &Bytes = Services.Transferred;
  auto Pointer = [&](uint64_t Field, uint64_t &Value) -> llvm::Error {
    auto D = readKernelWord<uint32_t>(CPU, Field, Bytes, "__bug_table address");
    if (!D)
      return D.takeError();
    uint64_t A = Absolute ? uint64_t(*D) : Field + int32_t(*D);
    if (!Initial && Value != A)
      return failure("changed kernel __bug_table address");
    Value = A;
    return llvm::Error::success();
  };
  if (auto E = Pointer(I.Address, I.PC))
    return E;
  if (WithFormat)
    if (auto E = Pointer(I.Address + 4, I.Format))
      return E;
  if (auto E = Pointer(I.Address + stride() - 8, I.Source))
    return E;
  auto Tail = readKernelWord<uint32_t>(CPU, I.Address + stride() - 4, Bytes,
                                       "__bug_table line and flags");
  if (!Tail)
    return Tail.takeError();
  const uint16_t Flags = WithFormat
                             ? (Warn | Once | Args | (I.Reported ? Done : 0))
                             : (Warn | NoCutHere);
  if (uint16_t(*Tail) != I.Line || (*Tail >> 16) != Flags)
    return failure("kernel warning line or flags mismatch");
  if (auto E =
          checkInstructions(CPU, Services, Layout, I.PC, WithFormat, Target))
    return E;
  if (auto E = literal(CPU, Services, Layout, I.Source, I.File))
    return E;
  if (WithFormat)
    return literal(CPU, Services, Layout, I.Format, I.Message);
  return llvm::Error::success();
}

llvm::Error KernelWarnings::enter(ExecutionBackend &CPU, const IntegerABI &ABI,
                                  KernelServices &Services,
                                  const KernelLayout &Layout, uint64_t Gate) {
  if (Pending || Gate != Target)
    return failure("unexpected module warning gate");
  auto Return = returnAddress(CPU, ABI.info(), Services.Transferred);
  if (!Return)
    return Return.takeError();
  auto A = argument(CPU, ABI.info(), Services.Transferred);
  if (!A)
    return A.takeError();
  for (size_t Index = 0; Index < Sites.size(); ++Index) {
    auto &I = Sites[Index];
    if (*Return != I.PC + (WithFormat ? 5 : 0))
      continue;
    if (auto E = validate(CPU, Services, Layout, I, false))
      return E;
    if (WithFormat) {
      if (*A != I.Address)
        return failure("kernel warning argument does not name its entry");
      return record(CPU, Services, I);
    }
    if (auto E = literal(CPU, Services, Layout, *A, I.Message))
      return E;
    // RET must execute through the ordinary gate. The trap is charged
    // separately and may be delayed by a watchpoint or a quantum.
    Pending = Index;
    return llvm::Error::success();
  }
  return failure("unregistered module warning call");
}

std::optional<uint64_t> KernelWarnings::pendingInstruction() const {
  if (!Pending)
    return std::nullopt;
  return Sites[*Pending].PC;
}

llvm::Error KernelWarnings::complete(ExecutionBackend &CPU,
                                     KernelServices &Services,
                                     const KernelLayout &Layout, uint64_t &PC) {
  if (pendingInstruction() != PC)
    return failure("control left module warning site");
  auto &I = Sites[*Pending];
  if (auto E = validate(CPU, Services, Layout, I, false))
    return E;
  Pending.reset();
  if (auto E = record(CPU, Services, I))
    return E;
  const uint64_t Next =
      PC + (CPU.architecture() == GuestArchitecture::AArch64 ? 4 : 2);
  if (auto E = CPU.writeRegister(programCounterRegister(CPU.architecture()),
                                 {Next, 0}))
    return E;
  PC = Next;
  return llvm::Error::success();
}

llvm::Error KernelWarnings::record(ExecutionBackend &CPU,
                                   KernelServices &Services, Site &I) {
  if (WithFormat && I.Reported) {
    ++I.Suppressed;
    return llvm::Error::success();
  }
  if (Services.Log.size() >= kLinuxKernelMaxLogRecords)
    return failure("kernel warning log exhausted");
  if (WithFormat) {
    uint8_t Flags[2];
    llvm::support::endian::write16le(Flags, Warn | Once | Args | Done);
    if (auto E = Services.store(CPU, I.Address + stride() - 2, Flags))
      return E;
  }
  ++I.Reported;
  auto &L = Services.Log.emplace_back();
  L.Level = 4;
  L.Text = I.Message;
  if (L.Text.back() == '\n') {
    L.Text.pop_back();
    L.Newline = true;
  }
  // kernel/panic.c: panic_on_warn precedes add_taint(TAINT_WARN,...).
  if (Panic) {
    Panicked = true;
    return failure("guest panic_on_warn triggered");
  }
  auto &T = *Services.DriverPolicy->Taint;
  T.Mask |= WarnBit;
  if (T.Mask & T.PanicMask) {
    T.Panicked = true;
    return failure("guest panic_on_taint triggered");
  }
  return llvm::Error::success();
}

j::Object KernelWarnings::report() const {
  auto Hex = [](uint64_t V) { return "0x" + llvm::utohexstr(V); };
  j::Array Entries;
  for (const auto &I : Sites)
    Entries.push_back(j::Object{{"offset", Hex(I.Offset)},
                                {"address", Hex(I.Address)},
                                {"pc", Hex(I.PC)},
                                {"file", I.File},
                                {"line", I.Line},
                                {"message", I.Message},
                                {"reported", Hex(I.Reported)},
                                {"suppressed", Hex(I.Suppressed)}});
  return j::Object{{"layout", WithFormat ? "relative-format"
                              : Absolute ? "absolute"
                                         : "relative"},
                   {"panic_on_warn", Panic},
                   {"panicked", Panicked},
                   {"sites", std::move(Entries)}};
}
} // namespace neverd::emulation::linux_supervisor
