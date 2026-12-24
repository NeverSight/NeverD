//===- LLVMCPasses.h - LLVM C emitter analysis passes --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Analysis passes for the LLVM-route C emitter (dead stores, void analysis).
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_C_PASS_LLVMC_LLVMCPASSES_H
#define NEVERD_BACKEND_C_PASS_LLVMC_LLVMCPASSES_H
#include "neverd/ir/med/MedSyscallConvention.h"

#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Instructions.h"

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace neverd {

struct LLVMCAnalysisState {
  std::set<const llvm::AllocaInst *> DeadFrameAllocas;
  std::set<const llvm::Instruction *> DeadFrameStores;
  /// Complete, unique SSA address proofs shared with the C frame-slot printer.
  /// A PHI read must use the same backing as its incoming stores. Mutable
  /// scalar-home loads need a separate reaching-store proof.
  std::map<const llvm::Value *, std::pair<const llvm::AllocaInst *, int64_t>>
      FramePointerLocations;
  /// Addresses an access or a call takes that were read back from a scalar
  /// carrying a frame's address, with the frames they may name.  A printer
  /// that cannot resolve one spells it from the carrier, and so reaches only
  /// the bytes the frame itself keeps.
  std::map<const llvm::Value *, std::set<const llvm::AllocaInst *>>
      CarriedFrameAddresses;
  /// Frame offsets reached through an ambiguous carrier stay in the backing
  /// array so named C locals cannot split a store from a read of its bytes
  /// when one of the two goes through the pointer.
  std::set<std::pair<const llvm::AllocaInst *, int64_t>> RawFrameLocations;
  /// The bytes from each raw location that such an access covers, at least
  /// one: no named local may hold any of them.
  std::map<std::pair<const llvm::AllocaInst *, int64_t>, uint64_t>
      RawFrameExtents;
  /// The raw locations a frame record leaves unnamed too: those a read
  /// through the pointer takes. A record lays its members out as the frame
  /// does, so a write through the pointer and the place a join points at
  /// reach its named members where they are; only separate locals lose them.
  std::set<std::pair<const llvm::AllocaInst *, int64_t>>
      RawFrameLocationsInRecord;
  /// Memory inline asm can observe a span beyond a single argument offset.
  /// Keep the complete allocation as one object, including indexed accesses.
  std::set<const llvm::AllocaInst *> RawFrameAllocas;
  /// A frame address passed to a call or stored to memory. Its consumer may
  /// reach bytes beyond any access the function makes itself.
  struct FrameAddressEscape {
    /// The call, store or atomic operation that passes it on.
    const llvm::Instruction *User = nullptr;
    /// The call argument it is, for a call.
    unsigned Operand = 0;
    /// An authenticated, non-retaining access. Zero means unbounded.
    uint64_t BorrowedBytes = 0;
    std::set<std::pair<const llvm::AllocaInst *, int64_t>> Locations;
    /// Frames it may point into at an offset no proof resolves.
    std::set<const llvm::AllocaInst *> UnresolvedFrames;
  };
  std::vector<FrameAddressEscape> FrameEscapes;
  std::set<const llvm::Value *> Inlinable;
  std::map<const llvm::Value *, const llvm::Value *> ForwardedLoads;
  /// Eliminating a frame store/load pair leaves a virtual use of its value.
  std::set<const llvm::Value *> ForwardedValues;

  std::set<const llvm::Value *> IntrinsicStructVals;
  std::map<const llvm::Value *, std::string> IntrinsicStructNames;
};

/// The caller may identify a fixed byte range an argument borrows, provided
/// the call can neither retain that address nor observe other frame bytes
/// through it. Without that contract all escapes retain the old whole-frame
/// behavior.
void analyzeDeadFrameStores(
    LLVMCAnalysisState &State, llvm::Function &Fn,
    llvm::function_ref<uint64_t(const llvm::CallBase &, unsigned)> Borrow = {});
/// Every use reaches a fixed load/store or a bounded byte argument. Merely
/// lacking an escape does not exclude observations of the address itself.
bool hasOnlyBoundedFrameAccesses(const LLVMCAnalysisState &State,
                                 const llvm::AllocaInst &Frame);
void analyzeStoreForwarding(LLVMCAnalysisState &State, llvm::Function &Fn);
bool analyzeVoidReturn(const LLVMCAnalysisState &State, llvm::Function &Fn);
void analyzeVoidDeadChain(LLVMCAnalysisState &State, llvm::Function &Fn);
void analyzeIntrinsicStructs(LLVMCAnalysisState &State, llvm::Function &Fn);
/// Number of i32 outputs for the exact CPUID/XGETBV contracts emitted by
/// MedLLVM. Non-CPU assembly returns zero; malformed CPU queries throw.
unsigned x86CPUQueryResultWords(const llvm::CallInst &Call);
/// Exact lifted Linux x64 SYSCALL ABI, including its RAX/R11 result pair.
bool isLinuxX64SyscallInlineAsm(const llvm::CallInst &Call);
/// Exact owned EFLAGS image whose unused result has no source effect.
bool isDiscardableX86FlagRead(Arch TheArch, const llvm::CallInst &Call);
/// True when \p Call is the backend's Windows NT x64 SYSCALL inline asm.
bool isWindowsX64SyscallInlineAsm(const llvm::CallInst &Call);
/// The supervisor call convention whose exact lowering \p Call is on
/// \p TheArch, or null.
const SyscallConvention *modeledSyscallInlineAsm(Arch TheArch,
                                                 const llvm::CallInst &Call);
bool isCallResultLive(const LLVMCAnalysisState &State,
                      const llvm::CallInst *Call);
const llvm::Value *tryCollapseHiLo(const LLVMCAnalysisState &State,
                                   const llvm::Value *RV);

} // namespace neverd

#endif // NEVERD_BACKEND_C_PASS_LLVMC_LLVMCPASSES_H
