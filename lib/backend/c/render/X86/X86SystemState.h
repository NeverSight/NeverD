//===- X86SystemState.h - System instruction C rendering -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Shared HighC and LLVM C rendering of owned system assembly contracts.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_RENDER_X86_X86SYSTEMSTATE_H
#define NEVERD_LIB_BACKEND_C_RENDER_X86_X86SYSTEMSTATE_H

#include "neverd/backend/llvm/X86/X86SystemStateNative.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"

#include <optional>
#include <string>
#include <vector>

namespace llvm {
class CallBase;
class CallInst;
class raw_ostream;
} // namespace llvm

namespace neverd {
struct HighExpr;

/// Decode the validated fixed-register capture shared with freeze analysis.
std::optional<uint64_t> x86LinuxEntryRegister(Arch A,
                                              const llvm::CallInst &Call);

struct X86EntryWord {
  // At most sixteen GPRs less the stack pointer.
  static constexpr unsigned Registers = 15;
  uint64_t Register;
  unsigned Bytes;
  std::string Destination;
};

/// Snapshot adjacent guest inputs before C can reuse any of their registers.
std::optional<std::string>
renderX86EntryWords(Arch A, llvm::ArrayRef<X86EntryWord> Inputs);

/// Open a native entry and its private C body for a context save. The C
/// signature must take only ordinary integer/pointer arguments, each one slot.
/// On false nothing was written and the original entry still owns the body.
bool writeX64InterruptedEntry(llvm::raw_ostream &OS, llvm::StringRef Signature,
                              llvm::StringRef Name, llvm::StringRef Result,
                              llvm::StringRef Declarator, unsigned Arguments,
                              llvm::ArrayRef<uint64_t> Registers);
std::string x64InterruptedValue(uint64_t Register);

/// Read a guest input at function entry, not at its use.
std::string renderX86LinuxEntry(Arch A, uint64_t Register, uint16_t Bytes);
std::string renderX64LinuxBootJump(uint32_t Target, uint32_t BootParams);

/// Render one XCR write. The selector and both halves are dwords on
/// i386 as well as x86-64.
std::string renderX86Xsetbv(const std::string &Selector, const std::string &Low,
                            const std::string &High);

std::string renderX86Pkru(Intrinsic Id,
                          const std::vector<std::string> &Arguments);

std::string renderX86MonitorWait(Intrinsic Id, Arch TargetArch,
                                 const std::vector<std::string> &Arguments);

// The native SEV-ES builtin belongs to NeverC. Stock GNU-style compilers
// can encode the same returning exit as the mandatory F3 VMMCALL form.
inline constexpr const char X86VmgexitCompilerDispatch[] = R"C(
#ifndef __has_builtin
#define __has_builtin(x) 0
#endif
#if !defined(__builtin_ia32_vmgexit_sev) && !__has_builtin(__builtin_ia32_vmgexit_sev)
#define __builtin_ia32_vmgexit_sev(value) \
  __asm__ volatile("rep; vmmcall" :: "a"((uint64_t)(value)) : "memory")
#endif

)C";

inline constexpr const char X86SystemStateCompilerDispatch[] =
    "#if defined(__NEVERSIGHT_X86_CET_TOKEN_FLAGS__) && "
    "__NEVERSIGHT_X86_CET_TOKEN_FLAGS__ >= 1\n"
    "#define NEVERD_X86_CLRSSBSY_CF(native, ...) native\n"
    "#define NEVERD_X86_SETSSBSY(native, ...) native\n"
    "#define NEVERD_X86_CET_FLAGS(native, ...) native\n"
    "#define NEVERD_X86_INCSSP(native, ...) native\n"
    "#elif defined(__has_builtin)\n"
    "#if __has_builtin(__builtin_ia32_clrssbsy_cf)\n"
    "#define NEVERD_X86_CLRSSBSY_CF(native, ...) native\n"
    "#endif\n"
    "#if __has_builtin(__builtin_ia32_setssbsy)\n"
    "#define NEVERD_X86_SETSSBSY(native, ...) native\n"
    "#endif\n"
    "#if __has_builtin(__builtin_ia32_rstorssp_cf) && "
    "__has_builtin(__builtin_ia32_saveprevssp_cf)\n"
    "#define NEVERD_X86_CET_FLAGS(native, ...) native\n"
    "#endif\n"
    "#if __has_builtin(__builtin_ia32_incsspd) || "
    "__has_builtin(__builtin_ia32_incsspq)\n"
    "#define NEVERD_X86_INCSSP(native, ...) native\n"
    "#endif\n"
    "#endif\n"
    "#ifndef NEVERD_X86_CLRSSBSY_CF\n"
    "#define NEVERD_X86_CLRSSBSY_CF(native, ...) __VA_ARGS__\n"
    "#endif\n"
    "#ifndef NEVERD_X86_SETSSBSY\n"
    "#define NEVERD_X86_SETSSBSY(native, ...) __VA_ARGS__\n"
    "#endif\n"
    "#ifndef NEVERD_X86_CET_FLAGS\n"
    "#define NEVERD_X86_CET_FLAGS(native, ...) __VA_ARGS__\n"
    "#endif\n"
    "#ifndef NEVERD_X86_INCSSP\n"
    "#define NEVERD_X86_INCSSP(native, ...) __VA_ARGS__\n"
    "#endif\n\n"
    "#ifndef NEVERD_X86_TLBSYNC\n"
    "#if defined(__has_builtin)\n"
    "#if __has_builtin(__builtin_ia32_tlbsync_control64) || "
    "((defined(__i386__) || defined(_M_IX86)) && "
    "__has_builtin(__builtin_ia32_tlbsync_control32))\n"
    "#define NEVERD_X86_TLBSYNC(native, ...) native\n"
    "#endif\n"
    "#endif\n"
    "#ifndef NEVERD_X86_TLBSYNC\n"
    "#define NEVERD_X86_TLBSYNC(native, ...) __VA_ARGS__\n"
    "#endif\n"
    "#endif\n\n"
    "#ifndef NEVERD_X86_INVLPGB32\n"
    "#if defined(__has_builtin)\n"
    "#if __has_builtin(__builtin_ia32_invlpgb32)\n"
    "#define NEVERD_X86_INVLPGB32(native, ...) native\n"
    "#endif\n"
    "#endif\n"
    "#ifndef NEVERD_X86_INVLPGB32\n"
    "#define NEVERD_X86_INVLPGB32(native, ...) __VA_ARGS__\n"
    "#endif\n"
    "#endif\n\n"
    "#ifndef NEVERD_X86_SKINIT\n"
    "#if defined(__has_builtin)\n"
    "#if __has_builtin(__builtin_ia32_skinit)\n"
    "#define NEVERD_X86_SKINIT(native, ...) native\n"
    "#endif\n"
    "#endif\n"
    "#ifndef NEVERD_X86_SKINIT\n"
    "#define NEVERD_X86_SKINIT(native, ...) __VA_ARGS__\n"
    "#endif\n"
    "#endif\n\n"
    "#ifndef NEVERD_X86_WRMSRNS\n"
    "#if defined(__has_builtin)\n"
    "#if __has_builtin(__builtin_ia32_wrmsrns)\n"
    "#define NEVERD_X86_WRMSRNS(native, ...) native\n"
    "#endif\n"
    "#endif\n"
    "#ifndef NEVERD_X86_WRMSRNS\n"
    "#define NEVERD_X86_WRMSRNS(native, ...) __VA_ARGS__\n"
    "#endif\n"
    "#endif\n\n"
    "#ifndef NEVERD_X86_SYSTEM_STATE\n"
    "#if defined(__has_builtin)\n"
    "#if __has_builtin(__builtin_ia32_clts) && "
    "__has_builtin(__builtin_ia32_wrmsrns) && "
    "__has_builtin(__builtin_ia32_rdmsrlist) && "
    "__has_builtin(__builtin_ia32_wrmsrlist) && "
    "__has_builtin(__builtin_ia32_lkgs_reg) && "
    "__has_builtin(__builtin_ia32_lkgs_mem) && "
    "__has_builtin(__builtin_ia32_lar_reg16) && "
    "__has_builtin(__builtin_ia32_lsl_mem64) && "
    "__has_builtin(__builtin_ia32_lar_mem16_address) && "
    "__has_builtin(__builtin_ia32_lsl_mem64_address) && "
    "__has_builtin(__builtin_ia32_lkgs_address) && "
    "__has_builtin(__builtin_ia32_invlpgb_addr32) && "
    "__has_builtin(__builtin_ia32_tlbsync)\n"
    "#define NEVERD_X86_SYSTEM_STATE(native, ...) native\n"
    "#endif\n"
    "#endif\n"
    "#ifndef NEVERD_X86_SYSTEM_STATE\n"
    "#define NEVERD_X86_SYSTEM_STATE(native, ...) __VA_ARGS__\n"
    "#endif\n"
    "#endif\n\n"
    "#ifndef NEVERD_X86_ARPL\n"
    "#if defined(__has_builtin)\n"
    "#if __has_builtin(__builtin_ia32_arpl_reg) && "
    "__has_builtin(__builtin_ia32_arpl_mem) && "
    "__has_builtin(__builtin_ia32_arpl_mem_address32)\n"
    "#define NEVERD_X86_ARPL(native, ...) native\n"
    "#endif\n"
    "#endif\n"
    "#ifndef NEVERD_X86_ARPL\n"
    "#define NEVERD_X86_ARPL(native, ...) __VA_ARGS__\n"
    "#endif\n"
    "#endif\n\n"
    "#ifndef NEVERD_X86_HRESET\n"
    "#if defined(__NEVERSIGHT_X86_HRESET__) && "
    "__NEVERSIGHT_X86_HRESET__ >= 1\n"
    "#define NEVERD_X86_HRESET(native, ...) native\n"
    "#elif defined(__has_builtin)\n"
    "#if __has_builtin(__builtin_ia32_hreset)\n"
    "#define NEVERD_X86_HRESET(native, ...) native\n"
    "#endif\n"
    "#endif\n"
    "#ifndef NEVERD_X86_HRESET\n"
    "#define NEVERD_X86_HRESET(native, ...) __VA_ARGS__\n"
    "#endif\n"
    "#endif\n\n";

/// Compiler builtins and inline assembly need no intrinsic header declaration.
/// Only the named header APIs selected by the renderer require one.
inline bool x86SystemStateUsesCHeader(Intrinsic Id, NdMemoryAddressSpace Space,
                                      bool MsvcIntrinsics) {
  return Id == Intrinsic::Xabort ||
         (MsvcIntrinsics && Space == NdMemoryAddressSpace::Default &&
          x86SystemStateContract(Id).Kind == X86SystemStateKind::ShadowWrite);
}

bool isX86SystemStateNativeName(llvm::StringRef Name);

std::optional<std::string>
renderX86SystemStateNativeCall(Arch TargetArch, const llvm::CallBase &Call,
                               const std::string &Result, bool ResultLive,
                               const std::vector<std::string> &Arguments);

std::string
renderX86SystemStateExpression(Arch TargetArch, const HighExpr &Expression,
                               const std::vector<std::string> &Arguments,
                               bool MsvcIntrinsics, bool &HasCIntrinsics);

std::optional<std::string>
renderX86SystemStateCall(Arch TargetArch, const llvm::CallInst &Call,
                         const std::string &Result, bool ResultLive,
                         const std::vector<std::string> &Arguments);

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_RENDER_X86_X86SYSTEMSTATE_H
