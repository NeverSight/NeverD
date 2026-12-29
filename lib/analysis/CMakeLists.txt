add_subdirectory(core)
add_subdirectory(bytecode)

add_neverd_component_library(NeverDAArch64UnwindRecovery
  arch/aarch64/AArch64UnwindRecovery.cpp
  LINK_COMPONENTS Decode LibC Loader
)

add_neverd_component_library(NeverDLLVMMemoryAnalysis
  llvm/LLVMMemoryAnalysis.cpp
  llvm/LLVMPrivateFrameProjection.cpp
  llvm/LLVMPrivateFrameAccesses.cpp
  llvm/LLVMPrivateFrameRegions.cpp
  LINK_COMPONENTS IR
  LLVM_COMPONENTS Analysis Core Support TargetParser TransformUtils
)

add_neverd_component_library(NeverDBinaryInterpreterSpecialization
  arch/x86_64/BinaryInterpreterSpecialization.cpp
  arch/x86_64/X64ContinuationSource.cpp
  arch/x86_64/X64PagedSource.cpp
  LINK_COMPONENTS InterpreterSpecialization Decode Loader
)

add_neverd_component_library(NeverDX64PagedEventDelivery
  arch/x86_64/X64PagedEventDelivery.cpp
  arch/x86_64/X64PagedExecution.cpp
  arch/x86_64/X64PagedEntrySystem.cpp
  arch/x86_64/X86InterruptRouter.cpp
  arch/x86_64/X86ModeExecution.cpp
  arch/x86_64/X86ModeStartup.cpp
  arch/x86_64/X86ModeSystemInstruction.cpp
  arch/x86_64/X86SmmExecution.cpp
  arch/x86_64/X86SmmSaveMap.cpp
  arch/x86_64/X86SgxCET.cpp
  arch/x86_64/X86SgxCETBranch.cpp
  arch/x86_64/X86SgxShadowStack.cpp
  arch/x86_64/X86SgxDynamicMemory.cpp
  arch/x86_64/X86SgxExecution.cpp
  arch/x86_64/X86SgxKeyReport.cpp
  arch/x86_64/X86SgxLaunch.cpp
  arch/x86_64/X86SgxPaging.cpp
  arch/x86_64/X86SgxPagingCipher.cpp
  arch/x86_64/X86SgxReport2.cpp
  arch/x86_64/X86SgxSupervisor.cpp
  arch/x86_64/X86SgxSupervisorDynamic.cpp
  arch/x86_64/X86SgxXSave.cpp
  arch/x86_64/X64PagedPortIO.cpp
  LINK_COMPONENTS BinaryInterpreterSpecialization Digest Translate
)

# Authenticated software EPC paging uses the system cryptography provider.
find_package(OpenSSL QUIET COMPONENTS Crypto)
if(OpenSSL_Crypto_FOUND)
  target_compile_definitions(NeverDX64PagedEventDelivery PRIVATE NEVERD_SGX_OPENSSL=1)
  target_link_libraries(NeverDX64PagedEventDelivery PRIVATE OpenSSL::Crypto)
endif()

add_neverd_component_library(NeverDLLVMInterpreterModel
  llvm/LLVMInterpreterModel.cpp
  arch/x86_64/LLVMInterpreterMachineState.cpp
  llvm/LLVMInterpreterModelContract.cpp
  llvm/LLVMInterpreterModelControl.cpp
  llvm/LLVMInterpreterModelInitialization.cpp
  llvm/LLVMInterpreterModelMemory.cpp
  llvm/LLVMInterpreterModelScalar.cpp
  llvm/LLVMScalarEquivalence.cpp
  LINK_COMPONENTS InterpreterSpecialization
  LLVM_COMPONENTS Core Support
)

add_neverd_component_library(NeverDLLVMScalarLoopRecovery
  llvm/LLVMScalarLoopRecovery.cpp
  llvm/LLVMScalarSourceRecovery.cpp
  llvm/LLVMScalarLoopPredicates.cpp
  llvm/LLVMScalarLoopBounds.cpp
  llvm/LLVMScalarLoopUnpeeling.cpp
  llvm/LLVMScalarLoopRegions.cpp
  llvm/LLVMScalarLoopAffine.cpp
  llvm/LLVMScalarLoopReplacements.cpp
  llvm/LLVMScalarLoopSeeds.cpp
  llvm/LLVMScalarLoopMasks.cpp
  llvm/LLVMScalarLoopWidths.cpp
  LINK_COMPONENTS LLVMInterpreterModel PassIR
  LLVM_COMPONENTS Analysis Core Support TransformUtils Passes InstCombine
)

add_neverd_component_library(NeverDLLVMScalarResultProjection
  llvm/LLVMScalarResultProjection.cpp
  LINK_COMPONENTS LLVMInterpreterModel
  LLVM_COMPONENTS Core Support TransformUtils
)

add_neverd_component_library(NeverDLLVMScalarStateProjection
  arch/x86_64/LLVMScalarStateProjection.cpp
  llvm/LLVMScalarStateProjection.cpp
  LINK_COMPONENTS LLVMScalarResultProjection
  LLVM_COMPONENTS Analysis Core Support TransformUtils
)

add_neverd_component_library(NeverDLLVMScalarInputProjection
  llvm/LLVMScalarInputProjection.cpp
  LINK_COMPONENTS LLVMScalarResultProjection
  LLVM_COMPONENTS Core Support
)

add_neverd_component_library(NeverDInterpreterLLVMRefinement
  arch/x86_64/InterpreterLLVMPreparation.cpp
  arch/x86_64/InterpreterLLVMRefinement.cpp
  LINK_COMPONENTS BinaryInterpreterSpecialization LLVMInterpreterModel
  LLVM_COMPONENTS AsmParser Core Support
)
