//===- X86SgxExecution.h - Software enclave transfers ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// SGX1 x64 thread entry, asynchronous exit and resume over an imported EPC.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_ANALYSIS_ARCH_X86_64_X86SGXEXECUTION_H
#define NEVERD_LIB_ANALYSIS_ARCH_X86_64_X86SGXEXECUTION_H

#include "neverd/analysis/arch/x86_64/X86ModeExecution.h"

#include <span>
#include <vector>

namespace neverd::analysis::detail {
struct X86SgxFrameProgress {
  std::optional<uint64_t> XSavePage, GprPage, PKRUPage, CETSaveAddress;
  std::map<uint32_t, uint64_t> ExtendedPages;
};

struct X86SgxInstructionProgress {
  std::optional<uint64_t> TCSPhysical, VersionSlot;
  X86SgxFrameProgress Frame, NotificationFrame;
  // Retain a completed KEYREQUEST/TARGETINFO read across a later backing stop.
  std::vector<uint8_t> Request;
  std::vector<uint8_t> PageInfo, SecurityInfo;
  std::optional<std::array<uint8_t, 64>> ReportData;
  // Completed page walks survive a later missing page-table backing.
  std::optional<uint64_t> SecInfo, Destination, Source;
};

class X86SgxExecution {
public:
  static llvm::Expected<std::optional<uint8_t>>
  instructionException(llvm::ArrayRef<uint8_t> Bytes, uint64_t PC,
                       const translate::X86PagedMemory &Memory);
  static llvm::Expected<X86ModeExecutionResult>
  instruction(X86ModeState &State, translate::X86PagedMemory &Memory,
              bool Fetched, llvm::ArrayRef<uint8_t> Original,
              std::optional<uint8_t> InstructionException,
              X86SgxInstructionProgress &Progress, uint32_t MXCSRMask,
              X86EventKind &FaultKind);
  static llvm::Expected<X86ModeExecutionResult>
  supervisor(X86ModeState &State, translate::X86PagedMemory &Memory,
             llvm::ArrayRef<uint8_t> Bytes, bool Fetched, bool Undefined,
             X86SgxInstructionProgress &Progress, X86EventKind &FaultKind,
             const std::function<bool()> &LaunchEvent);
  enum class RegisterOp {
    EndBranch,
    ReadSSP32,
    ReadSSP64,
    ReadPKRU,
    WritePKRU,
    EnclaveDebugBreak,
    RelativeCall,
    IndirectBranch,
    NearReturn,
    ShadowData
  };
  static std::optional<RegisterOp>
  registerOperation(llvm::ArrayRef<uint8_t> Bytes,
                    const translate::X86PagedMemory &Memory, uint8_t CPL);
  static bool missingEndBranch(const X86ModeState &State,
                               const translate::X86PagedMemory &Memory,
                               llvm::ArrayRef<uint8_t> Bytes);
  static llvm::Expected<bool>
  checkIndirectTarget(X86ModeState &State, translate::X86PagedMemory &Memory,
                      llvm::ArrayRef<uint8_t> Bytes, bool Fetched,
                      X86ModeExecutionResult &Result, X86EventKind &FaultKind);
  static constexpr uint32_t UserCETMSR = 0x6a0, SupervisorCETMSR = 0x6a2,
                            FirstSSPMSR = 0x6a4, InterruptTableMSR = 0x6a8;
  static constexpr bool ownsCETMSR(uint32_t Index) {
    return Index == UserCETMSR || Index == SupervisorCETMSR ||
           (Index >= FirstSSPMSR && Index <= InterruptTableMSR);
  }
  static std::optional<uint64_t>
  readCETMSR(const translate::X86PagedMemory &Memory, uint32_t Index);
  static bool writeCETMSR(translate::X86PagedMemory &Memory, uint32_t Index,
                          uint64_t Value);
  static void fastSystemCET(translate::X86PagedMemory &Memory, uint8_t OldCPL,
                            bool Enter);
  static void completeEndBranch(translate::X86PagedMemory &Memory, uint8_t CPL);
  static bool permitsOrdinaryCET(llvm::ArrayRef<uint8_t> Bytes, uint64_t PC,
                                 const translate::X86SgxMemory &EPC,
                                 uint8_t CPL);
  static llvm::Expected<X86ModeExecutionResult>
  executeRegister(X86ModeState &S, translate::X86PagedMemory &Memory,
                  llvm::ArrayRef<uint8_t> Bytes, RegisterOp Op,
                  X86EventKind &FaultKind, X86SgxInstructionProgress &Progress,
                  bool Fetched);
  /// Called after CPU event admission and before handler frame accesses.
  static llvm::Error asynchronousExit(X64ContinuationStateV6 &State,
                                      translate::X86SgxMemory &Memory,
                                      X64ContinuationEventV1 &Event,
                                      uint64_t SavedFlags,
                                      translate::X86PagingState &Controls);

private:
  static llvm::Expected<bool> readSupervisor(translate::X86PagedMemory &M,
                                             X86ModeExecutionResult &Out,
                                             uint64_t Address, unsigned Size,
                                             std::vector<uint8_t> &Saved);
  static llvm::Expected<bool>
  resolveSupervisor(translate::X86PagedMemory &M, X86ModeExecutionResult &Out,
                    uint64_t Address, translate::MemoryAccessKind Kind,
                    std::optional<uint64_t> &Physical);
  static llvm::Expected<X86ModeExecutionResult>
  initialize(X86ModeState &S, translate::X86PagedMemory &M,
             translate::X86SgxPage &Page, X86SgxInstructionProgress &Progress,
             unsigned InstructionSize, X86ModeExecutionResult Out,
             const std::function<bool()> &LaunchEvent);
  static llvm::Expected<X86ModeExecutionResult>
  pageIO(X86ModeState &S, translate::X86PagedMemory &M,
         translate::X86SgxPage &Page, X86SgxInstructionProgress &Progress,
         unsigned InstructionSize, X86ModeExecutionResult Out);
  static llvm::Expected<X86ModeExecutionResult>
  modifySupervisor(X86ModeState &S, translate::X86PagedMemory &M,
                   translate::X86SgxPage &Page,
                   X86SgxInstructionProgress &Progress,
                   unsigned InstructionSize, X86ModeExecutionResult Out);
  static llvm::Expected<bool>
  prepareCET(translate::X86PagedMemory &Memory,
             const translate::X86SgxEnclave &Enclave,
             const translate::X86SgxPage &TCS, uint32_t Frame, bool Restore,
             X86SgxFrameProgress &Progress, translate::X86SgxCETState &Incoming,
             X86ModeExecutionResult &Result);
  static void leaveCET(translate::X86SgxMemory &EPC, uint64_t CR4, bool AEX);
  static bool isCETIndirectBranch(llvm::ArrayRef<uint8_t> Bytes);
  static llvm::Expected<X86ModeExecutionResult>
  cetBranch(X86ModeState &S, translate::X86PagedMemory &Memory,
            llvm::ArrayRef<uint8_t> Bytes, RegisterOp Op,
            X86SgxInstructionProgress &Progress, X86ModeExecutionResult Out);
  static llvm::Expected<X86ModeExecutionResult>
  shadowData(X86ModeState &S, translate::X86PagedMemory &Memory,
             llvm::ArrayRef<uint8_t> Bytes, X86SgxInstructionProgress &Progress,
             X86ModeExecutionResult Out);
  static bool recordAccess(X86ModeExecutionResult &Out,
                           const translate::X86MemoryAccessResult &Access);
  static bool transferExtendedState(translate::X86SgxMemory &EPC,
                                    X64ContinuationStateV1 &Registers,
                                    uint64_t XFRM, uint64_t XStateBV,
                                    const std::map<uint32_t, uint64_t> &Pages,
                                    std::optional<unsigned> RestoreLinearBits);
  static constexpr unsigned Report2Size = 1024, Report2PayloadSize = 768;
  static llvm::Expected<std::array<uint8_t, Report2Size>>
  buildReport2(const translate::X86SgxKeyPlatform &Platform,
               const translate::X86SgxPage &SECS,
               std::span<const uint8_t, 64> Data,
               translate::X86SgxReport2MACCoverage Coverage);
  enum class KeyReportLeaf : uint32_t {
    Report = 0,
    Key = 1,
    VerifyReport2 = 8,
    Report2 = 10,
    Key256 = 11
  };
  static llvm::Expected<X86ModeExecutionResult>
  keyOrReport(KeyReportLeaf Leaf, X86ModeState &State,
              translate::X86PagedMemory &Memory,
              X86SgxInstructionProgress &Progress, unsigned InstructionSize,
              X86ModeExecutionResult Result);
  static llvm::Expected<X86ModeExecutionResult>
  dynamicMemory(X86ModeState &State, translate::X86PagedMemory &Memory,
                X86SgxInstructionProgress &Progress, unsigned InstructionSize,
                X86ModeExecutionResult Result);
  static llvm::Expected<bool>
  walkOperand(translate::X86PagedMemory &Memory,
              const translate::X86LinearAccess &Access,
              X86ModeExecutionResult &Result, uint64_t &Physical);
  static void retireEnclaveLeaf(X86ModeState &State, unsigned InstructionSize,
                                X86ModeExecutionResult &Result);
  static llvm::Expected<bool> bindFrame(translate::X86PagedMemory &Memory,
                                        const translate::X86SgxEnclave &Enclave,
                                        const translate::X86SgxPage &TCS,
                                        uint32_t FramePages, uint32_t Index,
                                        X86SgxFrameProgress &Progress,
                                        X86ModeExecutionResult &Result);
};
} // namespace neverd::analysis::detail

#endif // NEVERD_LIB_ANALYSIS_ARCH_X86_64_X86SGXEXECUTION_H
