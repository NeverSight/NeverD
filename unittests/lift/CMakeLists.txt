add_neverd_unittest(NeverDELFIntegerTargetTests
  AVRTests.cpp
  ELFIntegerTargetTests.cpp
  m68k/M68KDecoderTests.cpp
  m68k/M68KImageTests.cpp
  m68k/M68KInstructionTests.cpp
  spu/SPUDecoderTests.cpp
  spu/SPUImageTests.cpp
  spu/SPUInstructionTests.cpp
  PPC32PLTTests.cpp
  PPC64ELFv1Tests.cpp
  PPC64ELFv2Tests.cpp
  RISCVPLTTests.cpp
  RPXModulePipelineTests.cpp
  SPARCTests.cpp
  VitaModulePipelineTests.cpp
  XtensaTests.cpp
  LINK_COMPONENTS Pipeline BackendLLVM BackendC
  LINK_LIBS LLVMObjectYAML)

add_neverd_unittest(NeverDMIPSPipelineTests
  mips/MIPS16PipelineTests.cpp
  mips/MIPS16E2PipelineTests.cpp
  mips/MIPSCallMemoryTests.cpp
  mips/MIPSRecordEntryTests.cpp
  mips/MIPSDSPPipelineTests.cpp
  mips/MIPSMSAPipelineTests.cpp
  mips/MicroMIPSPipelineTests.cpp
  mips/MIPSMergeValueTests.cpp
  mips/MIPSPipelineTests.cpp
  mips/MIPSInstructionRelocationsTests.cpp
  mips/R5900Tests.cpp
  LINK_COMPONENTS Pipeline BackendLLVM BackendC)

if(TARGET neverd_shared)
  add_neverd_unittest(NeverDMIPSSDKTests
    mips/MIPSSDKTests.cpp
    LINK_LIBS neverd_shared)
  target_include_directories(NeverDMIPSSDKTests PRIVATE
    "${CMAKE_SOURCE_DIR}/lib/sdk/capi")
  if(WIN32)
    target_link_libraries(NeverDMIPSSDKTests PRIVATE LLVMSupport NeverDPipeline)
  endif()
endif()

add_neverd_unittest(NeverDMIPSFlowTests
  mips/MIPS16FlowTests.cpp
  mips/MicroMIPSFlowTests.cpp
  mips/MIPSControlFlowTests.cpp
  mips/MIPSTimingCheckTests.cpp
  LINK_COMPONENTS IRMed IRLow Lift Decode)

add_neverd_unittest(NeverDMIPSTests
  mips/MIPSLoaderTests.cpp
  LINK_COMPONENTS Loader)

add_neverd_unittest(NeverDMIPSIntegerTests
  mips/MIPS16IntegerTests.cpp
  mips/MIPS16MemoryTests.cpp
  mips/MIPS16FrameTests.cpp
  mips/MIPS16E2Tests.cpp
  mips/MIPSClassicSystemTests.cpp
  mips/MIPSHistoricalTests.cpp
  mips/MIPSHistoricalScheduleTests.cpp
  mips/MIPSDSPTests.cpp
  mips/MIPSMSATests.cpp
  mips/MicroMIPSIntegerTests.cpp
  mips/MIPSBitfieldTests.cpp
  mips/MIPSRelease6Tests.cpp
  mips/MIPSLegacyFPTests.cpp
  mips/MicroMIPSSequenceTests.cpp
  mips/MicroMIPSRelease6Tests.cpp
  mips/MIPSIntegerTests.cpp
  mips/MIPSScalarTests.cpp
  LINK_COMPONENTS IRLow Lift Decode)
if(NEVERD_ENABLE_SEMANTIC_TESTS AND NOT TARGET unicorn)
  neverd_require_unicorn()
endif()
if(TARGET unicorn)
  if(TARGET NeverDEmulationUnicorn AND NEVERD_EMULATION_BACKEND_UNICORN)
    target_link_libraries(NeverDMIPSIntegerTests PRIVATE NeverDEmulationUnicorn)
  else()
    target_sources(NeverDMIPSIntegerTests PRIVATE
      ${PROJECT_SOURCE_DIR}/lib/emulation/backends/unicorn/P5600MSA.cpp
      ${PROJECT_SOURCE_DIR}/lib/emulation/backends/unicorn/ScalarFP.cpp)
  endif()
  target_link_libraries(NeverDMIPSIntegerTests PRIVATE unicorn)
  target_compile_definitions(NeverDMIPSIntegerTests PRIVATE
    NEVERD_MIPS_UNICORN_REFERENCE=1)
endif()

add_neverd_unittest(NeverDX87CapabilityTests
  x86/X87CapabilitiesTests.cpp
  LINK_COMPONENTS IRLowValidation)

add_neverd_unittest(NeverDX87ArithmeticTests
  x86/X87ArithmeticTests.cpp
  LINK_COMPONENTS IRLowValidation)
add_neverd_unittest(NeverDX87PortableContextTests
  x86/X87PortableContextTests.cpp
  LINK_COMPONENTS IRLowValidation)
add_neverd_unittest(NeverDX87PortableEmulatorTests
  x86/X87PortableEmulatorTests.cpp
  LINK_COMPONENTS IRLow Lift)
add_executable(NeverDX87ArithmeticReplay x86/X87ArithmeticReplay.cpp)
target_link_libraries(NeverDX87ArithmeticReplay PRIVATE NeverDIRLowValidation)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64|i[3-6]86)$" AND
   CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
  add_executable(NeverDX87OriginalReplay x86/X87OriginalReplay.c)
  set_target_properties(NeverDX87OriginalReplay PROPERTIES C_STANDARD 11
                        C_STANDARD_REQUIRED ON)
endif()
if(TARGET unicorn)
  target_link_libraries(NeverDX87ArithmeticTests PRIVATE unicorn)
  target_compile_definitions(NeverDX87ArithmeticTests PRIVATE
    NEVERD_X87_UNICORN_REFERENCE=1)
  target_link_libraries(NeverDX87PortableContextTests PRIVATE unicorn)
  target_compile_definitions(NeverDX87PortableContextTests PRIVATE
    NEVERD_X87_UNICORN_REFERENCE=1)
endif()

if(TARGET neverd_shared AND TARGET neverd)
  add_neverd_unittest(NeverDX87CapabilitiesPublicTests
    x86/X87CapabilitiesPublicTests.cpp
    LINK_LIBS neverd_shared)
  target_include_directories(NeverDX87CapabilitiesPublicTests PRIVATE
    ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})
  target_compile_definitions(NeverDX87CapabilitiesPublicTests PRIVATE
    NEVERD_X87_CLI="$<TARGET_FILE:neverd>")
  if(NOT APPLE)
    target_link_libraries(NeverDX87CapabilitiesPublicTests PRIVATE LLVMSupport)
  endif()
  add_dependencies(NeverDX87CapabilitiesPublicTests neverd)

  # The built-in instruction reference: the C API and the CLI answer from the
  # same embedded database, so one binary checks both and their agreement.
  add_neverd_unittest(NeverDInstructionHelpTests
    sdk/InstructionHelpTests.cpp
    LINK_LIBS neverd_shared)
  target_include_directories(NeverDInstructionHelpTests PRIVATE
    ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})
  target_compile_definitions(NeverDInstructionHelpTests PRIVATE
    NEVERD_ISA_CLI="$<TARGET_FILE:neverd>")
  if(NOT APPLE)
    target_link_libraries(NeverDInstructionHelpTests PRIVATE LLVMSupport)
  endif()
  add_dependencies(NeverDInstructionHelpTests neverd)

  # The built-in IR reference (what each LowIR and MedIR operation does), the
  # same way: the C API and the CLI answer from one embedded database.
  add_neverd_unittest(NeverDIRHelpTests
    sdk/IRHelpTests.cpp
    LINK_LIBS neverd_shared)
  target_include_directories(NeverDIRHelpTests PRIVATE
    ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})
  target_compile_definitions(NeverDIRHelpTests PRIVATE
    NEVERD_IR_CLI="$<TARGET_FILE:neverd>")
  if(NOT APPLE)
    target_link_libraries(NeverDIRHelpTests PRIVATE LLVMSupport)
  endif()
  add_dependencies(NeverDIRHelpTests neverd)

  # NeverD's C support library as libneverd embeds it: each file a unit's
  # `neverd.support` note can name, byte for byte the one it is built from.
  add_neverd_unittest(NeverDCSupportTests
    sdk/CSupportTests.cpp
    LINK_LIBS neverd_shared)
  target_include_directories(NeverDCSupportTests PRIVATE
    ${CMAKE_SOURCE_DIR}/include ${CMAKE_SOURCE_DIR}/lib/backend/c
    ${CMAKE_SOURCE_DIR}/lib/sdk/capi ${LLVM_INCLUDE_DIRS})
  target_compile_definitions(NeverDCSupportTests PRIVATE
    NEVERD_C_SUPPORT_DIR="${CMAKE_SOURCE_DIR}/resources/c-support")
  if(NOT APPLE)
    target_link_libraries(NeverDCSupportTests PRIVATE LLVMSupport)
  endif()
endif()

# The worked examples of the IR reference record what a Python evaluator
# computed. This runs each of them through the engine's own concrete executor
# and requires the same answer.
add_neverd_unittest(NeverDIRReferenceExampleTests
  sdk/IRReferenceExampleTests.cpp
  LINK_COMPONENTS IRLow Support Decode)
target_include_directories(NeverDIRReferenceExampleTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})
target_compile_definitions(NeverDIRReferenceExampleTests PRIVATE
  NEVERD_IR_OPS_JSON="${CMAKE_SOURCE_DIR}/resources/ir/ops.json")

add_neverd_unittest(NeverDCOFFExceptionV2Tests
  eh/COFFExceptionV2Tests.cpp
  LINK_COMPONENTS Loader)

add_neverd_unittest(NeverDCOFFExceptionModelTests
  eh/COFFExceptionTests.cpp
  LINK_COMPONENTS Loader)
target_include_directories(NeverDCOFFExceptionModelTests PRIVATE
  ${CMAKE_SOURCE_DIR}/lib/loader/COFF/unwind)

add_neverd_unittest(NeverDCOFFExceptionParserTests
  format/COFFFunctionListingTests.cpp
  eh/COFFExceptionTests.cpp
  eh/COFFExceptionARM32UnwindTests.cpp
  eh/COFFExceptionARM64UnwindTests.cpp
  eh/COFFExceptionDelphiTests.cpp
  eh/COFFExceptionFH3Tests.cpp
  eh/COFFExceptionFH4Tests.cpp
  eh/COFFExceptionGSTests.cpp
  eh/COFFExceptionSEHTests.cpp
  LINK_COMPONENTS Loader Support WindowsEHMetadata)
target_include_directories(NeverDCOFFExceptionParserTests PRIVATE
  ${CMAKE_SOURCE_DIR}/lib/loader/COFF/unwind
  ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(NeverDCOFFExceptionParserTests PRIVATE
  TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
  NEVERD_BINARY="$<TARGET_FILE:neverd>"
  NEVERD_BINARY_CORPUS_ROOT="${NEVERD_BINARY_CORPUS_ROOT}")

add_neverd_unittest(NeverDDirectTailCallMetadataTests
  core/DirectTailCallMetadataTests.cpp
  LINK_COMPONENTS IRLow Lift
)

add_neverd_unittest(NeverDAdversarialELFTests
  format/AdversarialELFTests.cpp
  LINK_COMPONENTS Pipeline Fast Support
)

add_neverd_unittest(NeverDConstantBranchTests
  core/ConstantBranchTests.cpp
  LINK_COMPONENTS IRLow Lift
)

add_neverd_unittest(NeverDLowScalarConstantTests
  core/LowScalarConstantTests.cpp
  LINK_COMPONENTS IRLow Lift
)

add_neverd_unittest(NeverDLowRunTimeBytesTests
  core/LowRunTimeBytesTests.cpp
  LINK_COMPONENTS IRLow
)

add_neverd_unittest(NeverDCallStackRangeTests
  core/CallStackRangeTests.cpp
  x86_64/X64CallArgumentSetupTests.cpp
  x86_64/X64FrameGuardTests.cpp
  x86_64/X64HandlerArgumentsTests.cpp
  x86_64/X64HomeSlotsTests.cpp
  LINK_COMPONENTS IRLow Lift
)

add_neverd_unittest(NeverDCallStackRangeSourceTests
  core/CallStackRangeSourceTests.cpp
  LINK_COMPONENTS Pipeline BackendC
)

add_neverd_unittest(NeverDSourceInlineCallsTests
  core/SourceCallObservationsTests.cpp
  core/SourceInlineCallsTests.cpp
  LINK_COMPONENTS Pipeline BackendC
)
if(NEVERD_TEST_CLANG_EXECUTABLE)
  target_compile_definitions(NeverDSourceInlineCallsTests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
endif()

add_neverd_unittest(NeverDX64FillReturnTests
  core/X64FillReturnTests.cpp
  LINK_COMPONENTS Pipeline BackendC
)

add_neverd_unittest(NeverDX64CallRCXTests
  core/X64CallRCXTests.cpp
  LINK_COMPONENTS Pipeline BackendC
)

add_neverd_unittest(NeverDConstantBranchSourceTests
  core/ConstantBranchSourceTests.cpp
  LINK_COMPONENTS Pipeline BackendC
)

add_neverd_unittest(NeverDUnaryIdentitySourceTests
  core/UnaryIdentitySourceTests.cpp
  LINK_COMPONENTS Pipeline BackendC
  TIMEOUT 300
)
if(NEVERD_TEST_CLANG_EXECUTABLE)
  target_compile_definitions(NeverDUnaryIdentitySourceTests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
endif()

add_neverd_unittest(NeverDFiniteScalarBranchTests
  core/FiniteScalarBranchTests.cpp
  LINK_COMPONENTS IRLow Lift
)

add_neverd_unittest(NeverDFiniteScalarBranchSourceTests
  core/FiniteScalarBranchSourceTests.cpp
  LINK_COMPONENTS Pipeline BackendC
)

add_neverd_unittest(NeverDIndirectCallValueSourceTests
  core/IndirectCallValueSourceTests.cpp
  LINK_COMPONENTS Pipeline BackendC
)

add_neverd_unittest(NeverDReadOnlyProtectionSourceTests
  core/ReadOnlyProtectionSourceTests.cpp
  LINK_COMPONENTS Pipeline BackendC
)

add_neverd_unittest(NeverDResumableTrapBoundaryTests
  core/ResumableTrapBoundaryTests.cpp
  core/ResumableTrapIdentityTests.cpp
  aarch64/AArch64_FastClassifyParityTests.cpp
  LINK_COMPONENTS Pipeline BackendC
)

add_neverd_unittest(NeverDSEHRuntimeMemoryTests
  core/LowScalarConstantTests.cpp
  eh/SEHRuntimeMemoryTests.cpp
  eh/SEHImageFormatTests.cpp
  eh/X64CRTFrameTests.cpp
  eh/RegistrationSEHControlTests.cpp
  eh/RegistrationSEHEpilogueTests.cpp
  eh/RegistrationConditionalFrameTests.cpp
  eh/RegistrationStdioFrameTests.cpp
  eh/RegistrationConditionalReturnTests.cpp
  eh/RegistrationConditionalSEHTests.cpp
  eh/RegistrationOriginalImageCallerTests.cpp
  eh/RegistrationJumpRuntimeTests.cpp
  eh/RegistrationJumpCaptureTests.cpp
  eh/RegistrationCallbackImageTests.cpp
  eh/RegistrationOriginalImageTests.cpp
  LINK_COMPONENTS Pipeline)
target_include_directories(NeverDSEHRuntimeMemoryTests PRIVATE
  ${CMAKE_SOURCE_DIR}/lib/pipeline)
if(NEVERD_ENABLE_BINARY_CORPUS_TESTS)
  target_compile_definitions(NeverDSEHRuntimeMemoryTests PRIVATE
    NEVERD_BINARY_CORPUS_ROOT="${NEVERD_BINARY_CORPUS_ROOT}")
endif()

add_neverd_unittest(NeverDMedStackDeltaTests
  core/MedStackDeltaTests.cpp
  LINK_COMPONENTS IRMed)

add_neverd_unittest(NeverDRegistrationCalleeStackTests
  eh/RegistrationCRTBindingsTests.cpp
  eh/RegistrationCRTDataStackTests.cpp
  eh/RegistrationCallTests.cpp
  eh/RegistrationControlFPStackTests.cpp
  eh/RegistrationImportABITests.cpp
  eh/RegistrationLeafBranchTests.cpp
  eh/RegistrationCalleeRecursionTests.cpp
  eh/RegistrationOpaqueStackTests.cpp
  LINK_COMPONENTS Pipeline)

add_neverd_unittest(NeverDHighCParamUsageTests
  core/HighCParamUsageTests.cpp
  LINK_COMPONENTS BackendC)
if(NEVERD_TEST_CLANG_EXECUTABLE)
  target_compile_definitions(NeverDHighCParamUsageTests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
endif()

add_neverd_unittest(NeverDHighCSupervisorCallTests
  core/HighCSupervisorCallTests.cpp
  LINK_COMPONENTS BackendC)

add_neverd_unittest(NeverDMedDceTests
  core/MedDceImplicitSpTests.cpp
  LINK_COMPONENTS IRMed)

add_neverd_unittest(NeverDMedConstantDivisionTests
  core/MedConstantDivisionTests.cpp
  LINK_COMPONENTS IRMed)

add_neverd_unittest(NeverDMedProjectionTests
  core/MedProjectionTests.cpp
  LINK_COMPONENTS IRMed Solver)

add_neverd_unittest(NeverDX86ScalarSignsTests
  x86_64/X86ScalarSignsTests.cpp
  LINK_COMPONENTS IRMed)

add_neverd_unittest(NeverDMedPhiRecompositionTests
  core/MedPhiRecompositionTests.cpp
  core/MedConstantPropagationTests.cpp
  core/MedDominatedSelectsTests.cpp
  core/MedFlagConditionsTests.cpp
  LINK_COMPONENTS IRMed)

add_neverd_unittest(NeverDFPParameterMaskTests
  core/FPParameterMaskTests.cpp
  core/MedCallingConvTests.cpp
  core/MedCallingConvX86StackTests.cpp
  core/MedFPStackHomeTests.cpp
  LINK_COMPONENTS Pipeline BackendLLVM BackendC)

add_neverd_unittest(NeverDHighSwiftEmitterTests
  ../backend/HighSwiftEmitterTests.cpp
  LINK_COMPONENTS Pipeline BackendSwift)

add_neverd_unittest(NeverDARM32ObjectImmediateTests
  arm32/ARM32_ObjectImmediateTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDARM32ObjectImmediateTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(NeverDARM32ObjectImmediateTests PRIVATE
  NEVERD_BINARY="$<TARGET_FILE:neverd>"
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}"
  TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
  TEST_OBJ_DIR="${CMAKE_CURRENT_BINARY_DIR}")

add_neverd_unittest(NeverDX87CallGraphTests
  x86_32/X86_32_X87FPUTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX87CallGraphTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(NeverDX87CallGraphTests PRIVATE
  NEVERD_BINARY="$<TARGET_FILE:neverd>"
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}"
  TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
  TEST_OBJ_DIR="${CMAKE_CURRENT_BINARY_DIR}")

add_neverd_unittest(NeverDX87StackManagementTests
  x86_32/X87StackManagementTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX87StackManagementTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(NeverDX87StackManagementTests PRIVATE
  NEVERD_BINARY="$<TARGET_FILE:neverd>"
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}"
  TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

add_neverd_unittest(NeverDX87PackedBCDTests
  x86_32/X87PackedBCDTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX87PackedBCDTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(NeverDX87PackedBCDTests PRIVATE
  NEVERD_BINARY="$<TARGET_FILE:neverd>"
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}"
  TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

add_neverd_unittest(NeverDX87TranscendentalTests
  x86_32/X87TranscendentalTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX87TranscendentalTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(NeverDX87TranscendentalTests PRIVATE
  NEVERD_BINARY="$<TARGET_FILE:neverd>"
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}"
  TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

add_neverd_unittest(NeverDX87WorkloadTests
  x86_32/X87WorkloadTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX87WorkloadTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(NeverDX87WorkloadTests PRIVATE
  NEVERD_BINARY="$<TARGET_FILE:neverd>"
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}"
  TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

add_neverd_unittest(NeverDX86FunctionDiscoveryTests
  x86_32/X86_32_FunctionDiscoveryTests.cpp
  LINK_COMPONENTS Pipeline)

add_neverd_unittest(NeverDPEProgramExportsTests
  format/PEProgramExportsTests.cpp
  LINK_COMPONENTS Loader
)

add_neverd_unittest(NeverDNativeConstantStoresTests
  core/ConstantStoresTests.cpp
  LINK_COMPONENTS Pipeline)

add_neverd_unittest(NeverDMedEntryFrameTests
  core/MedSSACallClobberTests.cpp
  core/MedSSAMultiRootTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
add_neverd_unittest(NeverDMedVariadicTests
  core/MedVariadicTests.cpp
  LINK_COMPONENTS IRMed)
add_neverd_unittest(NeverDExecutableCodeOwnerTests
  core/ExecutableCodeOwnerIndexTests.cpp
  LINK_COMPONENTS Pipeline)
target_include_directories(NeverDMedEntryFrameTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)
if(NEVERD_ENABLE_BINARY_CORPUS_TESTS)
  target_compile_definitions(NeverDMedEntryFrameTests PRIVATE
    NEVERD_BINARY_CORPUS_ROOT="${NEVERD_BINARY_CORPUS_ROOT}")
endif()

add_neverd_unittest(NeverDLiftTemporaryTests
  core/LiftTemporaryTests.cpp
  LINK_COMPONENTS Decode Lift Symbolic
)

add_neverd_unittest(NeverDLiftTests
  format/COFFMinGWStyleTablesTests.cpp
  x86_64/X64MemoryCallTargetTests.cpp
  aarch64/AArch64_ArithTests.cpp
  aarch64/AArch64_AtomicTests.cpp
  aarch64/AArch64_BitShiftTests.cpp
  aarch64/AArch64_CarryTests.cpp
  aarch64/AArch64_CallAbiTests.cpp
  aarch64/AArch64_CondTests.cpp
  aarch64/AArch64_CSelTests.cpp
  aarch64/AArch64_ExtendTests.cpp
  aarch64/AArch64_FAMinMaxTests.cpp
  aarch64/AArch64_FPTests.cpp
  aarch64/AArch64_FunctionDiscoveryTests.cpp
  aarch64/AArch64_HighCExecutionTests.cpp
  aarch64/AArch64_HighCIntrinsicSpellingTests.cpp
  aarch64/AArch64_IntrinsicsTests.cpp
  aarch64/AArch64_LogicTests.cpp
  aarch64/AArch64_MemTests.cpp
  aarch64/AArch64_MopsTests.cpp
  aarch64/AArch64_MTETests.cpp
  aarch64/AArch64_PAuthTests.cpp
  aarch64/AArch64_RETTests.cpp
  aarch64/AArch64_SVELengthTests.cpp
  aarch64/AArch64_SVEStateTests.cpp
  aarch64/AArch64_SVEStoreTests.cpp
  aarch64/AArch64_StructReturnTests.cpp
  aarch64/AArch64_VariadicSaveAreaTests.cpp
  aarch64/AArch64_WSPTests.cpp
  aarch64/AArch64_MulDivTests.cpp
  aarch64/AArch64DivisionSemanticTests.cpp
  aarch64/AArch64_PipelineE2ETests.cpp
  aarch64/AArch64_FastClassifyParityTests.cpp
  aarch64/AArch64_NativeDecodeParityTests.cpp
  aarch64/AArch64_NativeDecodeParityControlTests.cpp
  aarch64/AArch64_NativeDecodeParityFPTests.cpp
  aarch64/AArch64_NativeDecodeParityLoadStoreTests.cpp
  aarch64/AArch64_NativeDecodeParitySweepTests.cpp
  arm32/ARM32_ArithTests.cpp
  arm32/ARM32_CallAbiTests.cpp
  arm32/ARM32_CarryTests.cpp
  arm32/ARM32_ControlTests.cpp
  arm32/ARM32_CoprocessorTests.cpp
  arm32/ARM32_StatusRegisterTests.cpp
  arm32/ARM32_ThreadPointerTests.cpp
  arm32/ARM32_APCSFrameTests.cpp
  arm32/ARM32_ExtendTests.cpp
  arm32/ARM32_IntrinsicsTests.cpp
  arm32/ARM32_LiteralPoolTests.cpp
  arm32/ARM32_LogicTests.cpp
  arm32/ARM32_MemTests.cpp
  arm32/ARM32_MulDivTests.cpp
  arm32/ARM32_ObjectImmediateTests.cpp
  arm32/ARM32_PipelineE2ETests.cpp
  arm32/ARM32_PredicatedStackTests.cpp
  arm32/ARM32_PredicationTests.cpp
  arm32/ARM32_ShiftTests.cpp
  arm32/ARM32_ThumbPCTests.cpp
  x86/X86NEWordTests.cpp
  x86_32/X86_32_ArithTests.cpp
  x86_32/X86_32_BitOpsTests.cpp
  x86_32/X86_32_CallAbiTests.cpp
  x86_32/X86_32_CarryTests.cpp
  x86_32/X86_32_CmovTests.cpp
  x86_32/X86_32_CmpxchgTests.cpp
  x86_32/X86_32_ControlTests.cpp
  x86_32/X86_32_DShiftTests.cpp
  x86_32/X86_32_FlagsTests.cpp
  x86_32/X86_32_FPTests.cpp
  x86_32/X86_32_HighCDataTests.cpp
  x86_32/X86_32_HighCSignednessTests.cpp
  x86_32/X86_32_HighCTruthTests.cpp
  x86_32/X86_32_LodsMiscTests.cpp
  x86_32/X86_32_LoopTests.cpp
  x86_32/X86_32_MiscTests.cpp
  x86_32/X86_32_MulDivTests.cpp
  x86_32/X86_32_NativeHostModeTests.cpp
  x86_32/X86_32_PipelineE2ETests.cpp
  x86_32/X86_32_PICLibraryTests.cpp
  x86_32/X86_32_GetPcThunkSourceTests.cpp
  x86_32/X86_32_RotateTests.cpp
  x86_32/X86_32_SetccTests.cpp
  x86_32/X86_32_SignExtTests.cpp
  x86_32/X86_32_StackTests.cpp
  x86_32/X86_32_StringTests.cpp
  x86_32/X86_32_X87FPUTests.cpp
  x86_32/X86_32_DebugHighCTests.cpp
  x86_32/X86_32_DebugParamTests.cpp
  x86_32/X86_32_FunctionDiscoveryTests.cpp
  x86_64/Win64FloatCallTests.cpp
  x86_64/X86_64_AdxMiscTests.cpp
  x86_64/X86_64_ArithTests.cpp
  x86_64/X86_64_BitOpsTests.cpp
  x86_64/X86_64_BMITests.cpp
  x86_64/X86_64_CallAbiTests.cpp
  x86_64/X86_64_CarryOpsTests.cpp
  x86_64/X86_64_CmpxchgTests.cpp
  x86_64/X86_64_CFGEntryTests.cpp
  x86_64/X86_64_ColdFragmentTests.cpp
  x86_64/X86_64_NoReturnCallTests.cpp
  x86_64/X86_64_PltStubTests.cpp
  x86_64/X86_64_ComputedGotoTests.cpp
  x86_64/X86_64_ControlFlowTests.cpp
  x86_64/X86_64_ControlSemanticsTests.cpp
  x86_64/X86_64_DoubleShiftTests.cpp
  x86_64/X86_64_DynamicStackTests.cpp
  x86_64/X86_64_ExtensionInvariantTests.cpp
  x86_64/X86_64_FlagOpsTests.cpp
  x86_64/X86_64_FlagsMiscTests.cpp
  x86_64/X86_64_FmaMiscTests.cpp
  x86_64/X86_64_FPConvertTests.cpp
  x86_64/X86_64_FrameAliasTests.cpp
  x86_64/X86_64_FramePointerWalkTests.cpp
  x86_64/X86_64_ImageTableTests.cpp
  x86_64/X86_64_ObjectExternTests.cpp
  x86_64/X86_64_IntrinsicsTests.cpp
  x86_64/X86_64_LodsMiscTests.cpp
  x86_64/X86_64_LoopBitTests.cpp
  x86_64/X86_64_LoopConditionTests.cpp
  x86_64/X86_64_MemAtomicTests.cpp
  x86_64/X86_64_MiscTests.cpp
  x86_64/X86_64_MulDivTests.cpp
  x86_64/X86_64_ObjectImmediateTests.cpp
  x86_64/X86_64_PartialRegisterTests.cpp
  x86_64/X86_64_PipelineE2ETests.cpp
  x86_64/X86_64_RclRcrTests.cpp
  x86_64/X86_64_RotateShiftTests.cpp
  x86_64/X86_64_SemanticE2ETests.cpp
  x86_64/X86_64_SetccCmovTests.cpp
  x86_64/X86_64_SignConvTests.cpp
  x86_64/X86_64_SignExtTests.cpp
  x86_64/X86_64_SSEAVXTests.cpp
  x86_64/X86_64_SSEFPTests.cpp
  x86_64/X86_64_SSEMiscTests.cpp
  x86_64/X86_64_SignedCompareTests.cpp
  x86_64/X86_64_StackMovTests.cpp
  x86_64/X86_64_StackMemorySemanticTests.cpp
  x86_64/X86_64_NativeHostModeTests.cpp
  x86_64/X86_64_StringOpsTests.cpp
  x86_64/X86_64_StructReturnTests.cpp
  x86_64/X86_64_X87FPUTests.cpp
  x86_64/X86_64_EVEXCompareTests.cpp
  x86_64/X86_64_WideISAStateTests.cpp
  x86_64/X86_64_TerminatorTests.cpp
  x86_64/X86_64_SwitchTests.cpp
  x86_64/X86_64_RoundTripTests.cpp
  x86_64/X86_64_DebugRecordTests.cpp
  x86_64/X86_64_DebugParamTests.cpp
  aarch64/AArch64_SwitchTests.cpp
  aarch64/AArch64_RoundTripTests.cpp
  arm32/ARM32_SwitchTests.cpp
  arm32/ARM32_RoundTripTests.cpp
  core/InstructionModeTests.cpp
  core/LowInstructionBoundaryTests.cpp
  core/LiftCommonTests.cpp
  core/LinuxSyscallTests.cpp
  core/SmcccCallTests.cpp
  core/FlagConditionTextTests.cpp
  core/RegisterPairCallTests.cpp
  core/TargetRegInfoSubRegTests.cpp
  core/MedSSACallClobberTests.cpp
  core/MedSSAMultiRootTests.cpp
  core/ObjCSourceTypeHintTests.cpp
  core/ReturnContractTests.cpp
  core/RegisterPairReturnTests.cpp
  core/IncomingHomeSourceTests.cpp
  core/MedPhiRecompositionTests.cpp
  core/MedImmutableTableScanTests.cpp
  core/SourceCallReturnTests.cpp
  core/SourceCallIntegerViewTests.cpp
  core/HighSSADefinitionTests.cpp
  core/HighEntryScratchStoreTests.cpp
  core/HighEntryStackOffsetsTests.cpp
  core/HighSourceRangeTests.cpp
  core/HighCParamUsageTests.cpp
  core/ObjCBlockCallHintTests.cpp
  core/HighFrameTemporaryTests.cpp
  x86_32/HighX86CallSetupTests.cpp
  core/HalfFMAHostTests.cpp
  core/HighControlFlowSemanticsTests.cpp
  core/SourceRegionsTests.cpp
  core/LowZeroIdiomTests.cpp
  ../backend/HighSwiftEmitterTests.cpp
  ../loader/SwiftMetadataTests.cpp
  ../loader/SwiftRuntimeSourceTests.cpp
  core/HighCPointerAddressTests.cpp
  core/SourceParameterPlacementTests.cpp
  core/IntegerCallArgumentsTests.cpp
  core/HighCIntegerWidthTests.cpp
  core/HighCDemandedBytesTests.cpp
  core/HighCArgumentValueTests.cpp
  core/HighCMemberValueTests.cpp
  core/CSourceDefinitionTests.cpp
  core/CStringCommentTests.cpp
  core/CSourcePresentationTests.cpp
  core/CImageObjectTests.cpp
  core/CSymbolNameTests.cpp
  sdk/SwiftSourceNamespaceTests.cpp
  sdk/SwiftSourceSignatureTests.cpp
  sdk/SwiftSourcePropertyTests.cpp
  sdk/SwiftRuntimeProjectionTests.cpp
  format/MachOARMHalfRelocationTests.cpp
  format/ARMObjectBranchTests.cpp
  format/DataSymbolBindingTests.cpp
  format/MachOARM64RelocationTests.cpp
  format/MachOI386RelocationTests.cpp
  format/MachOI386RelocationExternalTests.cpp
  format/MachOI386RelocationFixtureTests.cpp
  format/MachOI386RelocationPipelineTests.cpp
  format/MachOI386RelocationScatteredTests.cpp
  format/MachOFunctionListingTests.cpp
  format/FunctionDiscoveryAlignmentTests.cpp
  format/PEFunctionAddressTests.cpp
  format/FunctionDiscoveryCancellationTests.cpp
  format/ELFFunctionListingTests.cpp
  format/ELFWithoutSectionsTests.cpp
  format/ELFARM32ModeTests.cpp
  core/PathLeavesImageTests.cpp
  format/ELFObjectBranchRelocationTests.cpp
  format/DWARFCallTests.cpp
  format/ELFObjectDebugInfoTests.cpp
  format/COFFFunctionListingTests.cpp
  format/ImageStorageViewTests.cpp
  format/PDBCallTests.cpp
  format/PDBObjectTests.cpp
  format/PDBTypeTests.cpp
  format/RegistrationFunctionSelectionTests.cpp
  format/MachOLLVMNameBoundaryTests.cpp
  format/COFFImportStorageBoundaryTests.cpp
  format/COFFOrdinalImportTests.cpp
  format/LLVMImportVeneerBoundaryTests.cpp
  format/MachOPointerRelocationBoundaryTests.cpp
  format/COFFRelocatableAbsoluteRelocationTests.cpp
  format/NativePointerRelocationBoundaryTests.cpp
  format/PEImageBaseTests.cpp
  format/PointerRelocationBatchTests.cpp
  core/MedCallingConvTests.cpp
  core/MedCallingConvX86StackTests.cpp
  core/MedFPStackHomeTests.cpp
  core/FPParameterMaskTests.cpp
  core/MedDceImplicitSpTests.cpp
  core/MedCallLeftoversTests.cpp
  core/GoCallContractTests.cpp
  core/GoStackResultsTests.cpp
  core/GoFloatResultsTests.cpp
  core/MedPositionalCallArgumentsTests.cpp
  core/MedCallResultControlTests.cpp
  core/MedStackDeltaTests.cpp
  core/MedVariadicTests.cpp
  eh/COFFExceptionTests.cpp
  eh/COFFExceptionARM32UnwindTests.cpp
  eh/COFFExceptionARM64UnwindTests.cpp
  eh/COFFExceptionDelphiTests.cpp
  eh/COFFExceptionFH3Tests.cpp
  eh/COFFExceptionFH4Tests.cpp
  eh/COFFFH4EncodingTests.cpp
  eh/COFFExceptionGSTests.cpp
  eh/COFFExceptionIRTests.cpp
  eh/WindowsSEHFallbackTests.cpp
  eh/COFFExceptionNativeIRTests.cpp
  eh/COFFExceptionSEHTests.cpp
  eh/ELFARMEHABIPatchTests.cpp
  eh/ELFExceptionTests.cpp
  eh/ExceptionCFGSeedTests.cpp
  eh/ItaniumEHEmitterTests.cpp
  eh/ItaniumEHStructurerTests.cpp
  eh/MachOARM32TransactionTests.cpp
  eh/MachOCompactUnwindPatchTests.cpp
  eh/MachOExceptionPatchTests.cpp
  core/HighSymSimplifyTests.cpp
  core/HighFrameStoreForwardingTests.cpp
  core/HighDispatcherEntryTests.cpp
  core/HighSwitchFollowTests.cpp
  core/MedNoReturnTests.cpp
  core/InternalNoReturnTests.cpp
  core/ObjectExternTests.cpp
  core/HighCReturnJoinTests.cpp
  eh/RegistrationTryLevelTests.cpp
  eh/SEHRuntimeMemoryTests.cpp
  eh/SEHImageFormatTests.cpp
  eh/X64CRTFrameTests.cpp
  format/COFFARMFormatTests.cpp
  format/COFFARMFormatFragmentTests.cpp
  format/COFFARMFormatMalformedTests.cpp
  format/COFFARMHighCTests.cpp
  format/COFFARMPipelineTests.cpp
  format/COFFARMStackAnalysisTests.cpp
  arm32/FunctionDiscoveryThumbTests.cpp
  arm32/GameBoyAdvancePipelineTests.cpp
  core/NdOpEmulatorTests.cpp
  core/NdOpEmulatorBitOpsTests.cpp
  core/NdOpEmulatorMemoryTests.cpp
  core/CircleRangeTests.cpp
  core/JumpTableEnhancedTests.cpp
  core/JumpTableFiniteSelectorTests.cpp
  core/JumpTableJoinedGuardTests.cpp
  core/JumpTableFixedAddressTests.cpp
  core/JumpTableTwoLevelI386Tests.cpp
  core/JumpTableLinkedI386GOTTests.cpp
  core/JumpTableSharedAbsoluteTests.cpp
  core/ModuleJumpTableBudgetTests.cpp
  core/ModuleAdjacentTableTests.cpp
  core/JumpTableProposalLFPTests.cpp
  format/PatchFormatTests.cpp
  format/PatchFormatCOFFARMTests.cpp
  format/PatchFormatCOFFTests.cpp
  format/PatchFormatSectionTests.cpp
  format/PatchFormatXCallTests.cpp
  format/RuntimeMetadataTests.cpp
  format/TextSectionDetectionTests.cpp
)

# Keeps wide x86 architectural-state regressions independently runnable while
# AVX-512, AMX, and APX support is expanded in focused vertical slices.
add_neverd_unittest(NeverDX86WideISAStateTests
  x86_64/X86_64_WideISAStateTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86WideISAStateTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps APX MOVRS decode validation and architectural load semantics focused.
add_neverd_unittest(NeverDX86ApxMovrsTests
  x86_64/X86_64_APXMovrsTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86ApxMovrsTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps APX-EVEX KMOV raw/detail validation, extended addressing and concrete
# mask-register memory semantics independently runnable while preserving VEX.
add_neverd_unittest(NeverDX86APXKmovTests
  x86_64/X86_64_APXKmovTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86APXKmovTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps MPSADBW's lane-local immediate selection independently runnable
# through decode, lift, and strict concrete emulation.
add_neverd_unittest(NeverDX86MPSADBWStrictTests
  x86_64/X86_64_MPSADBWStrictTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86MPSADBWStrictTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Exact EVEX VDBPSADBW decode, lift, immediate, lane and writemask semantics.
add_neverd_unittest(NeverDX86VDBPSADBWStrictTests
  x86_64/X86_64_VDBPSADBWStrictTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86VDBPSADBWStrictTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Safety boundary for AVX-512 floating-point control instructions whose
# immediate, masking, scalar merge, broadcast, or SAE semantics are not yet
# representable exactly in LowIR.
add_neverd_unittest(NeverDX86EVEXFPControlGuardTests
  x86_64/X86_64_EVEXFPControlGuardTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86EVEXFPControlGuardTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDX86FourFMAExactTests
  x86_64/X86_64_FourFMAExactTests.cpp
  LINK_COMPONENTS Decode Lift Loader
)
target_include_directories(NeverDX86FourFMAExactTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS}
)

# Exact AVX-512 4VNNIW VP4DPWSSD/SSDS tuple, source-block, mask and
# per-iteration integer accumulation semantics.
add_neverd_unittest(NeverDX86VP4DPWTests
  x86_64/X86_64_VP4DPWTests.cpp
  LINK_COMPONENTS Decode Lift Loader
)
target_include_directories(NeverDX86VP4DPWTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS}
)

# Runs MOVDIR64B through decode, lift, and strict memory-state emulation,
# including its read-before-write, alignment and 64-byte atomicity contract.
add_neverd_unittest(NeverDX86MOVDIR64BStateTests
  x86_64/X86_64_MOVDIR64BStateTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86MOVDIR64BStateTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps opaque system-memory side effects independently runnable through
# decode, lift and strict fail-closed emulation without executing host state.
add_neverd_unittest(NeverDX86InstructionCoverageTests
  x86_64/X86InstructionCoverageTests.cpp
  LINK_COMPONENTS Decode Lift Loader)
target_compile_definitions(NeverDX86InstructionCoverageTests PRIVATE
  NEVERD_X86_MC_DIRECTORY="${CMAKE_SOURCE_DIR}/third_party/capstone/suite/MC/X86")

add_neverd_unittest(NeverDX86SHA512Tests
  x86_64/X86SHA512Tests.cpp
  LINK_COMPONENTS Decode Lift Loader)

add_neverd_unittest(NeverDX86VectorEncodingModeTests
  x86_64/X86VectorEncodingModeTests.cpp
  LINK_COMPONENTS Decode Lift Loader)

add_neverd_unittest(NeverDX86FPEncodingTests
  x86_64/X86FPEncodingTests.cpp
  LINK_COMPONENTS Decode Lift Loader)

add_neverd_unittest(NeverDX86SystemStateTests
  x86_64/X86SystemStateTests.cpp
  LINK_COMPONENTS Decode Lift Loader)

add_neverd_unittest(NeverDX86NonlocalControlTests
  x86/X86NonlocalControlTests.cpp
  LINK_COMPONENTS Pipeline BackendC)

add_neverd_unittest(NeverDX86TransactionBeginTests
  x86/X86TransactionBeginTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX86TransactionBeginTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)

add_neverd_unittest(NeverDX86SkinitTests
  x86/X86SkinitTests.cpp
  x86/X86SkinitCallTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX86SkinitTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)

add_neverd_unittest(NeverDX86LockedLogicTests
  x86/X86LockedLogicTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX86LockedLogicTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)

add_neverd_unittest(NeverDX86TBMTests
  x86/X86TBMTests.cpp
  LINK_COMPONENTS Decode Lift Loader)

add_neverd_unittest(NeverDX86BEXTRTests
  x86/X86BEXTRTests.cpp
  LINK_COMPONENTS Decode Lift Loader)

add_neverd_unittest(NeverDX86ADXTests
  x86/X86ADXTests.cpp
  LINK_COMPONENTS Decode Lift Loader)

add_neverd_unittest(NeverDX86BMI2Tests
  x86/X86BMI2Tests.cpp
  LINK_COMPONENTS Decode Lift Loader)

add_neverd_unittest(NeverDX86BMILogicTests
  x86/X86BMILogicTests.cpp
  LINK_COMPONENTS Decode Lift Loader)

add_neverd_unittest(NeverDX86BitCountTests
  x86/X86BitCountTests.cpp
  LINK_COMPONENTS Decode Lift Loader)

add_neverd_unittest(NeverDX86MpxContextTests
  x86/X86MpxContextTests.cpp
  x86/X86MpxMemoryTests.cpp
  LINK_COMPONENTS IRLowValidation)

add_neverd_unittest(NeverDX86MpxEncodingTests
  x86/X86MpxEncodingTests.cpp
  x86/X86MpxExecutionTests.cpp
  x86/X86MpxAddressFaultTests.cpp
  LINK_COMPONENTS Decode Lift Loader)

add_neverd_unittest(NeverDX86LegacyAdmissionTests
  x86/X86LegacyAdmissionTests.cpp
  LINK_COMPONENTS Decode Lift Loader)

add_neverd_unittest(NeverDX86VirtualizationTests
  x86_64/X86VirtualizationTests.cpp
  LINK_COMPONENTS Decode Lift Loader)

add_neverd_unittest(NeverDX86KvmSourceTests
  x86/X86KvmSourceTests.cpp
  LINK_COMPONENTS BackendC CodeGen)

add_neverd_unittest(NeverDX86VmfuncSourceTests
  x86/X86VmfuncSourceTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)

add_neverd_unittest(NeverDX86SnpSourceTests
  x86/X86SnpSourceTests.cpp
  LINK_COMPONENTS BackendC CodeGen)

add_neverd_unittest(NeverDX86VirtualizationSourceTests
  TIMEOUT 300
  NO_PRETTY_VALUES
  x86_64/X86VirtualizationSourceTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_compile_definitions(NeverDX86VirtualizationSourceTests PRIVATE
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}"
  NEVERD_TEST_IR_CLANG="${NEVERD_IR_TEST_CLANG_EXECUTABLE}")

add_neverd_unittest(NeverDX86BoundedLeafTests
  x86/X86BoundedLeafTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)

add_neverd_unittest(NeverDX86AsmFlagsTests
  x86/X86AsmFlagsTests.cpp
  LINK_COMPONENTS BackendC CodeGen)

add_neverd_unittest(NeverDX86PortSourceTests
  x86/X86PortSourceTests.cpp
  LINK_COMPONENTS BackendC)

add_neverd_unittest(NeverDX86CompressExpandSourceTests
  x86/X86CompressExpandSourceTests.cpp
  x86/X86NativeMemoryCarrierTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)

add_neverd_unittest(NeverDX86CompactSegmentTests
  x86/X86CompactSegmentTests.cpp
  x86/X86PackedSourceConstantsTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX86CompactSegmentTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)

add_neverd_unittest(NeverDX86FourSourceSourceTests
  x86/X86FourSourceSourceTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)

add_neverd_unittest(NeverDX86FourSourceSegmentTests
  TIMEOUT 300
  x86/X86FourSourceSegmentTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX86FourSourceSegmentTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)

add_neverd_unittest(NeverDX86APXAtomicSourceTests
  x86/X86APXAtomicSourceTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)

add_neverd_unittest(NeverDX86AtomicSegmentTests
  x86/X86AtomicSegmentTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX86AtomicSegmentTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)

add_neverd_unittest(NeverDX86LegacyEncodingSourceTests
  x86/X86APXAtomicSourceTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_compile_definitions(NeverDX86LegacyEncodingSourceTests PRIVATE
  NEVERD_TEST_LEGACY_ATOMIC=1
)

add_neverd_unittest(NeverDX86StackFrameTests
  x86/X86StackFrameTests.cpp
  x86_64/X86_64_StackMemorySemanticTests.cpp
  LINK_COMPONENTS Pipeline Symbolic
)
target_compile_definitions(NeverDX86StackFrameTests PRIVATE
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}"
  NEVERD_BINARY="$<TARGET_FILE:neverd>"
  TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_dependencies(NeverDX86StackFrameTests neverd)

add_neverd_unittest(NeverDX86HleSourceTests
  x86/X86HleSourceTests.cpp
  LINK_COMPONENTS BackendC CodeGen)

add_neverd_unittest(NeverDX86RepStateTests
  x86/X86RepStateTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)

add_neverd_unittest(NeverDX86SystemSideeffectTests
  x86_64/X86_64_SystemSideeffectTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86SystemSideeffectTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps restartable AMX tile-state semantics independently runnable through
# decode, lift, and strict concrete emulation.
add_neverd_unittest(NeverDX86AMXStateTests
  x86_64/X86_64_AMXStateTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86AMXStateTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Pins the LLVM boundary independently from concrete AMX emulation: legacy
# value transfers remain guarded; native bank operations retain exact shapes.
add_neverd_unittest(NeverDX86AMXLLVMGuardTests
  x86_64/X86_64_AMXLLVMGuardTests.cpp

  LINK_COMPONENTS
  BackendLLVM
  LibC
  Lift
)

target_include_directories(NeverDX86AMXLLVMGuardTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDX86AMXAddressTests
  x86_64/X86AMXAddressTests.cpp

  LINK_COMPONENTS BackendLLVM BackendC Decode Lift Loader
)
target_include_directories(NeverDX86AMXAddressTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Pins exact 128/256/512-bit memory transfer behavior independently of the
# aggregate lift suite, including fault atomicity and address wrap rejection.
add_neverd_unittest(NeverDNdOpEmulatorTests
  core/NdOpEmulatorTests.cpp
  core/NdOpEmulatorBitOpsTests.cpp
  core/NdOpEmulatorMemoryTests.cpp
  LINK_COMPONENTS IRLow Lift Loader Symbolic)

add_neverd_unittest(NeverDNdOpEmulatorWideMemoryTests
  core/NdOpEmulatorWideMemoryTests.cpp

  LINK_COMPONENTS
  IRLow
  Lift
  Loader
)

target_include_directories(NeverDNdOpEmulatorWideMemoryTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps legacy x86 memory RMW instructions fault-atomic through decode, lift,
# and strict concrete emulation, including the 128-bit CMPXCHG16B contract.
add_neverd_unittest(NeverDX86LegacyAtomicSemanticTests
  x86_64/X86_64_LegacyAtomicSemanticTests.cpp

  LINK_COMPONENTS
  Decode
  IRLow
  Lift
  Loader
)

target_include_directories(NeverDX86LegacyAtomicSemanticTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDX86NeutralAtomicSourceTests
  x86_64/X86_64_NeutralAtomicSourceTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)

# Keeps legacy aligned SIMD loads and stores fault-atomic, with architectural
# address-width wrapping and explicit FS/GS bases in strict emulation.
add_neverd_unittest(NeverDX86LegacyAlignedMoveTests
  x86_64/X86_64_LegacyAlignedMoveTests.cpp
  LINK_COMPONENTS Decode IRLow Lift Loader
)

target_include_directories(NeverDX86LegacyAlignedMoveTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps EVEX compare semantics independently runnable while each predicate and
# masking rule is validated end to end through decode, lift, and emulation.
add_neverd_unittest(NeverDX86EVEXCompareTests
  x86_64/X86_64_EVEXCompareTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86EVEXCompareTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Exact EVEX floating-point compare predicate, K-result, masking, scalar and
# exception-state semantics, plus the compiled-backend safety boundary.
add_neverd_unittest(NeverDX86EVEXFPCompareTests
  x86_64/X86_64_EVEXFPCompareTests.cpp

  LINK_COMPONENTS
  BackendLLVM
  Decode
  LibC
  Lift
  Loader
)

target_include_directories(NeverDX86EVEXFPCompareTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps EVEX two-table permutation semantics independently runnable through
# decode, lift, and strict concrete emulation.
add_neverd_unittest(NeverDX86EVEXTablePermuteTests
  x86_64/X86_64_EVEXTablePermuteTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86EVEXTablePermuteTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps legal EVEX masked-memory and broadcast forms independently runnable
# through decode, lift, and strict concrete emulation.
add_neverd_unittest(NeverDX86EVEXMemoryBroadcastTests
  x86_64/X86_64_EVEXMemoryBroadcastTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86EVEXMemoryBroadcastTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps EVEX pairwise integer multiply memory and writemask semantics
# independently runnable through decode, lift, and strict concrete emulation.
add_neverd_unittest(NeverDX86EVEXPairwiseMulMemoryTests
  x86_64/X86_64_EVEXPairwiseMulMemoryTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86EVEXPairwiseMulMemoryTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps scalar EVEX broadcast mask, memory-suppression, and register-source
# semantics independently runnable through decode, lift, and strict emulation.
add_neverd_unittest(NeverDX86EVEXScalarBroadcastTests
  x86_64/X86_64_EVEXScalarBroadcastTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86EVEXScalarBroadcastTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps APX extensions of existing EVEX GPR and ordinary address operands
# independently runnable through decode, lift, and strict concrete emulation.
add_neverd_unittest(NeverDX86APXEVEXExistingGprTests
  x86_64/X86_64_APXEVEXExistingGprTests.cpp

  LINK_COMPONENTS
  BackendC
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86APXEVEXExistingGprTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps EVEX mask-producing test instructions independently runnable across
# register, fault-suppressed memory, and scalar-broadcast forms.
add_neverd_unittest(NeverDX86EVEXMaskTestMemoryTests
  x86_64/X86_64_EVEXMaskTestMemoryTests.cpp

  LINK_COMPONENTS
  Decode
  IRLow
  Lift
  Loader
)

target_include_directories(NeverDX86EVEXMaskTestMemoryTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Runs EVEX packed floating-point arithmetic through decode, lift, and concrete
# LowIR emulation without coupling the coverage to the broad lift test binary.
add_neverd_unittest(NeverDX86EVEXFloatArithTests
  x86_64/X86_64_EVEXFloatArithTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86EVEXFloatArithTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps legal EVEX packed floating-point memory and broadcast forms
# independently runnable through decode, lift, and strict concrete emulation.
add_neverd_unittest(NeverDX86EVEXFloatMemoryTests
  x86_64/X86_64_EVEXFloatMemoryTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86EVEXFloatMemoryTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Runs the FMA3 family through decode, lift, and concrete LowIR emulation so
# operand ordering, fused rounding, and EVEX destination rules stay observable.
add_neverd_unittest(NeverDX86EVEXFMATests
  x86_64/X86_64_EVEXFMATests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86EVEXFMATests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps mask/vector conversion semantics independently runnable across every
# AVX-512 vector length and element width.
add_neverd_unittest(NeverDX86EVEXMaskConversionTests
  x86_64/X86_64_EVEXMaskConversionTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86EVEXMaskConversionTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Runs every EVEX narrowing family through decode, lift, and concrete LowIR
# emulation across all legal source widths and register writemask modes.
add_neverd_unittest(NeverDX86EVEXNarrowTests
  x86_64/X86_64_EVEXNarrowTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86EVEXNarrowTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Runs EVEX VSIB gather/scatter through decode, lift, and concrete masked
# memory emulation, including suppression and restartable partial progress.
add_neverd_unittest(NeverDX86EVEXVSIBTests
  x86_64/X86_64_EVEXVSIBTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86EVEXVSIBTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Runs EVEX masked unaligned vector moves through decode, lift, and strict
# memory emulation without coupling fault-suppression coverage to broad tests.
add_neverd_unittest(NeverDX86EVEXMaskedMoveTests
  x86_64/X86_64_EVEXMaskedMoveTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86EVEXMaskedMoveTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps EVEX tuple broadcasts and lane insert/extract semantics independently
# runnable through decode, lift, and strict concrete emulation.
add_neverd_unittest(NeverDX86EVEXLaneMoveTests
  x86_64/X86_64_EVEXLaneMoveTests.cpp
  x86_64/X86_64_EVEXUnmaskedMemoryTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86EVEXLaneMoveTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps APX stack encodings independently runnable through decode, lift, and
# strict concrete memory emulation.
add_neverd_unittest(NeverDX86APXStackTests
  x86_64/X86_64_APXStackTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86APXStackTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps APX SETcc/SETZUcc register-width and byte-memory semantics independently
# runnable through decode, lift, and strict concrete emulation.
add_neverd_unittest(NeverDX86APXSetccTests
  x86_64/X86_64_APXSetccTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86APXSetccTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps APX conditional-faulting move semantics independently runnable through
# decode, lift, and strict concrete memory emulation.
add_neverd_unittest(NeverDX86APXCFCmovTests
  x86_64/X86_64_APXCFCmovTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86APXCFCmovTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps APX NDD CMOV's three-operand selection and ordinary faulting-load
# behavior independently runnable through decode, lift, and strict emulation.
add_neverd_unittest(NeverDX86APXNddCMovTests
  x86_64/X86_64_APXNddCMovTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86APXNddCMovTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps APX conditional TEST source-condition, default-flag, width and
# ordinary faulting-load semantics independently runnable through strict
# concrete emulation.
add_neverd_unittest(NeverDX86APXCTestTests
  x86_64/X86_64_APXCTestTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86APXCTestTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps APX conditional CMP source-condition, full subtraction flags, default
# flags, operand-order and ordinary faulting-load semantics independently
# runnable through strict concrete emulation.
add_neverd_unittest(NeverDX86APXCCmpTests
  x86_64/X86_64_APXCCmpTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86APXCCmpTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps APX-promoted BMI/BMI2/ADX operand roles, NF/NDD flags and ordinary
# memory-fault ordering independently runnable through strict emulation.
add_neverd_unittest(NeverDX86APXBMISemanticTests
  x86_64/X86_64_APXBMISemanticTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86APXBMISemanticTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps APX RAO and CMPccXADD atomic memory, condition, flag and fault-commit
# semantics independently runnable through decode, lift and strict emulation.
add_neverd_unittest(NeverDX86APXAtomicSemanticTests
  x86_64/X86_64_APXAtomicSemanticTests.cpp

  LINK_COMPONENTS
  Decode
  IRMed
  Lift
  Loader
)

target_include_directories(NeverDX86APXAtomicSemanticTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDX86CarryArithmeticFlagTests
  x86_64/X86_64_CarryArithmeticFlagTests.cpp
  LINK_COMPONENTS Decode Lift Loader
)

add_neverd_unittest(NeverDX86UndefinedEffectsTests
  x86_64/X86_64_PreservedStateTests.cpp
  x86_64/X86_64_UndefinedEffectsTests.cpp
  x86_64/X86_64_ShiftUndefinedEffectsTests.cpp
  x86_64/X86_64_DoubleShiftUndefinedEffectsTests.cpp
  x86_64/X86_64_BitTestUndefinedEffectsTests.cpp
  x86_64/X86_64_XaddAuditTests.cpp
  x86_64/X86_64_LegacyVectorMoveAuditTests.cpp
  x86_64/X86_64_ArithmeticUndefinedAuditTests.cpp
  x86_64/X86_64_PackedSelectionAuditTests.cpp
  LINK_COMPONENTS Decode Lift Loader Symbolic
)

add_neverd_unittest(NeverDX86DecodeDetailTests
  x86_64/X86_64_DisplacementDetailTests.cpp
  x86_64/X86_64_PrefixLimitTests.cpp
  LINK_COMPONENTS Decode Lift Loader
)

add_neverd_unittest(NeverDX86LogicIdentityTests
  x86_64/X86_64_LogicIdentityTests.cpp
  LINK_COMPONENTS Decode Lift Loader
)

add_neverd_unittest(NeverDX86NoIndexAddressTests
  x86_64/X86_64_NoIndexAddressTests.cpp
  LINK_COMPONENTS Decode Lift Loader
)

# Keeps APX promoted NDD dataflow and NF flag suppression independently
# runnable through decode, lift, and strict concrete emulation.
add_neverd_unittest(NeverDX86APXNddNfSemanticTests
  x86_64/X86_64_APXNddNfSemanticTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86APXNddNfSemanticTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps EVEX packed integer/float conversions independently runnable through
# decode, lift, and strict concrete emulation.
add_neverd_unittest(NeverDX86EVEXPackedConvertTests
  x86_64/X86_64_EVEXPackedConvertTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86EVEXPackedConvertTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps same-width EVEX dword conversion memory and broadcast semantics
# independently runnable through decode, lift, and strict concrete emulation.
add_neverd_unittest(NeverDX86EVEXDwordConvertMemoryTests
  x86_64/X86_64_EVEXDwordConvertMemoryTests.cpp

  LINK_COMPONENTS
  Decode
  Lift
  Loader
)

target_include_directories(NeverDX86EVEXDwordConvertMemoryTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps LLVM lowering of packed conversion scalar lanes independently runnable.
add_neverd_unittest(NeverDX86EVEXPackedConvertEmitterTests
  x86_64/X86_64_EVEXPackedConvertEmitterTests.cpp

  LINK_COMPONENTS
  LLVMFloatConvertLowering
)

target_include_directories(NeverDX86EVEXPackedConvertEmitterTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDX86EVEXCompressExpandMemoryTests
  x86_64/X86_64_EVEXCompressExpandMemoryTests.cpp
  LINK_COMPONENTS Decode Lift Loader
)
target_include_directories(NeverDX86EVEXCompressExpandMemoryTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})

add_neverd_unittest(NeverDX86EVEXCryptoTests
  x86_64/X86_64_EVEXCryptoTests.cpp

  LINK_COMPONENTS
  BackendC
  BackendLLVM
  Decode
  LibC
  Lift
  Loader
)
target_include_directories(NeverDX86EVEXCryptoTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})

# Prebuilt LLVM packages ship libraries only.  Point HighC syntax checks at
# that tree's clang when it exists; otherwise use the host compiler that
# configured the build so CI does not try to exec `/clang`.
set(_neverd_bundled_clang
    "${LLVM_TOOLS_BINARY_DIR}/clang${CMAKE_EXECUTABLE_SUFFIX}")
if(EXISTS "${_neverd_bundled_clang}")
  set(_neverd_test_clang "${_neverd_bundled_clang}")
else()
  find_program(_neverd_test_clang NAMES clang)
  if(NOT _neverd_test_clang AND CMAKE_C_COMPILER)
    set(_neverd_test_clang "${CMAKE_C_COMPILER}")
  endif()
endif()

target_compile_definitions(NeverDX86EVEXCryptoTests PRIVATE
  NEVERD_TEST_CLANG="${_neverd_test_clang}"
)

target_compile_definitions(NeverDLiftTests PRIVATE
  NEVERD_BINARY="$<TARGET_FILE:neverd>"
  NEVERD_C_SUPPORT_DIR="${CMAKE_SOURCE_DIR}/resources/c-support"
  NEVERD_RUNTIME_FIXTURE_COMPILER="${NEVERD_HOST_RUNTIME_FIXTURE_COMPILER_EXECUTABLE}"
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}"
  NEVERD_TEST_IR_CLANG="${NEVERD_IR_TEST_CLANG_EXECUTABLE}"
  TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
  TEST_OBJ_DIR="${CMAKE_CURRENT_BINARY_DIR}"
  NEVERD_BINARY_CORPUS_ROOT="${NEVERD_BINARY_CORPUS_ROOT}"
)

target_include_directories(NeverDLiftTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_SOURCE_DIR}/include
  ${CMAKE_SOURCE_DIR}/lib/pipeline
  ${CMAKE_SOURCE_DIR}/lib/loader/COFF/unwind
  ${LLVM_INCLUDE_DIRS}
)
target_link_libraries(NeverDLiftTests PRIVATE LLVMAsmParser)

add_neverd_unittest(NeverDHighVariableIdentityTests
  core/HighVariableIdentityTests.cpp
  LINK_COMPONENTS IRHigh)

add_neverd_unittest(NeverDHighSymSimplifyTests
  core/HighSymSimplifyTests.cpp
  LINK_COMPONENTS BackendC Solver)

add_neverd_unittest(NeverDJumpTableTests
  core/JumpTableAddressTests.cpp
  core/JumpTableCOFFBaseTests.cpp
  core/JumpTableCOFFNarrowGuardTests.cpp
  core/JumpTableCOFFThreadedSwitchTests.cpp
  core/JumpTableCOFFJoinedTwoLevelTests.cpp
  core/GuardExpressionTests.cpp
  core/AffineFrameStateTests.cpp
  core/ResolverBlockMemoTests.cpp
  core/ResolverGraphCacheTests.cpp
  core/ResolverDefinitionCacheTests.cpp
  core/ResolverMemoryDefinitionCacheTests.cpp
  core/ResolverPendingWalksTests.cpp
  core/ResolverLaneViewTests.cpp
  core/ResolverPointLookupTests.cpp
  core/ResolverValueSourcesTests.cpp
  core/JumpTableCountLaneTests.cpp
  core/IndirectJumpScopeTests.cpp
  core/IndirectTailFrameTests.cpp
  core/JumpTableEnhancedTests.cpp
  core/JumpTableFiniteSelectorTests.cpp
  core/JumpTableJoinedGuardTests.cpp
  core/JumpTableFixedAddressTests.cpp
  core/JumpTableTwoLevelI386Tests.cpp
  core/JumpTableLinkedI386GOTTests.cpp
  core/JumpTableSharedAbsoluteTests.cpp
  core/ModuleJumpTableBudgetTests.cpp
  core/ModuleAdjacentTableTests.cpp
  core/JumpTableProposalLFPTests.cpp
  LINK_COMPONENTS Pipeline Support
)
target_compile_definitions(NeverDJumpTableTests PRIVATE
  NEVERD_BINARY="$<TARGET_FILE:neverd>"
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}"
  TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
  TEST_OBJ_DIR="${CMAKE_CURRENT_BINARY_DIR}"
)
target_include_directories(NeverDJumpTableTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/include
  ${CMAKE_SOURCE_DIR}/lib/ir/low
  ${CMAKE_SOURCE_DIR}/lib/pipeline ${LLVM_INCLUDE_DIRS})
add_dependencies(NeverDJumpTableTests neverd)

# Run source call ABI, binding, and emitted-code checks without rebuilding the
# complete fixture inventory during mobile decompiler development.
set(NEVERD_OBJC_TEST_CLANG_EXECUTABLE "${NEVERD_TEST_CLANG_EXECUTABLE}" CACHE FILEPATH
  "Clang driver for native Objective-C projection fixtures and their C++ callers")
if(NEVERD_OBJC_TEST_CLANG_EXECUTABLE)
  set_property(SOURCE sdk/ObjCSourceProjectionTests.cpp APPEND PROPERTY
    COMPILE_DEFINITIONS NEVERD_OBJC_TEST_CLANG="${NEVERD_OBJC_TEST_CLANG_EXECUTABLE}")
endif()

# Each fixture registers itself with GoogleTest when its object is linked.
add_library(NeverDObjCSourceCallObjects OBJECT
  ../loader/SwiftOpaqueValueEffectTests.cpp
  ../loader/SwiftValueWitnessCallTests.cpp
  ../loader/SwiftVirtualCallTests.cpp
  core/ObjCCategoryTests.cpp
  core/SourceABITests.cpp
  core/AdjacentCallTests.cpp
  core/MedConstantPropagationTests.cpp
  core/JumpTableTargetOwnerTests.cpp
  core/SourceAggregateTests.cpp
  core/ObjCProtocolTests.cpp
  core/ObjCPropertyTests.cpp
  core/NativeSourceHintsTests.cpp
  core/SwiftFunctionSymbolTests.cpp
  core/SourceRegisterCopyTests.cpp
  core/SourceFrameAnalysisTests.cpp
  core/NativeFloatingReturnProofTests.cpp
  core/NativeBooleanResultProofTests.cpp
  core/SwiftBooleanRuntimeCandidateTests.cpp
  format/ImmutableChainedValueTests.cpp
  core/ObjCStorageTests.cpp
  core/ObjCBlocksTests.cpp
  core/ObjCCallHintTests.cpp
  core/SwiftFieldReceiverTests.cpp
  core/ObjCScrollViewCallTests.cpp
  core/ObjCViewControllerCallTests.cpp
  core/ObjCIOSSDKCallTests.cpp
  core/SwiftTypeNameCallTests.cpp
  core/SwiftNSCoderCallTests.cpp
  core/SwiftCombineCallTests.cpp
  core/SwiftConcurrencyCallTests.cpp
  core/SwiftCoreGraphicsCallTests.cpp
  core/SwiftStringValueCallTests.cpp
  core/SwiftStaticStringCallTests.cpp
  core/ObjCSentinelCallTests.cpp
  core/DarwinAccelerateSourceCallTests.cpp
  core/DarwinUIKitSourceCallTests.cpp
  core/HighCSourceCallTests.cpp
  sdk/ObjCBlockSourceTests.cpp
  sdk/ObjCSourceBindingTests.cpp
  sdk/ObjCSwiftOnceSourceTests.cpp
  sdk/ObjCSuperGetterSourceTests.cpp
  sdk/ObjCMetadataFactorySourceTests.cpp
  sdk/ObjCMergedSetterSourceTests.cpp
  sdk/ObjCImmutableStringCallbackSourceTests.cpp
  sdk/ObjCSwiftBooleanSourceTests.cpp
  sdk/ObjCSourceProjectionTests.cpp
  sdk/SwiftABIProjectionPlanTests.cpp
)
target_compile_features(NeverDObjCSourceCallObjects PRIVATE cxx_std_20)
target_link_libraries(NeverDObjCSourceCallObjects PRIVATE
  NeverDBackendC NeverDPipeline GTest::gtest)
target_include_directories(NeverDObjCSourceCallObjects PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)
target_compile_definitions(NeverDObjCSourceCallObjects PRIVATE
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}"
)
set_target_properties(NeverDObjCSourceCallObjects PROPERTIES FOLDER "NeverD/Tests")
target_sources(NeverDLiftTests PRIVATE $<TARGET_OBJECTS:NeverDObjCSourceCallObjects>)
add_neverd_unittest(NeverDObjCSourceCallTests
  $<TARGET_OBJECTS:NeverDObjCSourceCallObjects>
  LINK_COMPONENTS BackendC Pipeline
)
if(MSVC)
  target_compile_options(NeverDObjCSourceCallObjects PRIVATE /bigobj)
  target_compile_options(NeverDLiftTests PRIVATE /bigobj)
  # JumpTableEnhancedTests.cpp outgrows the default section limit here too.
  target_compile_options(NeverDJumpTableTests PRIVATE /bigobj)
endif()

# Run instruction provenance and shared entry/frame checks without the full
# aggregate lift fixture inventory.
add_neverd_unittest(NeverDLowInstructionBoundaryTests
  core/LowInstructionBoundaryTests.cpp
  LINK_COMPONENTS BackendC BackendLLVM Pipeline
)
target_include_directories(NeverDLowInstructionBoundaryTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})
target_compile_definitions(NeverDLowInstructionBoundaryTests PRIVATE
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")

# Calls into a function's own body: push-and-jump lifting and the proof that a
# return never pops an address the function pushed itself.
add_neverd_unittest(NeverDOwnInteriorCallTests
  core/OwnInteriorCallTests.cpp
  LINK_COMPONENTS BackendC BackendLLVM Pipeline
)
target_include_directories(NeverDOwnInteriorCallTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})
target_compile_definitions(NeverDOwnInteriorCallTests PRIVATE
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")

add_neverd_unittest(NeverDWasmRecoveryTests
  wasm/WasmRecoveryTests.cpp
  LINK_COMPONENTS BackendC Pipeline)
target_include_directories(NeverDWasmRecoveryTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)
target_compile_definitions(NeverDWasmRecoveryTests PRIVATE
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")

add_neverd_unittest(NeverDCILRecoveryTests
  cil/CILRecoveryTests.cpp
  LINK_COMPONENTS BackendC Pipeline)
target_compile_definitions(NeverDCILRecoveryTests PRIVATE
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")

add_neverd_unittest(NeverDSysVCallContractTests
  core/SysVCallContractTests.cpp
  "${CMAKE_SOURCE_DIR}/lib/sdk/capi/LocalTypesDebugContext.cpp"
  LINK_COMPONENTS BackendC BackendLLVM Pipeline Types
)
target_include_directories(NeverDSysVCallContractTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS}
  "${CMAKE_SOURCE_DIR}/lib/sdk/capi")
target_compile_definitions(NeverDSysVCallContractTests PRIVATE
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
if(APPLE OR WIN32)
  target_compile_definitions(NeverDSysVCallContractTests PRIVATE
    NEVERD_TEST_GETTEXT_INCLUDE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/host-gettext")
endif()

add_neverd_unittest(NeverDIntegerCallArgumentsTests
  core/IntegerCallArgumentsTests.cpp
  LINK_COMPONENTS IR
)
target_include_directories(NeverDIntegerCallArgumentsTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})

add_neverd_unittest(NeverDNativeCallSignatureTests
  core/NativeCallSignatureTests.cpp
  LINK_COMPONENTS BackendC BackendLLVM Pipeline
  TIMEOUT 600
)
target_include_directories(NeverDNativeCallSignatureTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})
target_compile_definitions(NeverDNativeCallSignatureTests PRIVATE
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")

add_neverd_unittest(NeverDCallArgumentRecoveryTests
  core/CallArgumentRecoveryTests.cpp
  LINK_COMPONENTS IR
)
target_include_directories(NeverDCallArgumentRecoveryTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})

add_neverd_unittest(NeverDMedParameterEntryTests
  core/MedParameterEntryTests.cpp
  LINK_COMPONENTS IR
)

add_neverd_unittest(NeverDRecordCallContractTests
  core/RecordCallContractTests.cpp
  "${CMAKE_SOURCE_DIR}/lib/sdk/capi/LocalTypesDebugContext.cpp"
  LINK_COMPONENTS BackendC BackendLLVM Pipeline Types
)
target_include_directories(NeverDRecordCallContractTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS}
  "${CMAKE_SOURCE_DIR}/lib/sdk/capi")
target_compile_definitions(NeverDRecordCallContractTests PRIVATE
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")

add_neverd_unittest(NeverDAAPCS64CallContractTests
  core/AAPCS64CallContractTests.cpp
  LINK_COMPONENTS BackendC BackendLLVM Loader Pipeline
  # One case compiles and runs 144 source/ABI variants (455s on macOS).
  TIMEOUT 600
)
target_include_directories(NeverDAAPCS64CallContractTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})
target_compile_definitions(NeverDAAPCS64CallContractTests PRIVATE
  NEVERD_C_SUPPORT_DIR="${CMAKE_SOURCE_DIR}/resources/c-support")

add_neverd_unittest(NeverDSourceImageBytesTests
  core/SourceImageBytesTests.cpp
  LINK_COMPONENTS IR Loader Symbolic)

add_neverd_unittest(NeverDMedPositionalCallArgumentsTests
  core/MedPositionalCallArgumentsTests.cpp
  LINK_COMPONENTS BackendC BackendLLVM Pipeline)

add_neverd_unittest(NeverDMedCallResultControlTests
  core/MedCallResultControlTests.cpp
  LINK_COMPONENTS BackendC BackendLLVM Pipeline)

add_neverd_unittest(NeverDAArch64SystemCallSetupTests
  core/AArch64SystemCallSetupTests.cpp
  LINK_COMPONENTS BackendC Loader Pipeline
)
target_include_directories(NeverDAArch64SystemCallSetupTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})

add_neverd_unittest(NeverDWin64CallContractTests
  core/MedCallLeftoversTests.cpp
  core/FloatingCallLeftoversTests.cpp
  x86_64/Win64CallContractTests.cpp
  LINK_COMPONENTS BackendC BackendLLVM Pipeline
  # The largest native source/ABI matrix takes 575 seconds on macOS.
  TIMEOUT 900
)
target_include_directories(NeverDWin64CallContractTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})

add_neverd_unittest(NeverDX64DispatchFrameSourceTests
  x86_64/X64DispatchFrameSourceTests.cpp
  LINK_COMPONENTS BackendC BackendLLVM Pipeline
)
target_include_directories(NeverDX64DispatchFrameSourceTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS}
  ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(NeverDX64DispatchFrameSourceTests PRIVATE
  NEVERD_BINARY="$<TARGET_FILE:neverd>"
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}"
  TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

add_neverd_unittest(NeverDSourceEntryBindingTests
  core/IncomingHomeSourceTests.cpp
  core/LowScalarConstantTests.cpp
  core/SourceFrameAnalysisTests.cpp
  core/SourceABITests.cpp
  core/SourceParameterPlacementTests.cpp
  core/ObjCSourceTypeHintTests.cpp
  core/HighCSourceCallTests.cpp
  core/NativeSourceHintsTests.cpp
  LINK_COMPONENTS BackendC BackendLLVM Pipeline
)
target_include_directories(NeverDSourceEntryBindingTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})
target_compile_definitions(NeverDSourceEntryBindingTests PRIVATE
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")

add_neverd_unittest(NeverDI386CallContractTests
  core/I386CallContractTests.cpp
  LINK_COMPONENTS BackendC BackendLLVM Pipeline
)
target_include_directories(NeverDI386CallContractTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})

add_neverd_unittest(NeverDHighExprUseCountsTests
  core/HighExprUseCountsTests.cpp
  LINK_COMPONENTS BackendC)

# Exercise shared source control-flow and SSA invariants independently of the
# aggregate lift inventory when fixing mobile source reconstruction.
add_neverd_unittest(NeverDHighControlFlowTests
  core/CProjectionIdentifierTests.cpp
  core/HighControlFlowSemanticsTests.cpp
  core/SourceRegionsTests.cpp
  core/HighFrameStoreForwardingTests.cpp
  core/HighDispatcherEntryTests.cpp
  core/HighSwitchFollowTests.cpp
  core/HighIntegerSignednessTests.cpp
  core/HighNarrowLocalsTests.cpp
  core/HighValueForwardTests.cpp
  core/HighCIntegerConversionTests.cpp
  core/HighSSADefinitionTests.cpp
  core/HighEntryScratchStoreTests.cpp
  core/HighEntryStackOffsetsTests.cpp
  core/HighSourceRangeTests.cpp
  core/HighFrameTemporaryTests.cpp
  x86_32/HighX86CallSetupTests.cpp
  eh/WindowsSEHFallbackTests.cpp
  LINK_COMPONENTS
  BackendC
)
target_include_directories(NeverDHighControlFlowTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDSourceRegionProjectionTests
  NO_PRETTY_VALUES
  core/SourceRegionProjectionTests.cpp
  LINK_COMPONENTS BackendC BackendLLVM Loader Pipeline
)
target_include_directories(NeverDSourceRegionProjectionTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})
if(NEVERD_TEST_CLANG_EXECUTABLE)
  target_compile_definitions(NeverDSourceRegionProjectionTests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
endif()

# Keeps ARM64 Mach-O object relocation arithmetic and pair validation focused
# without relinking the aggregate lift suite during local iterations.
add_neverd_unittest(NeverDMachOARM64RelocationTests
  format/MachOARM64RelocationTests.cpp

  LINK_COMPONENTS
  Loader
)

target_include_directories(NeverDMachOARM64RelocationTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps strict embedded-signature parsing and automatic ad-hoc re-sign
# eligibility independently runnable.  The real arm64 fixture is a linker
# generated SHA-256 CodeDirectory and therefore exercises LLVM's Mach-O view
# in addition to the deliberately malformed synthetic containers.
add_neverd_unittest(NeverDMachOSignaturePolicyTests
  format/MachOSignaturePolicyTests.cpp

  LINK_COMPONENTS
  CodeGen
)

target_compile_definitions(NeverDMachOSignaturePolicyTests PRIVATE
  NEVERD_MACHO_SIGNATURE_FIXTURE="${CMAKE_SOURCE_DIR}/unittests/safety/fixtures/binaries/safety_cases_macho_arm64"
)

target_include_directories(NeverDMachOSignaturePolicyTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDMachOSignerTests
  format/MachOSignerTests.cpp

  LINK_COMPONENTS
  CodeGen
)

target_compile_definitions(NeverDMachOSignerTests PRIVATE
  NEVERD_MACHO_SIGNATURE_FIXTURE="${CMAKE_SOURCE_DIR}/unittests/safety/fixtures/binaries/safety_cases_macho_arm64"
)

target_include_directories(NeverDMachOSignerTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDPESignaturePolicyTests
  format/PESignaturePolicyTests.cpp

  LINK_COMPONENTS
  CodeGen
)

target_include_directories(NeverDPESignaturePolicyTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

target_link_libraries(NeverDLiftTests PRIVATE
  NeverDBackendC
  NeverDBackendSwift
  NeverDBackendLLVM
  NeverDCodeGen
  NeverDDecode
  NeverDIRLow
  NeverDLibC
  NeverDLoader
  NeverDLift
  NeverDPipeline
  NeverDSupport
  NeverDDebugInfo
  NeverDTypes
)

add_neverd_unittest(NeverDWindowsEHMetadataEncoderTests
  eh/WindowsEHMetadataEncoderTests.cpp
  eh/RegistrationCxxUnwindTests.cpp

  LINK_COMPONENTS
  WindowsEHMetadata
)

add_neverd_unittest(NeverDReturnContractTests
  core/ReturnContractTests.cpp
  LINK_COMPONENTS Pipeline
)

add_neverd_unittest(NeverDSourceCallIntegerViewTests
  core/SourceCallIntegerViewTests.cpp
  LINK_COMPONENTS BackendC BackendLLVM Loader Pipeline
)
target_include_directories(NeverDSourceCallIntegerViewTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})
target_compile_definitions(NeverDSourceCallIntegerViewTests PRIVATE
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")

add_neverd_unittest(NeverDSourceStackSpillObserverTests
  core/SourceStackSpillObserverTests.cpp
  LINK_COMPONENTS BackendC BackendLLVM Loader Pipeline
)
target_include_directories(NeverDSourceStackSpillObserverTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})
target_compile_definitions(NeverDSourceStackSpillObserverTests PRIVATE
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")

add_neverd_unittest(NeverDNoReturnTests
  core/MedNoReturnTests.cpp
  core/InternalNoReturnTests.cpp

  LINK_COMPONENTS
  IRLow
  IRMed
)

add_neverd_unittest(NeverDRegistrationStateTests
  eh/RegistrationStateTests.cpp
  eh/RegistrationCxxCookieStateTests.cpp
  eh/RegistrationDispatchTests.cpp
  eh/RegistrationDispatchBindingTests.cpp
  eh/RegistrationOrdinaryFinallyTests.cpp
  eh/RegistrationSEHInvocationTests.cpp
  eh/RegistrationSEHExceptionTests.cpp
  eh/RegistrationSEHThreadTests.cpp
  eh/RegistrationJumpStateTests.cpp
  eh/RegistrationStartupInfoStateTests.cpp
  eh/RegistrationHeapStateTests.cpp
  eh/RegistrationSynchronizationStateTests.cpp
  eh/RegistrationMultiStateJumpTests.cpp
  eh/RegistrationReplacementJumpTests.cpp
  eh/RegistrationPrivateCallStateTests.cpp
  eh/RegistrationBoundCallStateTests.cpp
  eh/RegistrationJumpTestUtils.cpp
  eh/RegistrationFilterStateTests.cpp
  eh/RegistrationFilterTestUtils.cpp
  eh/RegistrationCallbackLoopTests.cpp
  eh/RegistrationFilterJumpTests.cpp
  eh/RegistrationSEHTryLevelTests.cpp
  eh/RegistrationLocalUnwindTests.cpp
  eh/RegistrationScalarCallStateTests.cpp
  eh/RegistrationRuntimeMemberStateTests.cpp
  eh/RegistrationMemberArgumentStateTests.cpp
  eh/RegistrationInitializerStateTests.cpp
  eh/RegistrationStateTestUtils.cpp
  eh/RegistrationCxxContinuationTests.cpp
  eh/RegistrationCxxSearchTests.cpp
  eh/RegistrationCatchContextTests.cpp
  eh/RegistrationCatchStackTests.cpp
  eh/RegistrationRethrowStateTests.cpp
  eh/RegistrationRuntimeThrowStateTests.cpp
  eh/RegistrationRealignedStateTests.cpp
  eh/RegistrationRealignedTestUtils.cpp
  eh/RegistrationCallbackStateTests.cpp
  eh/RegistrationFrameMemoryTests.cpp
  eh/RegistrationFrameSnapshotTests.cpp
  eh/RegistrationFrameScalarTests.cpp
  eh/RegistrationIncomingAliasTests.cpp

  LINK_COMPONENTS
  IRRegistrationState
  IR
)

add_neverd_unittest(NeverDExceptionEdgeTests
  eh/ExceptionCFGSeedTests.cpp
  eh/RegistrationEdgeTests.cpp
  LINK_COMPONENTS IRLow
)

add_neverd_unittest(NeverDRegistrationEHTests
  eh/RegistrationConditionalCxxTests.cpp
  eh/RegistrationEH4WrapperTests.cpp
  eh/RegistrationPrologueSavesTests.cpp
  eh/RegistrationTryLevelTests.cpp
  eh/RegistrationSEHPrivateCallTests.cpp

  LINK_COMPONENTS
  IRLow
  IRMed
  IRHigh
  Pipeline
)

add_neverd_unittest(NeverDRegistrationSEH4EntryTests
  eh/RegistrationSEH4SharedTests.cpp
  LINK_COMPONENTS IRLow
)

add_neverd_unittest(NeverDWindowsRegistrationFrameTests
  eh/WindowsRegistrationFrameTests.cpp
  eh/WindowsRegistrationFrameLayoutTests.cpp
  eh/WindowsRegistrationCxxFrameTests.cpp
  eh/RegistrationCallbackStackFlowTests.cpp

  LINK_COMPONENTS
  Support
  WindowsRegistrationFrame
)

add_neverd_unittest(NeverDWindowsRegistrationRealignedTests
  eh/WindowsRegistrationRealignedTests.cpp
  eh/WindowsRegistrationRealignedNativeTests.cpp
  eh/WindowsRegistrationMultipleCatchTests.cpp
  eh/WindowsRegistrationNestedTryTests.cpp
  eh/RegistrationObjectTests.cpp
  eh/RegistrationThrowObjectTests.cpp
  eh/RegistrationCopyTests.cpp
  eh/RegistrationInitializerTests.cpp
  eh/RegistrationInitializerGraphTests.cpp
  eh/RegistrationObjectGraphTests.cpp
  eh/RegistrationRuntimeMemberTests.cpp
  eh/RegistrationMemberCalleeTests.cpp
  eh/RegistrationMemberArgumentTests.cpp
  eh/WindowsRegistrationCatchContextTests.cpp
  eh/RegistrationSourceReceiptTestUtils.cpp
  eh/RegistrationCleanupTestUtils.cpp
  eh/RegistrationNestedTryTestUtils.cpp
  eh/RegistrationRethrowTestUtils.cpp
  eh/RegistrationDirectThrowTestUtils.cpp
  eh/RegistrationInitializerTestUtils.cpp
  eh/RegistrationThrowHighCTests.cpp
  eh/RegistrationMultipleCatchTestUtils.cpp
  eh/WindowsRegistrationFixedTests.cpp
  eh/WindowsRegistrationDirectNativeTests.cpp
  eh/WindowsRegistrationHighCallbackTests.cpp
  eh/RegistrationCxxCatchTestUtils.cpp
  eh/RegistrationCxxIncomingTestUtils.cpp
  eh/WindowsRegistrationIncomingTests.cpp
  eh/RegistrationCxxContinuationTestUtils.cpp

  LINK_COMPONENTS
  IRHigh
  BackendC
  BackendLLVM
  CodeGen
)

add_neverd_unittest(NeverDWindowsRegistrationNativeTests
  eh/WindowsRegistrationNativeTests.cpp
  eh/WindowsRegistrationCleanupOnlyTests.cpp
  eh/RegistrationLocalUnwindBridgeTests.cpp
  eh/RegistrationLocalUnwindNativeTests.cpp
  eh/RegistrationSEHReturnTests.cpp
  eh/RegistrationSEHParentExitTests.cpp
  eh/RegistrationSEHRegisterInputTests.cpp
  eh/RegistrationSEHParentExitIRMutations.cpp
  eh/RegistrationSEHRegisterIRMutations.cpp
  eh/RegistrationSEHCallbackTests.cpp
  eh/RegistrationSEHStateStoreTests.cpp
  eh/RegistrationSEHExceptionNativeTests.cpp
  eh/RegistrationSEHThreadNativeTests.cpp
  eh/RegistrationSEHJumpNativeTests.cpp
  eh/RegistrationSEHJumpStateNativeTests.cpp
  eh/RegistrationSEHJumpCaptureNativeTests.cpp
  eh/RegistrationSEHJumpABITests.cpp
  eh/RegistrationCookieABITests.cpp
  eh/RegistrationSEH4PhysicalTests.cpp
  eh/RegistrationCopyEdgeTests.cpp
  eh/RegistrationRecoveredCopyTests.cpp
  eh/RegistrationSEHBoundNativeTests.cpp
  eh/RegistrationSEHRuntimeNativeTests.cpp
  eh/RegistrationSEHSynchronizationNativeTests.cpp
  eh/RegistrationSEHBoundSourceTests.cpp
  eh/RegistrationSEHBoundCookieTests.cpp
  eh/RegistrationSEHDynamicScopeTests.cpp
  eh/RegistrationSEHScopeStateTests.cpp
  eh/RegistrationSEHFinallyResultTests.cpp
  eh/RegistrationSEHStateNativeTests.cpp
  eh/RegistrationSEHStateDispatchTests.cpp
  eh/RegistrationSEHCopyIRMutations.cpp
  eh/RegistrationSEHFinallyIRMutations.cpp
  eh/RegistrationSEHPersonalityTests.cpp
  eh/RegistrationSEHFrameProofTests.cpp
  eh/RegistrationSEHScalarSpillTests.cpp
  eh/RegistrationSEHNullAccessTests.cpp
  eh/RegistrationCxxContinuationTestUtils.cpp
  eh/RegistrationCallTests.cpp
  eh/RegistrationImportABITests.cpp
  eh/RegistrationCalleeRecursionTests.cpp
  eh/RegistrationOpaqueStackTests.cpp
  eh/RegistrationCleanupABITests.cpp
  eh/RegistrationRealignedCleanupABITests.cpp
  eh/RegistrationEntryABITests.cpp
  eh/RegistrationEntryLayoutTests.cpp
  eh/RegistrationRealignedLayoutTests.cpp
  eh/RegistrationInstructionRangeTests.cpp
  eh/RegistrationRuntimePointerTests.cpp
  eh/RegistrationHandlerReferenceTests.cpp
  eh/RegistrationFrameTaintTests.cpp
  eh/RegistrationInitializerFrameTests.cpp
  eh/RegistrationRuntimeMemberFrameTests.cpp
  eh/RegistrationFrameStoresTests.cpp
  eh/RegistrationFrameLifetimeTests.cpp
  eh/RegistrationSEHRuntimeFrameTests.cpp
  eh/RegistrationImageProofTests.cpp
  eh/RegistrationImagePrefixTests.cpp
  eh/RegistrationCookieProofTests.cpp
  eh/RegistrationCookieFrameTests.cpp
  eh/RegistrationCxxCookieBindingsTests.cpp
  eh/RegistrationCxxCallEffectsTests.cpp
  eh/RegistrationCxxGuardedFrameTests.cpp
  eh/RegistrationFrameXorTests.cpp
  eh/RegistrationFrameBitsTests.cpp
  eh/RegistrationPHICopyTests.cpp
  eh/RegistrationSEHPHICopyTests.cpp
  eh/RegistrationStackCopyTests.cpp
  eh/COFFTrampolineRegionTests.cpp
  eh/RegistrationReliftTests.cpp
  eh/RegistrationSourceReceiptTestUtils.cpp
  eh/RegistrationCodeRangeTests.cpp
  eh/RegistrationRethrowTests.cpp

  LINK_COMPONENTS
  BackendLLVM
  CodeGen
)

target_include_directories(NeverDWindowsEHMetadataEncoderTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDWindowsMixedRegistrationTests
  eh/WindowsMixedRegistrationTests.cpp
  LINK_COMPONENTS
  Pipeline
  BackendLLVM
  CodeGen
)

if(TARGET neverd)
  add_dependencies(NeverDLiftTests neverd)
endif()

# Keep C pointer and integer projection regressions independently runnable.
add_neverd_unittest(NeverDHighCIntegerWidthTests
  core/HighCIntegerWidthTests.cpp
  LINK_COMPONENTS BackendC)
target_compile_definitions(NeverDHighCIntegerWidthTests PRIVATE
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")

add_neverd_unittest(NeverDCPointerProjectionTests
  core/HighCPointerAddressTests.cpp
  core/LLVMCFrameAccessTests.cpp
  LINK_COMPONENTS Pipeline BackendC
)
target_include_directories(NeverDCPointerProjectionTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
)
target_compile_definitions(NeverDCPointerProjectionTests PRIVATE
  NEVERD_BINARY="$<TARGET_FILE:neverd>"
  NEVERD_BINARY_CORPUS_ROOT="${NEVERD_BINARY_CORPUS_ROOT}"
  NEVERD_RUNTIME_FIXTURE_COMPILER="${NEVERD_HOST_RUNTIME_FIXTURE_COMPILER_EXECUTABLE}"
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}"
)
add_dependencies(NeverDCPointerProjectionTests neverd)

set(NEVERD_TEST_LINUX_X64_SYSROOT "" CACHE PATH
  "x86_64 glibc sysroot for POSIX source fixture checks")
if(WIN32 AND NOT NEVERD_TEST_LINUX_X64_SYSROOT)
  set(NEVERD_TEST_LINUX_X64_SYSROOT "${CMAKE_CURRENT_BINARY_DIR}/linux-x64-headers")
  set(prepare_headers "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/PrepareLinuxX64Headers.cmake")
  add_custom_command(
    OUTPUT "${NEVERD_TEST_LINUX_X64_SYSROOT}/headers.stamp"
    COMMAND "${CMAKE_COMMAND}" "-DSYSROOT=${NEVERD_TEST_LINUX_X64_SYSROOT}"
            -P "${prepare_headers}"
    DEPENDS "${prepare_headers}"
    COMMENT "Preparing x86_64 glibc headers for POSIX source fixtures"
    VERBATIM)
  add_custom_target(NeverDLinuxX64TestHeaders
    DEPENDS "${NEVERD_TEST_LINUX_X64_SYSROOT}/headers.stamp")
  add_dependencies(NeverDAAPCS64CallContractTests NeverDLinuxX64TestHeaders)
  add_dependencies(NeverDCPointerProjectionTests NeverDLinuxX64TestHeaders)
  add_dependencies(NeverDLiftTests NeverDLinuxX64TestHeaders)
  add_dependencies(NeverDSysVCallContractTests NeverDLinuxX64TestHeaders)
endif()
if(NEVERD_TEST_LINUX_X64_SYSROOT)
  set_property(SOURCE core/AAPCS64CallContractTests.cpp core/HighCPointerAddressTests.cpp
                      core/SysVCallContractTests.cpp APPEND PROPERTY
    COMPILE_DEFINITIONS NEVERD_TEST_LINUX_X64_SYSROOT="${NEVERD_TEST_LINUX_X64_SYSROOT}")
endif()
if(WIN32)
  target_compile_definitions(NeverDAAPCS64CallContractTests PRIVATE
    NEVERD_TEST_GETUID_INCLUDE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/host-getuid")
endif()

# Keep SEH continuation and handler projection regressions independently runnable.
add_neverd_unittest(NeverDCOFFExceptionIRTests
  eh/COFFExceptionIRTests.cpp
  LINK_COMPONENTS Pipeline BackendC
)
target_include_directories(NeverDCOFFExceptionIRTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
)
target_compile_definitions(NeverDCOFFExceptionIRTests PRIVATE
  NEVERD_RUNTIME_FIXTURE_COMPILER="${NEVERD_HOST_RUNTIME_FIXTURE_COMPILER_EXECUTABLE}"
)

# Windows termination handlers: the certified x64 establisher frame of an
# out-of-line __finally callback, the ARM parent registers it reads, and the
# bodies the C routes print from them.
add_neverd_unittest(NeverDSEHTerminationHandlerTests
  eh/SEHTerminationHandlerTests.cpp
  eh/SEHFilterValueTests.cpp
  eh/SEHCallbackMemoryTests.cpp
  eh/SEHExitRoutingTests.cpp
  eh/ARMSEHFinallyBodyTests.cpp
  eh/ARM64SEHLocalUnwindTests.cpp
  eh/ARMSEHLocalUnwindTests.cpp
  eh/SEHDefinitionOrderTests.cpp
  eh/SEHFaultCareTests.cpp
  eh/SEHHoldTests.cpp
  eh/ExceptionPadValueTests.cpp
  eh/SEHRangeExitTests.cpp
  eh/SEHSharedTryLayoutTests.cpp
  eh/TableSEHSourceScopeTests.cpp
  eh/X86RegistrationFrameCTests.cpp
  eh/X86SEHDisplayTests.cpp
  LINK_COMPONENTS Pipeline BackendC
)
target_include_directories(NeverDSEHTerminationHandlerTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_SOURCE_DIR}/lib/backend/c
  ${CMAKE_SOURCE_DIR}/lib/backend/llvm/eh
  ${CMAKE_SOURCE_DIR}/lib/ir/high/structure)
target_compile_definitions(NeverDSEHTerminationHandlerTests PRIVATE
  NEVERD_BINARY_CORPUS_ROOT="${NEVERD_BINARY_CORPUS_ROOT}")

# C++ landing pads in translated C: the values a pad reads, LLVM C's calls
# through the exception support routine, and the translated scalar fixture
# run against the original.
add_neverd_unittest(NeverDItaniumSourceEHTests
  eh/ItaniumSourceEHTests.cpp

  LINK_COMPONENTS Pipeline BackendC
  LINK_LIBS LLVMAsmParser LLVMObject
)
target_compile_definitions(NeverDItaniumSourceEHTests PRIVATE
  NEVERD_BINARY="$<TARGET_FILE:neverd>"
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
add_dependencies(NeverDItaniumSourceEHTests neverd)

# Runs C written as NeverD translates Go functions against the support
# library's Go panic, defer and recover routines; skips without a clang.
add_neverd_unittest(NeverDGoSupportTests
  eh/GoSupportTests.cpp

  LINK_COMPONENTS Support
)
target_compile_definitions(NeverDGoSupportTests PRIVATE
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}"
  NEVERD_C_SUPPORT_DIR="${CMAKE_SOURCE_DIR}/resources/c-support")

# Builds a Go program with the host's Go toolchain, translates its functions
# that defer, panic and recover to HighC and to LLVM C and runs that C against
# what the original prints; skips without go or clang, and off x86-64 Linux.
add_neverd_unittest(NeverDGoSourceEHTests
  eh/GoSourceEHTests.cpp

  LINK_COMPONENTS Support
  LINK_LIBS LLVMObject
  TIMEOUT 1800
)
target_compile_definitions(NeverDGoSourceEHTests PRIVATE
  NEVERD_BINARY="$<TARGET_FILE:neverd>"
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
add_dependencies(NeverDGoSourceEHTests neverd)

# Runs translated Microsoft C++ exception flow as x64 Windows programs under
# Wine; skips where clang, lld-link or Wine is missing.
add_neverd_unittest(NeverDMsvcSourceEHTests
  eh/MsvcSourceEHTests.cpp

  LINK_COMPONENTS Support
  LINK_LIBS LLVMObject
  TIMEOUT 1800
)
target_compile_definitions(NeverDMsvcSourceEHTests PRIVATE
  NEVERD_BINARY="$<TARGET_FILE:neverd>"
  NEVERD_C_SUPPORT_DIR="${CMAKE_SOURCE_DIR}/resources/c-support"
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
add_dependencies(NeverDMsvcSourceEHTests neverd)

# Exports whole x64 Windows programs with table SEH, builds them again from the
# C alone and runs both under Wine; skips where clang, lld-link or Wine is
# missing.
add_neverd_unittest(NeverDSEHSourceRunTests
  eh/SEHSourceRunTests.cpp

  LINK_COMPONENTS Support
  LINK_LIBS LLVMObject
  TIMEOUT 1800
)
target_compile_definitions(NeverDSEHSourceRunTests PRIVATE
  NEVERD_BINARY="$<TARGET_FILE:neverd>"
  NEVERD_SEH_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/eh/fixtures"
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
add_dependencies(NeverDSEHSourceRunTests neverd)

# Pins the format-neutral distinction between an explicitly returned semantic
# value producer and an incidental call result left in the native return
# register.  Keeping this focused avoids relinking the full lift suite.
add_neverd_unittest(NeverDLLVMCVoidAnalysisTests
  core/LLVMCVoidAnalysisTests.cpp

  LINK_COMPONENTS
  BackendC
)

add_neverd_unittest(NeverDImageAnalysisBoundaryTests
  core/MedConstantPropagationTests.cpp
  core/MedImmutableTableScanTests.cpp
  format/FunctionDiscoveryAlignmentTests.cpp
  format/PEFunctionAddressTests.cpp
  format/FunctionDiscoveryCancellationTests.cpp
  LINK_COMPONENTS IR Loader
)

target_include_directories(NeverDLLVMCVoidAnalysisTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)
if(NEVERD_TEST_CLANG_EXECUTABLE)
  target_compile_definitions(NeverDLLVMCVoidAnalysisTests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
endif()

add_neverd_unittest(NeverDLLVMMemoryAlignmentTests
  core/MedLLVMMemoryAlignmentTests.cpp
  LINK_COMPONENTS BackendLLVM
)

add_neverd_unittest(NeverDMedLLVMShiftTests
  core/MedLLVMShiftTests.cpp
  LINK_COMPONENTS IRMed BackendLLVM BackendC Pipeline
)
if(NEVERD_TEST_CLANG_EXECUTABLE)
  target_compile_definitions(NeverDMedLLVMShiftTests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
endif()

add_neverd_unittest(NeverDMedLLVMDirectDataTests
  core/MedLLVMDirectDataTests.cpp
  LINK_COMPONENTS BackendLLVM BackendC
  # Cross-format native execution matrices take up to 302s on macOS.
  TIMEOUT 600
)

add_neverd_unittest(NeverDMedLLVMDeadSlotsTests
  core/MedLLVMDeadSlotsTests.cpp
  LINK_COMPONENTS BackendLLVM
)
target_include_directories(NeverDMedLLVMDeadSlotsTests PRIVATE
  ${CMAKE_SOURCE_DIR}/lib/backend/llvm/emit
)

add_neverd_unittest(NeverDMedLLVMEntryParameterTests
  core/MedLLVMEntryParameterTests.cpp
  LINK_COMPONENTS BackendLLVM BackendC Pipeline
  # The entry-join matrix compiles and runs 72 programs (428s on macOS).
  TIMEOUT 600
)

add_neverd_unittest(NeverDRegistrationCallResultTests
  eh/RegistrationCallResultTests.cpp
  eh/RegistrationSEHLocalUnwindTests.cpp
  eh/RegistrationSEHRuntimeReturnTests.cpp
  eh/RegistrationSynchronizationABITests.cpp
  eh/RegistrationLLVMCallResultTests.cpp
  LINK_COMPONENTS IRMed BackendLLVM
)
target_include_directories(NeverDRegistrationCallResultTests PRIVATE
  ${CMAKE_SOURCE_DIR}/lib/backend/llvm/X86
)

target_include_directories(NeverDLLVMMemoryAlignmentTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDMedMutableSourceTests
  core/MedMutableSourceTests.cpp
  LINK_COMPONENTS Pipeline BackendLLVM BackendC IRMed
)
if(NEVERD_TEST_CLANG_EXECUTABLE)
  target_compile_definitions(NeverDMedMutableSourceTests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
endif()

add_neverd_unittest(NeverDLLVMCVectorTests
  core/LLVMCVectorTests.cpp
  LINK_COMPONENTS BackendC
)

target_include_directories(NeverDLLVMCVectorTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)
if(NEVERD_TEST_CLANG_EXECUTABLE)
  target_compile_definitions(NeverDLLVMCVectorTests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
endif()

add_neverd_unittest(NeverDLLVMCPhiTests
  core/LLVMCPhiTests.cpp
  core/LLVMCLongInitializerTests.cpp
  core/LLVMCNonHeaderRegionTests.cpp
  LINK_COMPONENTS BackendC
)

target_include_directories(NeverDLLVMCPhiTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)
if(NEVERD_TEST_CLANG_EXECUTABLE)
  target_compile_definitions(NeverDLLVMCPhiTests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
endif()

add_neverd_unittest(NeverDLLVMCScalarLoopRecoveryTests
  core/LLVMCScalarLoopRecoveryTests.cpp
  LINK_COMPONENTS BackendC
)
if(NEVERD_TEST_CLANG_EXECUTABLE)
  target_compile_definitions(NeverDLLVMCScalarLoopRecoveryTests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
endif()

add_neverd_unittest(NeverDDyldSharedCacheTests
  format/DyldSharedCacheTests.cpp
  LINK_COMPONENTS Loader Support
)

add_neverd_unittest(NeverDArm64eUnwindRecoveryTests
  aarch64/AArch64UnwindRecoveryTests.cpp
  LINK_COMPONENTS AArch64UnwindRecovery
)

add_neverd_unittest(NeverDArm64eLiftedImageTests
  aarch64/AArch64AsyncUnwindTests.cpp
  aarch64/AArch64LiftedLeafTests.cpp
  aarch64/AArch64SavedRegisterTests.cpp
  LINK_COMPONENTS CodeGen Pipeline AArch64UnwindRecovery
)

set(NEVERD_ARM64E_TEST_CLANG_EXECUTABLE
  "${NEVERD_TEST_CLANG_EXECUTABLE}" CACHE FILEPATH
  "Clang frontend for Darwin arm64e pointer authentication fixtures")
add_neverd_unittest(NeverDArm64eAnalysisTests
  ${CMAKE_SOURCE_DIR}/scripts/diagnostics/Arm64eOrderedQ.c
  aarch64/AArch64EntryABITests.cpp
  aarch64/AArch64AddressMemoryTests.cpp
  aarch64/AArch64RawSPProvenanceTests.cpp
  aarch64/AArch64PAuthSemanticTests.cpp
  aarch64/AArch64_FastClassifyParityTests.cpp
  format/MachOArm64eTests.cpp
  format/MachOArm64eDependencyTests.cpp
  format/MachOAuthenticatedNativeTests.cpp
  format/MachOBindingIdentityTests.cpp
  format/MachOThreadedBindTests.cpp
  NO_PRETTY_VALUES
  LINK_COMPONENTS BackendC BackendLLVM CodeGen Decode Lift Loader
  # Native memory projection matrices exceed the default 120s on macOS.
  TIMEOUT 600
)
target_include_directories(NeverDArm64eAnalysisTests PRIVATE
  ${CMAKE_SOURCE_DIR}/lib/backend)
target_compile_definitions(NeverDArm64eAnalysisTests PRIVATE
  NEVERD_ARM64E_TEST_HEADERS="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/arm64e")
set_property(SOURCE aarch64/AArch64AddressMemoryTests.cpp APPEND
  PROPERTY INCLUDE_DIRECTORIES "${CMAKE_SOURCE_DIR}/scripts/diagnostics")
if(NEVERD_TEST_CLANG_EXECUTABLE)
  target_compile_definitions(NeverDArm64eAnalysisTests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
endif()
if(NEVERD_ARM64E_TEST_CLANG_EXECUTABLE)
  set_property(SOURCE aarch64/AArch64PAuthSemanticTests.cpp APPEND
    PROPERTY COMPILE_DEFINITIONS
      NEVERD_PAUTH_TEST_CLANG="${NEVERD_ARM64E_TEST_CLANG_EXECUTABLE}")
endif()

add_neverd_unittest(NeverDAArch64SVEPredicateTests
  aarch64/AArch64SVEPredicateTests.cpp
  aarch64/AArch64SVEVectorTests.cpp
  LINK_COMPONENTS BackendC BackendLLVM CodeGen Decode IRHigh IRLow IRMed Lift Support
)
target_compile_definitions(NeverDAArch64SVEPredicateTests PRIVATE
  NEVERD_SVE_TEST_HEADERS="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/arm64e")
if(NEVERD_TEST_CLANG_EXECUTABLE)
  target_compile_definitions(NeverDAArch64SVEPredicateTests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
endif()

add_neverd_unittest(NeverDAArch64DivisionSemanticTests
  aarch64/AArch64DivisionSemanticTests.cpp
  LINK_COMPONENTS Decode IRLow Support
)
target_include_directories(NeverDAArch64DivisionSemanticTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDAArch64DecodeValidityTests
  aarch64/AArch64CarryDispatchTests.cpp
  aarch64/AArch64GuardCoverageTests.cpp
  aarch64/AArch64LinuxExceptionTests.cpp
  aarch64/AArch64DecodeOccurrenceTests.cpp
  aarch64/AArch64DecodeValidityTests.cpp
  aarch64/AArch64RegisterBitTransferTests.cpp
  aarch64/AArch64_NativeDecodeParityTests.cpp
  aarch64/AArch64_NativeDecodeParityControlTests.cpp
  aarch64/AArch64_NativeDecodeParityFPTests.cpp
  aarch64/AArch64_NativeDecodeParityLoadStoreTests.cpp
  aarch64/AArch64_NativeDecodeParitySweepTests.cpp
  LINK_COMPONENTS Decode IRLow Support
)

add_neverd_unittest(NeverDCMemoryCopyTests
  core/CMemoryCopyTests.cpp
  LINK_COMPONENTS BackendC
)
target_include_directories(NeverDCMemoryCopyTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})
if(NEVERD_TEST_CLANG_EXECUTABLE)
  target_compile_definitions(NeverDCMemoryCopyTests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
endif()

add_neverd_unittest(NeverDCValueAvailabilityTests
  core/CValueAvailabilityTests.cpp
  LINK_COMPONENTS BackendC
)
target_include_directories(NeverDCValueAvailabilityTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})

add_neverd_unittest(NeverDHighCValueAvailabilityTests
  core/HighCValueAvailabilityTests.cpp
  LINK_COMPONENTS BackendC
)
target_include_directories(NeverDHighCValueAvailabilityTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})
if(NEVERD_TEST_CLANG_EXECUTABLE)
  target_compile_definitions(NeverDHighCValueAvailabilityTests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
endif()

# The operand a trap, a breakpoint or a barrier keeps through the lift and
# both C routes (IntrinsicInstructionText.h).
add_neverd_unittest(NeverDMachineInstructionTextTests
  core/MachineInstructionTextTests.cpp
  LINK_COMPONENTS Decode Lift BackendC
)
target_include_directories(NeverDMachineInstructionTextTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDLLVMCValueTests
  core/LLVMCValueTests.cpp
  LINK_COMPONENTS BackendC
  # Native compiler/executable matrices take up to 249 seconds on macOS.
  TIMEOUT 600
)

target_include_directories(NeverDLLVMCValueTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)
if(NEVERD_TEST_CLANG_EXECUTABLE)
  target_compile_definitions(NeverDLLVMCValueTests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
endif()

# Keeps HighIR store-to-load forwarding resource bounds independently runnable
# without relinking the aggregate lift suite during local RED/GREEN iterations.
add_neverd_unittest(NeverDHighCStoreForwardingTests
  core/HighCStoreForwardingTests.cpp
  core/HighCDefinitionIndexTests.cpp

  LINK_COMPONENTS
  BackendC
)

target_include_directories(NeverDHighCStoreForwardingTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDLLVMCFrameMemoryTests
  core/LLVMCFrameMemoryTests.cpp
  LINK_COMPONENTS BackendC
)

add_neverd_unittest(NeverDLLVMCSourcePointerTests
  core/LLVMCSourcePointerTests.cpp
  LINK_COMPONENTS BackendC
)
target_include_directories(NeverDLLVMCSourcePointerTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS}
)
if(NEVERD_TEST_CLANG_EXECUTABLE)
  target_compile_definitions(NeverDLLVMCSourcePointerTests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
endif()

target_include_directories(NeverDLLVMCFrameMemoryTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Keeps the COFF exception-metadata authentication contract independently
# runnable during RED/GREEN iterations of the patch planner.
add_neverd_unittest(NeverDCOFFExceptionPatchTests
  eh/COFFExceptionPatchTests.cpp

  LINK_COMPONENTS
  BackendLLVM
  CodeGen
  LibC
  Lift
)

target_include_directories(NeverDCOFFExceptionPatchTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

if(UNIX AND NOT APPLE)
  target_link_libraries(NeverDCOFFExceptionPatchTests PRIVATE
    "-Wl,--start-group"
    "$<TARGET_FILE:NeverDIR>"
    "$<TARGET_FILE:NeverDLift>"
    "-Wl,--end-group"
  )
endif()

# Pins the source-EH-to-native-rewrite contract without relinking the large
# lift suite. The emitter creates the source contract, and the format installers
# are the public fail-closed boundary under test.
add_neverd_unittest(NeverDNativeExceptionRewriteContractTests
  eh/DwarfEHFrameTests.cpp
  eh/AArch64DwarfRewriteTests.cpp
  eh/ELFExceptionTests.cpp
  eh/ELFSectionPatchTests.cpp
  eh/ELFSourceRelocationsTests.cpp
  eh/ELFSourceSymbolsTests.cpp
  eh/MachOARM32TransactionTests.cpp
  eh/MachOCompactUnwindPatchTests.cpp
  eh/MachOExceptionPatchTests.cpp
  eh/MachONativeInplaceTests.cpp
  eh/NativeExceptionRewriteContractTests.cpp
  eh/PatchStorageTests.cpp
  eh/ReplacementIRTests.cpp
  eh/SourcePatchBindingsTests.cpp
  eh/RewriteFunctionProvenanceTests.cpp
  eh/CompiledSEHStateWriteTests.cpp

  LINK_COMPONENTS
  BackendC
  BackendLLVM
  CodeGen
  LibC
  Lift
  Pipeline
)

target_include_directories(NeverDNativeExceptionRewriteContractTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# NeverDIR holds function pointers into register-name tables implemented by
# NeverDLift.  CMake may place or deduplicate a repeated NeverDLift before the
# transitive NeverDIR archive, so give one-pass Unix linkers an explicit rescan
# group containing the exact two archive files.
if(UNIX AND NOT APPLE)
  target_link_libraries(NeverDNativeExceptionRewriteContractTests PRIVATE
    "-Wl,--start-group"
    "$<TARGET_FILE:NeverDIR>"
    "$<TARGET_FILE:NeverDLift>"
    "-Wl,--end-group"
  )
endif()

# Keeps Mach-O patch symbol selection independent from the full lift suite.
add_neverd_unittest(NeverDMachOSymbolResolutionTests
  format/MachOSymbolResolutionTests.cpp

  LINK_COMPONENTS
  CodeGen
  Loader
)

target_include_directories(NeverDMachOSymbolResolutionTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${CMAKE_SOURCE_DIR}/lib/backend/codegen/MachO
  ${LLVM_INCLUDE_DIRS}
)

# Pins the format-native Mach-O name to canonical LLVM-global boundary without
# relinking the full lift suite during local RED/GREEN iterations.  The same TU
# is also listed in NeverDLiftTests above so the aggregate inventory owns it.
add_neverd_unittest(NeverDMachOLLVMNameBoundaryTests
  format/MachOLLVMNameBoundaryTests.cpp

  LINK_COMPONENTS
  BackendLLVM
  LibC
  Lift
)

target_include_directories(NeverDMachOLLVMNameBoundaryTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Pins persistent memory-operation callsite identity at the public LLVM
# emitter boundary without relinking the aggregate lift suite during TDD.
add_neverd_unittest(NeverDSafetyCallsiteMetadataTests
  core/SafetyCallsiteMetadataTests.cpp

  LINK_COMPONENTS
  BackendLLVM
  LibC
  Lift
)

target_include_directories(NeverDSafetyCallsiteMetadataTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Pins exact import-veneer identity at the loader-to-LLVM code-pointer
# boundary without relinking the aggregate lift suite during local iterations.
add_neverd_unittest(NeverDLLVMImportVeneerBoundaryTests
  format/COFFImportStorageBoundaryTests.cpp
  format/LLVMImportVeneerBoundaryTests.cpp

  LINK_COMPONENTS
  BackendLLVM
  LibC
  Lift
  Loader
)

target_include_directories(NeverDLLVMImportVeneerBoundaryTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDRelocatedLiteralTests
  format/RelocatedLiteralTests.cpp
  LINK_COMPONENTS Loader BackendLLVM LibC Lift
)

add_neverd_unittest(NeverDRelocatedFunctionEntryTests
  format/COFFJumpTableEvidenceTests.cpp
  format/COFFMinGWStyleTablesTests.cpp
  format/RelocatedFunctionEntryTests.cpp
  format/COFFIndexedTableTests.cpp
  format/PointerRelocationBatchTests.cpp
  LINK_COMPONENTS IRLow BackendLLVM LibC Lift Pipeline
)

# Pins Mach-O bind/rebase pointer provenance and its LLVM relocation boundary
# without relinking the full lift suite during local RED/GREEN iterations.
add_neverd_unittest(NeverDMachOPointerRelocationBoundaryTests
  format/MachOPointerRelocationBoundaryTests.cpp
  format/ImmutableChainedValueTests.cpp

  LINK_COMPONENTS
  BackendLLVM
  Decode
  LibC
  Lift
  Loader
  Pipeline
)

if(MSVC)
  # Release builds of the pointer-boundary cases exceed standard COFF sections.
  target_compile_options(NeverDMachOPointerRelocationBoundaryTests PRIVATE /bigobj)
endif()

target_include_directories(NeverDMachOPointerRelocationBoundaryTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Pins the format-neutral full-pointer relocation contract at both public
# loader and end-to-end LLVM lift boundaries without relinking the aggregate
# lift suite during RED/GREEN iterations.
add_neverd_unittest(NeverDNativePointerRelocationBoundaryTests
  format/COFFRelocatableAbsoluteRelocationTests.cpp
  format/NativePointerRelocationBoundaryTests.cpp

  LINK_COMPONENTS
  Support
  BackendC
  BackendLLVM
  Types

  LINK_LIBS LLVMAsmParser
)

target_compile_definitions(NeverDNativePointerRelocationBoundaryTests PRIVATE
  NEVERD_BINARY="$<TARGET_FILE:neverd>"
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}"
  TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
  TEST_OBJ_DIR="${CMAKE_CURRENT_BINARY_DIR}"
)

target_include_directories(NeverDNativePointerRelocationBoundaryTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

add_dependencies(NeverDNativePointerRelocationBoundaryTests neverd)

# Pins `__ImageBase` for a PE image's own headers across the loader, both C
# routes, LLVM IR and patching without relinking the aggregate lift suite.
add_neverd_unittest(NeverDPEImageBaseTests
  format/PEImageBaseTests.cpp

  LINK_COMPONENTS
  Support
  Loader
  CodeGen
)

target_compile_definitions(NeverDPEImageBaseTests PRIVATE
  NEVERD_BINARY="$<TARGET_FILE:neverd>"
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}"
  TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
  TEST_OBJ_DIR="${CMAKE_CURRENT_BINARY_DIR}"
)

target_include_directories(NeverDPEImageBaseTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

add_dependencies(NeverDPEImageBaseTests neverd)

add_neverd_unittest(NeverDDataSymbolBindingTests
  format/DataSymbolBindingTests.cpp

  LINK_LIBS LLVMAsmParser
  LINK_COMPONENTS
  Support
  BackendC
  BackendLLVM
  Types
  Pipeline
)

target_compile_definitions(NeverDDataSymbolBindingTests PRIVATE
  NEVERD_BINARY="$<TARGET_FILE:neverd>"
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}"
  TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
  TEST_OBJ_DIR="${CMAKE_CURRENT_BINARY_DIR}"
)

target_include_directories(NeverDDataSymbolBindingTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

add_dependencies(NeverDDataSymbolBindingTests neverd)

add_neverd_unittest(NeverDMBASourceTests
  core/MBASourceTests.cpp
  LINK_LIBS LLVMSupport
)
target_include_directories(NeverDMBASourceTests PRIVATE ${LLVM_INCLUDE_DIRS})
add_neverd_unittest(NeverDMedStackAlignmentTests
  core/MedStackAlignmentTests.cpp
  LINK_COMPONENTS IRMed
)
add_neverd_unittest(NeverDMedPrologueSavesTests
  core/MedPrologueSavesTests.cpp
  LINK_COMPONENTS IRMed
)
add_neverd_unittest(NeverDMedProbingLoadsTests
  core/MedProbingLoadsTests.cpp
  LINK_COMPONENTS IRMed
)
add_neverd_unittest(NeverDMedFrameRegionsTests
  core/MedFrameRegionsTests.cpp
  LINK_COMPONENTS IRMed
)
add_neverd_unittest(NeverDFrameSizeTests
  core/DebugFrameNameTests.cpp
  core/FrameSizeTests.cpp
  LINK_COMPONENTS Support
)
target_include_directories(NeverDFrameSizeTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(NeverDFrameSizeTests PRIVATE
  TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
  NEVERD_BINARY="$<TARGET_FILE:neverd>"
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
add_dependencies(NeverDFrameSizeTests neverd)
add_neverd_unittest(NeverDLLVMFrameRegionsTests
  core/LLVMPrivateFrameRegionsTests.cpp
  LINK_COMPONENTS BackendC LLVMMemoryAnalysis
  LINK_LIBS LLVMAsmParser
)
add_neverd_unittest(NeverDAArch64ReturnProtectionTests
  aarch64/AArch64ReturnProtectionTests.cpp
  LINK_COMPONENTS BackendC BackendLLVM CodeGen IRHigh IRMed IRLow Decode Lift Loader
)
add_neverd_unittest(NeverDAArch64AuthenticatedCallTests
  NO_PRETTY_VALUES
  aarch64/AArch64AuthenticatedCallTests.cpp
  LINK_COMPONENTS BackendC BackendLLVM CodeGen IRHigh IRMed IRLow Decode Lift Loader
)
target_compile_definitions(NeverDAArch64AuthenticatedCallTests PRIVATE
  NEVERD_ARM64E_TEST_HEADERS="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/arm64e")
if(NEVERD_ARM64E_TEST_CLANG_EXECUTABLE)
  target_compile_definitions(NeverDAArch64AuthenticatedCallTests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_ARM64E_TEST_CLANG_EXECUTABLE}")
endif()
add_neverd_unittest(NeverDCallRegisterUnreadTests
  core/CallRegisterUnreadTests.cpp
  LINK_COMPONENTS IRLow
)
add_neverd_unittest(NeverDMedPointerAccessesTests
  core/MedPointerAccessesTests.cpp
  LINK_COMPONENTS IRMed
)
target_compile_definitions(NeverDMBASourceTests PRIVATE
  NEVERD_BINARY="$<TARGET_FILE:neverd>"
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}"
  TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
)
add_dependencies(NeverDMBASourceTests neverd)

# These focused targets have the same NeverDIR-to-NeverDLift register-name
# dependency as the native exception contract target above.  Rescan the exact
# two archives on one-pass Unix linkers without changing other platforms.
if(UNIX AND NOT APPLE)
  foreach(_neverd_macho_boundary_target
      NeverDMachOLLVMNameBoundaryTests
      NeverDMachOPointerRelocationBoundaryTests)
    target_link_libraries(${_neverd_macho_boundary_target} PRIVATE
      "-Wl,--start-group"
      "$<TARGET_FILE:NeverDIR>"
      "$<TARGET_FILE:NeverDLift>"
      "-Wl,--end-group"
    )
  endforeach()
endif()

# Exact cells for residual overlapping byte arrays after ordinary SROA.
add_neverd_unittest(NeverDStateSourceRecoveryTests
  pipeline/StateSourceRecoveryTests.cpp
  LINK_COMPONENTS Pipeline
)
target_compile_definitions(NeverDStateSourceRecoveryTests PRIVATE
  TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
  NEVERD_BINARY="$<TARGET_FILE:neverd>"
  NEVERD_TEST_CLANG="${NEVERD_IR_TEST_CLANG_EXECUTABLE}"
)

add_neverd_unittest(NeverDByteCellScalarizationTests
  pipeline/ByteCellScalarizationTests.cpp
  pipeline/ByteCellScalarizationCompileTests.cpp
  LINK_COMPONENTS Pipeline
)
target_compile_definitions(NeverDByteCellScalarizationTests PRIVATE
  TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
  NEVERD_BINARY="$<TARGET_FILE:neverd>"
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}"
)

# Values a source view computes where their ways meet.
add_neverd_unittest(NeverDEqualMergePassTests
  pipeline/EqualMergePassTests.cpp
  LINK_COMPONENTS Pipeline
)
target_include_directories(NeverDEqualMergePassTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# The exact word identities a source view folds after InstCombine.
add_neverd_unittest(NeverDWordIdentityPassTests
  pipeline/WordIdentityPassTests.cpp
  LINK_COMPONENTS Pipeline
)
target_include_directories(NeverDWordIdentityPassTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Exact overlapping byte accesses before ordinary scalar promotion.
add_neverd_unittest(NeverDByteMemoryForwardingTests
  pipeline/ByteMemoryForwardingTests.cpp
  LINK_COMPONENTS Pipeline
)
target_include_directories(NeverDByteMemoryForwardingTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)
if(NEVERD_TEST_CLANG_EXECUTABLE)
  target_compile_definitions(NeverDByteMemoryForwardingTests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}"
  )
endif()

# Guards the obfuscate-then-patch barrier in isolation.  A tiny TU that links
# the prebuilt NeverDPipeline archive (which carries SymSimplifyPass through its
# PassIR component), so the stamp/skip contract can be pinned without rebuilding
# or relinking the ~100-TU NeverDLiftTests binary.
add_neverd_unittest(NeverDSymSimplifyGuardTests
  pipeline/PipelineOptNoneTests.cpp
  pipeline/SymSimplifyGuardTests.cpp
  pipeline/SymSimplifyFiniteTests.cpp
  pipeline/SymSimplifyPredicateTests.cpp
  LINK_COMPONENTS
  Pipeline
)
target_include_directories(NeverDSymSimplifyGuardTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_SOURCE_DIR}/include
  ${CMAKE_SOURCE_DIR}/lib/pipeline
  ${LLVM_INCLUDE_DIRS}
)
if(NEVERD_TEST_CLANG_EXECUTABLE)
  target_compile_definitions(NeverDSymSimplifyGuardTests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}"
  )
endif()

# Pins the recovery against the flattening it undoes.  Both passes reach it
# through the same prebuilt NeverDPipeline archive, so the closed loop costs a
# single small TU rather than a relink of the large lift test binary.
add_neverd_unittest(NeverDControlFlowRecoveryTests
  pipeline/ControlFlowRecoveryTests.cpp
  LINK_COMPONENTS
  Pipeline
)
target_include_directories(NeverDControlFlowRecoveryTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Pins the LLVM emission scheduler's logical C++ EH group boundary without
# relinking the aggregate lift suite during local RED/GREEN iterations.
add_neverd_unittest(NeverDPipelineLLVMShardingTests
  pipeline/PipelineLLVMShardingTests.cpp
  LINK_COMPONENTS
  Pipeline
)
target_include_directories(NeverDPipelineLLVMShardingTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${CMAKE_SOURCE_DIR}/lib/pipeline
  ${LLVM_INCLUDE_DIRS}
)

find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
if(WIN32 AND NOT CMAKE_CROSSCOMPILING AND NEVERD_HAVE_WINDOWS_EH_CORPUS
   AND TARGET NeverDSEHRuntimeMemoryTests)
  add_test(NAME RegistrationCRTFrame.OriginalPE32XCPT4RunsOnWindows
    COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_SOURCE_DIR}/scripts/check_windows_xcpt4_original.py"
      "${NEVERD_BINARY_CORPUS_ROOT}/corpus/windows-eh/msvc/vs2019/x86/native/no-gs/o0/windows-seh-tests/xcpt4-msvc-x86-native-no-gs-o0.exe")
  set_tests_properties(RegistrationCRTFrame.OriginalPE32XCPT4RunsOnWindows
    PROPERTIES LABELS NeverDSEHRuntimeMemoryTests TIMEOUT 150)
endif()
if(TARGET NeverDX87CapabilitiesPublicTests)
  add_test(NAME X87Capabilities.GeneratedDocumentationMatchesPublicReport
    COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_SOURCE_DIR}/scripts/generate_x87_capabilities.py"
      --neverd "$<TARGET_FILE:neverd>" --check)
  set_tests_properties(X87Capabilities.GeneratedDocumentationMatchesPublicReport
    PROPERTIES LABELS NeverDX87CapabilitiesPublicTests TIMEOUT 120)
endif()
set(NEVERD_SYNTHETIC_WINDOWS_EH_ROOT
  "${CMAKE_CURRENT_BINARY_DIR}/windows-eh-synthetic")
set(NEVERD_SYNTHETIC_WINDOWS_EH_MANIFEST
  "${NEVERD_SYNTHETIC_WINDOWS_EH_ROOT}/synthetic.json")
add_custom_command(
  OUTPUT "${NEVERD_SYNTHETIC_WINDOWS_EH_MANIFEST}"
  COMMAND "${Python3_EXECUTABLE}"
          "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/make_windows_eh_corpus.py"
          --output "${NEVERD_SYNTHETIC_WINDOWS_EH_ROOT}"
  DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/make_windows_eh_corpus.py"
  VERBATIM
  COMMENT "Generating synthetic Windows PE architecture corpus")
add_custom_target(NeverDWindowsEHSyntheticCorpus
  DEPENDS "${NEVERD_SYNTHETIC_WINDOWS_EH_MANIFEST}")

add_neverd_unittest(NeverDLanguageEHTests
  language/LanguageEHTests.cpp
  language/AArch64DwarfReturnAddressTests.cpp
  language/ReturnAddressSigningTests.cpp
  language/AArch64LinkedUnwindTests.cpp
  language/LanguageEHDirectBranchTests.cpp
  language/DirectBranchDecodeTests.cpp
  language/LanguageEHItaniumSJLJTests.cpp
  language/LanguageEHItaniumTests.cpp
  language/LanguageEHRuntimeTests.cpp
  language/LanguageEHRustTests.cpp
  language/GoRuntimeEHTests.cpp
  language/GoInterfaceMethodsTests.cpp
  language/GoRuntimeDeferTests.cpp
  language/GoRuntimeMalformedTests.cpp
  language/GoRuntimePclnTabTests.cpp
  language/GoRuntimeStackMapTests.cpp
  language/CompactUnwindTests.cpp
  language/CompactUnwindARM32Tests.cpp
  language/CompactUnwindARM64Tests.cpp
  language/CompactUnwindSectionTests.cpp
  language/ARMEHABITests.cpp
  language/ARMEHABIMalformedTests.cpp
  language/ARMEHABITypeTableTests.cpp
  language/ARMEHABIUnwindOpcodeTests.cpp
  language/ObjCEHTests.cpp
  language/ObjCEHGnuTests.cpp
  language/ObjCEHRuntimeCallTests.cpp
  language/ObjCEHRuntimeStateTests.cpp
  language/ScratchRealBinary.cpp
  language/StringLiteralSymbolsTests.cpp
  language/SymbolSpellingTests.cpp
)
target_include_directories(NeverDLanguageEHTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)
target_link_libraries(NeverDLanguageEHTests PRIVATE
  NeverDLoader
  NeverDSigs
  NeverDSupport
)

add_neverd_unittest(NeverDWindowsEHCorpusManifestTests
  corpus/windows/WindowsEHCorpusManifestTests.cpp
  corpus/windows/WindowsEHCorpusManifest.cpp
)
add_dependencies(NeverDWindowsEHCorpusManifestTests
  NeverDWindowsEHSyntheticCorpus)
target_compile_definitions(NeverDWindowsEHCorpusManifestTests PRIVATE
  NEVERD_SYNTHETIC_WINDOWS_EH_ROOT="${NEVERD_SYNTHETIC_WINDOWS_EH_ROOT}"
)
target_include_directories(NeverDWindowsEHCorpusManifestTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)
target_link_libraries(NeverDWindowsEHCorpusManifestTests PRIVATE
  NeverDLoader
  NeverDSupport
)

add_neverd_unittest(NeverDRustEHCorpusManifestTests
  corpus/rust/RustEHCorpusManifestTests.cpp
  corpus/rust/RustEHCorpusManifest.cpp
)
target_include_directories(NeverDRustEHCorpusManifestTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)
target_link_libraries(NeverDRustEHCorpusManifestTests PRIVATE
  NeverDLoader
  NeverDSupport
)

add_neverd_unittest(NeverDGoEHCorpusManifestTests
  corpus/go/GoEHCorpusManifestTests.cpp
  corpus/go/GoEHCorpusManifest.cpp
)
target_include_directories(NeverDGoEHCorpusManifestTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)
target_link_libraries(NeverDGoEHCorpusManifestTests PRIVATE
  NeverDLoader
  NeverDSupport
)

add_neverd_unittest(NeverDAdaDEHCorpusManifestTests
  corpus/ada-d-eh/AdaDEHCorpusManifestTests.cpp
  corpus/ada-d-eh/AdaDEHCorpusManifest.cpp
)
target_include_directories(NeverDAdaDEHCorpusManifestTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)
target_link_libraries(NeverDAdaDEHCorpusManifestTests PRIVATE
  NeverDLoader
  NeverDSupport
)

add_neverd_unittest(NeverDCxxItaniumEHCorpusManifestTests
  corpus/cxx/CxxItaniumEHCorpusManifestTests.cpp
  corpus/cxx/CxxItaniumEHCorpusManifest.cpp
)
target_include_directories(NeverDCxxItaniumEHCorpusManifestTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)
target_link_libraries(NeverDCxxItaniumEHCorpusManifestTests PRIVATE
  NeverDLoader
  NeverDSupport
)

# Each corpus line is published by its own CI workflow, so the root probes them
# separately and a line the submodule does not yet carry simply has no target.
# The manifest parsers above stay unconditional: they read synthetic strings and
# are the only thing that can still be tested before a corpus exists.
if(NEVERD_HAVE_WINDOWS_EH_CORPUS)
  add_neverd_unittest(NeverDWindowsEHCorpusTests
    corpus/windows/WindowsEHCorpusTests.cpp
    corpus/windows/WindowsEHModesCorpusTests.cpp
    corpus/windows/WindowsEHCorpusManifest.cpp
    TIMEOUT 300

    LINK_COMPONENTS
    BackendLLVM
    CodeGen
    Decode
    IRLow
    LibC
    Lift
  )

  target_compile_definitions(NeverDWindowsEHCorpusTests PRIVATE
    NEVERD_BINARY_CORPUS_ROOT="${NEVERD_BINARY_CORPUS_ROOT}"
    NEVERD_BINARY="$<TARGET_FILE:neverd>"
    NEVERD_CMAKE_COMMAND="${CMAKE_COMMAND}"
  )

  target_include_directories(NeverDWindowsEHCorpusTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/include
    ${LLVM_INCLUDE_DIRS}
  )

  target_link_libraries(NeverDWindowsEHCorpusTests PRIVATE
    NeverDLoader
    NeverDSupport
    NeverDWindowsEHMetadata
  )

  add_dependencies(NeverDWindowsEHCorpusTests neverd)
endif()

if(NEVERD_HAVE_RUST_EH_CORPUS)
  # A Rust `bin` statically links the standard library, so every artifact
  # carries the whole of `std`'s Itanium tables alongside the probe's.
  add_neverd_unittest(NeverDRustEHCorpusTests
    corpus/rust/RustEHCorpusTests.cpp
    corpus/rust/RustEHCorpusManifest.cpp
    TIMEOUT 600
  )

  target_compile_definitions(NeverDRustEHCorpusTests PRIVATE
    NEVERD_BINARY_CORPUS_ROOT="${NEVERD_BINARY_CORPUS_ROOT}"
  )

  target_include_directories(NeverDRustEHCorpusTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/include
    ${LLVM_INCLUDE_DIRS}
  )

  target_link_libraries(NeverDRustEHCorpusTests PRIVATE
    NeverDLoader
    NeverDSupport
  )
endif()

if(NEVERD_HAVE_GO_EH_CORPUS)
  # Every Go image links the whole runtime, so decoding one means walking a
  # `pclntab` of a few thousand functions and the funcdata behind each of them.
  add_neverd_unittest(NeverDGoEHCorpusTests
    corpus/go/GoEHCorpusTests.cpp
    corpus/go/GoEHCorpusManifest.cpp
    TIMEOUT 600
  )

  target_compile_definitions(NeverDGoEHCorpusTests PRIVATE
    NEVERD_BINARY_CORPUS_ROOT="${NEVERD_BINARY_CORPUS_ROOT}"
  )

  target_include_directories(NeverDGoEHCorpusTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/include
    ${LLVM_INCLUDE_DIRS}
  )

  target_link_libraries(NeverDGoEHCorpusTests PRIVATE
    NeverDLoader
    NeverDSupport
  )
endif()

if(NEVERD_HAVE_CXX_ITANIUM_EH_CORPUS)
  # Nine toolchain cells of eight variants, and a mingw image statically links
  # the whole C runtime, so this reads considerably more table than it emits.
  add_neverd_unittest(NeverDCxxItaniumEHCorpusTests
    corpus/cxx/CxxItaniumEHCorpusTests.cpp
    corpus/cxx/CxxItaniumEHCorpusGraphTests.cpp
    corpus/cxx/CxxItaniumEHCorpusManifest.cpp
    TIMEOUT 600
  )

  target_compile_definitions(NeverDCxxItaniumEHCorpusTests PRIVATE
    NEVERD_BINARY_CORPUS_ROOT="${NEVERD_BINARY_CORPUS_ROOT}"
    NEVERD_BINARY="$<TARGET_FILE:neverd>"
  )

  target_include_directories(NeverDCxxItaniumEHCorpusTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/include
    ${LLVM_INCLUDE_DIRS}
  )

  target_link_libraries(NeverDCxxItaniumEHCorpusTests PRIVATE
    NeverDLoader
    NeverDSupport
  )
  add_dependencies(NeverDCxxItaniumEHCorpusTests neverd)
endif()

if(NEVERD_HAVE_ADA_D_EH_CORPUS)
  add_neverd_unittest(NeverDAdaDEHCorpusTests
    corpus/ada-d-eh/AdaDEHCorpusTests.cpp
    corpus/ada-d-eh/AdaDEHCorpusManifest.cpp
    TIMEOUT 600
  )

  target_compile_definitions(NeverDAdaDEHCorpusTests PRIVATE
    NEVERD_BINARY_CORPUS_ROOT="${NEVERD_BINARY_CORPUS_ROOT}"
  )

  target_include_directories(NeverDAdaDEHCorpusTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/include
    ${LLVM_INCLUDE_DIRS}
  )

  target_link_libraries(NeverDAdaDEHCorpusTests PRIVATE
    NeverDLoader
    NeverDSupport
  )
endif()

if(NEVERD_HAVE_OBJC_EH_CORPUS)
  add_neverd_unittest(NeverDObjCEHCorpusTests
    corpus/objc/ObjCEHCorpusTests.cpp
    TIMEOUT 600
  )

  target_compile_definitions(NeverDObjCEHCorpusTests PRIVATE
    NEVERD_BINARY_CORPUS_ROOT="${NEVERD_BINARY_CORPUS_ROOT}"
    NEVERD_BINARY="$<TARGET_FILE:neverd>"
  )

  target_include_directories(NeverDObjCEHCorpusTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/include
    ${LLVM_INCLUDE_DIRS}
  )

  target_link_libraries(NeverDObjCEHCorpusTests PRIVATE
    NeverDLoader
    NeverDSupport
  )
  add_dependencies(NeverDObjCEHCorpusTests neverd)
endif()

# This one exercises the C API through the shared library, so it exists only
# where that library does.  Naming a missing target in add_dependencies is a
# configure-time error rather than a link-time one, so an unguarded reference
# takes down every other test in the build as well.
if(TARGET neverd_shared)
  add_neverd_unittest(NeverDMetadataJSONTests
    sdk/MetadataJSONTests.cpp
    sdk/SwiftNominalContextCAPITests.cpp
    sdk/ELFARM32ModeCAPITests.cpp
    sdk/PEImageBaseCAPITests.cpp
  )
  target_compile_definitions(NeverDMetadataJSONTests PRIVATE
    NEVERD_BINARY="$<TARGET_FILE:neverd>"
    NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}"
    TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
  )

  target_include_directories(NeverDMetadataJSONTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/include
    ${LLVM_INCLUDE_DIRS}
  )

  target_link_libraries(NeverDMetadataJSONTests PRIVATE
    neverd_shared
    LLVMSupport
  )

  add_dependencies(NeverDMetadataJSONTests neverd_shared)

  add_neverd_unittest(NeverDSemanticCAPITests
    sdk/SemanticCAPIHeaderC.c
    sdk/SemanticCAPITests.cpp
  )
  if(MSVC)
    # File-scope _Static_assert is C11.  MSVC compiles .c as C89 unless told.
    set_source_files_properties(sdk/SemanticCAPIHeaderC.c PROPERTIES
      COMPILE_OPTIONS /std:c11)
  endif()

  target_include_directories(NeverDSemanticCAPITests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/include
    ${LLVM_INCLUDE_DIRS}
  )

  target_link_libraries(NeverDSemanticCAPITests PRIVATE
    neverd_shared
    LLVMSupport
  )

  target_compile_definitions(NeverDSemanticCAPITests PRIVATE
    TEST_CPU_EMULATION=$<BOOL:${NEVERD_ENABLE_CPU_EMULATION}>
    TEST_DRIVER_EMULATION=$<BOOL:${NEVERD_ENABLE_DRIVER_EMULATION}>)
  add_dependencies(NeverDSemanticCAPITests neverd_shared)

  add_neverd_unittest(NeverDSafetyPatchCAPITests
    sdk/SafetyPatchCAPIHeaderC.c
    sdk/SafetyPatchCAPITests.cpp
  )
  if(MSVC)
    set_source_files_properties(sdk/SafetyPatchCAPIHeaderC.c PROPERTIES
      COMPILE_OPTIONS /std:c11)
  endif()

  target_include_directories(NeverDSafetyPatchCAPITests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/lib/sdk/capi
    ${LLVM_INCLUDE_DIRS}
  )

  target_compile_definitions(NeverDSafetyPatchCAPITests PRIVATE
    NEVERD_SANITIZE_FIXTURE_ROOT="${CMAKE_SOURCE_DIR}/unittests/concolic/fixtures/binaries"
    NEVERD_SAFETY_FIXTURE_ROOT="${CMAKE_SOURCE_DIR}/unittests/safety/fixtures/binaries"
    NEVERD_SANITIZE_RUNTIME_SOURCE="${CMAKE_SOURCE_DIR}/unittests/safety/fixtures/runtime_sanitizer_cli.c"
    NEVERD_SANITIZE_EMPTY_SOURCE="${CMAKE_SOURCE_DIR}/unittests/safety/fixtures/runtime_sanitizer_empty.c"
    NEVERD_RUNTIME_FIXTURE_COMPILER="${NEVERD_HOST_RUNTIME_FIXTURE_COMPILER_EXECUTABLE}"
  )

  if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(sdk/SafetyPatchCAPIHeaderC.c PROPERTIES
      COMPILE_OPTIONS "-fshort-enums"
    )
  endif()

  target_link_libraries(NeverDSafetyPatchCAPITests PRIVATE
    neverd_shared
    LLVMSupport
  )

  add_dependencies(NeverDSafetyPatchCAPITests neverd_shared)
endif()

# --- Cross-compile test .c sources into .o objects at build time ---
set(CLANG_EXEC "${NEVERD_TEST_CLANG_EXECUTABLE}")
if(NOT CLANG_EXEC)
  message(FATAL_ERROR
    "Building NeverD cross-target test fixtures requires a GNU-style Clang "
    "driver. Install clang or provide the bundled LLVM tools before enabling "
    "the test suite.")
endif()

set(X86_64_TEST_SOURCES
  x86_64/test_jumptable_narrow_guard_x64.s
  x86_64/test_arith.c
  x86_64/test_muldiv.c
  x86_64/test_control_flow.c
  x86_64/test_backward_entry.s
  x86_64/test_extension_widths.s
  x86_64/test_stack_mov.c
  x86_64/test_sse_fp.c
  x86_64/test_carry_ops.c
  x86_64/test_bitops.c
  x86_64/test_setcc_cmov.c
  x86_64/test_cmpxchg_xadd.c
  x86_64/test_signext.c
  x86_64/test_string_ops.c
  x86_64/test_rotate_shift.c
  x86_64/test_misc.c
  x86_64/test_semantic_e2e.c
  x86_64/test_control_semantics.c
  x86_64/test_bmi.c
  x86_64/test_adx_misc.c
  x86_64/test_sse_avx.c
  x86_64/test_flag_ops.c
  x86_64/test_mem_atomic.c
  x86_64/test_double_shift.c
  x86_64/test_flags_misc.c
  x86_64/test_fp_convert.c
  x86_64/test_rcl_rcr.c
  x86_64/test_sign_conv.c
  x86_64/test_loop.c
  x86_64/test_fma_misc.c
  x86_64/test_x87_fpu.c
  x86_64/test_lods_misc.c
  x86_64/test_sse_misc.c
  x86_64/test_intrinsics_system.c
  x86_64/test_switch.c
  x86_64/test_o0_switch_break.c
  x86_64/test_roundtrip.c
  x86_64/test_debug_records.c
  x86_64/test_debug_params.c
  x86_64/test_jumptable_enhanced.c
  x86_64/test_jumptable_recursive.c
  x86_64/test_jumptable_rbp_base.s
  x86_64/test_jumptable_tail_stub.s
  x86_64/test_jumptable_frame_tail_jump.s
  x86_64/test_jumptable_slot_reload_guard.s
  x86_64/test_jumptable_guard_chain.c
  x86_64/test_jumptable_masked_byte.s
  x86_64/test_jumptable_cyclic_sad.s
  x86_64/test_jumptable_two_machines.s
  x86_64/test_jumptable_two_machines_escape.s
  x86_64/test_jumptable_open_donor.s
  x86_64/test_jumptable_narrow_guard.s
  x86_64/test_jumptable_narrow_load.s
  x86_64/test_jumptable_lane_entry_paths.s
  x86_64/test_jumptable_reload_cursor.s
  x86_64/test_jumptable_flags_carry.s
  x86_64/test_jumptable_lane_carry.s
  x86_64/test_jumptable_walked_extend.s
  x86_64/test_jumptable_own_label_dispatch.s
  x86_64/test_jumptable_scale_after_extend.s
  x86_64/test_jumptable_alias_share.s
  x86_64/test_jumptable_guard_session.s
  x86_64/test_jumptable_lane_identity.s
  x86_64/test_jumptable_token_loop.s
  x86_64/test_jumptable_memory_reload.s
  x86_64/test_jumptable_byte_switch.s
  x86_64/test_jumptable_inclusive_postload_clobber.s
  x86_64/test_jumptable_inclusive_postload_unrelated.s
  x86_64/test_jumptable_inclusive_preload_alias.s
  x86_64/test_jumptable_inclusive_preload_reuse.s
  x86_64/test_jumptable_identity_cfg_lane.s
  x86_64/test_jumptable_modulo_domain.s
  x86_64/test_jumptable_relative_identity.s
  x86_64/test_jumptable_modulo_dead_producer.s
  x86_64/test_jumptable_proposal_lfp.s
  x86_64/test_jumptable_singleton_closed_world.s
  x86_64/test_jumptable_raw_relative_domain.s
  x86_64/test_jumptable_lost_published.s
  x86_64/test_jumptable_target_ownership.s
  x86_64/test_jumptable_selector_occurrence.s
  x86_64/test_jumptable_count_lane.s
  x86_64/test_jumptable_mask_equal_bound.s
  x86_64/test_jumptable_field_reload.s
  x86_64/test_module_address_owner_induction.s
  x86_64/test_module_readonly_table_writer.s
  x86_64/test_extern_calls.c
  x86_64/test_extern_calls_nopic.c
  x86_64/test_extern_table.c
  x86_64/test_return_join.c
  x86_64/test_twolevel_switch.c
  x86_64/test_jumptable_masked_abs.c
  x86_64/test_jumptable_worldclass.c
  x86_64/test_jumptable_cgoto.c
  x86_64/test_jumptable_stack_memcpy.s
  x86_64/test_global_volatile.c
)

set(X86_32_TEST_SOURCES
  x86_32/test_jumptable_narrow_guard_i386.s
  x86_32/test_extern_calls_i386.c
  x86_32/test_extern_calls_nopic_i386.c
  x86_32/test_extern_table_i386.c
  x86_32/test_return_join_i386.c
  x86_32/test_i386_direct_gotoff_group.s
  x86_32/test_i386_gotpc_model.s
  x86_32/test_i386_gotoff_stage_abort.s
  x86_32/test_i386_gotoff_unproved_base.s
  x86_32/test_i386_gotpc_thunk.s
  x86_32/test_i386_gotoff_forcepeel.s
  x86_32/test_i386_gotoff_stack_group.s
  x86_32/test_i386_relocation_writer_footprint.s
  x86_32/test_jumptable_frame_lane32.s
  x86_32/test_jumptable_foreign_store_i386.c
  x86_32/test_jumptable_dynamic_stack_i386.s
  x86_32/test_register_pair_returns_i386.s
  x86_32/test_jumptable_realigned_frame_i386.c
  x86_32/test_jumptable_realigned_alias_i386.s
  x86_32/test_arith32.c
  x86_32/test_control32.c
  x86_32/test_bitops32.c
  x86_32/test_signext32.c
  x86_32/test_muldiv32.c
  x86_32/test_stack32.c
  x86_32/test_flags32.c
  x86_32/test_misc32.c
  x86_32/test_fp32.c
  x86_32/test_debug_params32.c
  x86_32/test_debug_regparm32.c
  x86_32/test_cmov32.c
  x86_32/test_rotate32.c
  x86_32/test_carry32.c
  x86_32/test_setcc32.c
  x86_32/test_string32.c
  x86_32/test_cmpxchg32.c
  x86_32/test_loop32.c
  x86_32/test_dshift32.c
  x86_32/test_x87_fpu32.c
  x86_32/test_lods_misc32.c
)

set(AARCH64_TEST_SOURCES
  aarch64/test_jumptable_narrow_guard_a64.s
  aarch64/test_extern_calls_a64.c
  aarch64/test_extern_calls_nopic_a64.c
  aarch64/test_extern_table_a64.c
  aarch64/test_return_join_a64.c
  aarch64/test_return_w0_view_a64.s
  aarch64/test_entry_register_a64.s
  aarch64/test_param_phi_a64.s
  aarch64/test_linux_svc_a64.s
  aarch64/test_smccc_a64.s
  aarch64/test_trap_ends_flow_a64.s
  aarch64/test_jumptable_index_identity_a64.s
  aarch64/test_jumptable_sibling_checked_a64.s
  aarch64/test_jumptable_gcc_compact_a64.s
  aarch64/test_jumptable_inflate_gcc_a64.s
  aarch64/test_jumptable_bit_clamp_a64.s
  aarch64/test_jumptable_byte_loop_a64.s
  aarch64/test_jumptable_masked_lane_a64.s
  aarch64/test_jumptable_full_lane_zext_a64.s
  aarch64/test_jumptable_saved_base_a64.s
  aarch64/test_jumptable_twotable_select_a64.s
  aarch64/test_jumptable_twotable_select_open_a64.s
  aarch64/test_pageoff_wrong_base_a64.s
  aarch64/test_pageoff_reaching_a64.s
  aarch64/test_pageoff_alternatives_a64.s
  aarch64/test_pageoff_nominal_miss_a64.s
  aarch64/test_jumptable_width_mismatch_a64.s
  aarch64/test_jumptable_dense_mask_a64.s
  aarch64/test_jumptable_lane_identity_a64.s
  aarch64/test_arith_a64.c
  aarch64/test_cond_a64.c
  aarch64/test_hbc_a64.c
  aarch64/test_mem_a64.c
  aarch64/test_bitshift_a64.c
  aarch64/test_fp_a64.c
  aarch64/test_logic_a64.c
  aarch64/test_muldiv_a64.c
  aarch64/test_csel_a64.c
  aarch64/test_carry_a64.c
  aarch64/test_extend_a64.c
  aarch64/test_faminmax_a64.c
  aarch64/test_atomic_a64.c
  aarch64/test_lse_builtin_a64.c
  aarch64/test_mops_a64.c
  aarch64/test_mte_a64.c
  aarch64/test_pauth_a64.c
  aarch64/test_ret_a64.c
  aarch64/test_sve_length_a64.c
  aarch64/test_sve_state_a64.c
  aarch64/test_sve_store_a64.c
  aarch64/test_wsp_a64.c
  aarch64/test_intrinsics_a64.c
  aarch64/test_switch_a64.c
  aarch64/test_roundtrip_a64.c
  aarch64/test_jumptable_enhanced_a64.c
  aarch64/test_jumptable_worldclass_a64.c
)

set(ARM32_TEST_SOURCES
  arm32/test_extern_calls_arm.c
  arm32/test_extern_calls_nopic_arm.c
  arm32/test_extern_table_arm.c
  arm32/test_return_join_arm.c
  arm32/test_predicated_pop_arm.s
  arm32/test_jumptable_tbb_elf_arm.s
  arm32/test_inline_state_domain_arm.s
  arm32/test_frame_pointer_void_arm.s
  arm32/test_refused_functions_arm.s
  arm32/test_arm_rel32_reaching.s
  arm32/test_arm_rel32_multiple_sources.s
  arm32/test_arm_relocation_free_literal.s
  arm32/test_linux_svc_arm.s
  arm32/test_smccc_arm.s
  arm32/test_coprocessor_arm.s
  arm32/test_status_registers_arm.s
  arm32/test_register_pair_returns_arm.s
  arm32/test_register_pair_callback_arm.s
  arm32/test_thread_pointer_import_arm.s
  arm32/test_thread_pointer_defined_arm.s
  arm32/test_apcs_frame_arm.s
  arm32/test_thumb_pc_reads.s
  arm32/test_module_predicated_escape_arm.s
  format/test_elf_pointer_reloc_arm32.s
  arm32/test_arith_arm.c
  arm32/test_mem_arm.c
  arm32/test_control_arm.c
  arm32/test_logic_arm.c
  arm32/test_muldiv_arm.c
  arm32/test_carry_arm.c
  arm32/test_extend_arm.c
  arm32/test_shift_arm.c
  arm32/test_intrinsics_arm.c
  arm32/test_switch_arm.c
  arm32/test_roundtrip_arm.c
  arm32/test_jumptable_enhanced_arm.c
  arm32/test_jumptable_worldclass_arm.c
)

set(TEST_OBJECTS "")
set(COFF_NATIVE_EH_TEST_OBJECTS "")

# TBB/TBH are Thumb-2-only.  Build the focused identity fixture as ARMNT
# COFF so the loader has an unambiguous image-wide Thumb mode; ELF relocatable
# symbols do not by themselves establish a uniform execution mode.
set(thumb_jt_identity_src
    "${CMAKE_CURRENT_SOURCE_DIR}/arm32/test_jumptable_index_identity_arm.s")
set(thumb_jt_identity_obj
    "${CMAKE_CURRENT_BINARY_DIR}/test_jumptable_index_identity_arm.obj")
add_custom_command(
  OUTPUT ${thumb_jt_identity_obj}
  COMMAND ${CLANG_EXEC} -target thumbv7-windows-msvc -march=armv7-a
          -nostdlib -c ${thumb_jt_identity_src} -o ${thumb_jt_identity_obj}
  DEPENDS ${thumb_jt_identity_src}
  COMMENT "Compiling Thumb-2 jump-table identity fixture (ARMNT COFF)")
list(APPEND TEST_OBJECTS ${thumb_jt_identity_obj})

set(thumb_jt_incomplete_domain_src
    "${CMAKE_CURRENT_SOURCE_DIR}/arm32/test_jumptable_incomplete_domain_arm.s")
set(thumb_jt_incomplete_domain_obj
    "${CMAKE_CURRENT_BINARY_DIR}/test_jumptable_incomplete_domain_arm.obj")
add_custom_command(
  OUTPUT ${thumb_jt_incomplete_domain_obj}
  COMMAND ${CLANG_EXEC} -target thumbv7-windows-msvc -march=armv7-a
          -nostdlib -c ${thumb_jt_incomplete_domain_src}
          -o ${thumb_jt_incomplete_domain_obj}
  DEPENDS ${thumb_jt_incomplete_domain_src}
  COMMENT "Compiling Thumb-2 incomplete-domain fixture (ARMNT COFF)")
list(APPEND TEST_OBJECTS ${thumb_jt_incomplete_domain_obj})

# One source of undefined functions and data, an import library's function
# pointer and a common symbol, compiled as an x64, x86 and ARM64 COFF object.
set(coff_externs_src "${CMAKE_CURRENT_SOURCE_DIR}/format/test_coff_externs.c")
foreach(coff_target "x86_64-pc-windows-msvc" "i686-pc-windows-msvc"
                    "aarch64-pc-windows-msvc")
  string(REGEX MATCH "^[a-z0-9_]+" coff_machine "${coff_target}")
  set(coff_externs_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_coff_externs_${coff_machine}.obj")
  add_custom_command(
    OUTPUT ${coff_externs_obj}
    COMMAND ${CLANG_EXEC} -target ${coff_target} -O2 -fcommon
            -c ${coff_externs_src} -o ${coff_externs_obj}
    DEPENDS ${coff_externs_src}
    COMMENT "Compiling COFF extern fixture for ${coff_target}")
  list(APPEND TEST_OBJECTS ${coff_externs_obj})
endforeach()

# The ELF extern fixture as Mach-O objects, which reach data and some calls
# through GOT entries.
set(macho_externs_src "${CMAKE_CURRENT_SOURCE_DIR}/x86_64/test_extern_calls.c")
foreach(macho_target "x86_64-apple-macos11" "arm64-apple-macos11")
  string(REGEX MATCH "^[a-z0-9_]+" macho_arch "${macho_target}")
  set(macho_externs_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_extern_calls_macho_${macho_arch}.o")
  add_custom_command(
    OUTPUT ${macho_externs_obj}
    COMMAND ${CLANG_EXEC} -target ${macho_target} -O2 -fcommon -c
            ${macho_externs_src} -o ${macho_externs_obj}
    DEPENDS ${macho_externs_src}
    COMMENT "Compiling Mach-O extern fixture for ${macho_target}")
  list(APPEND TEST_OBJECTS ${macho_externs_obj})
endforeach()

# Switch tables Mach-O keeps in __text, right after their function's code.
set(own_label_macho_src
    "${CMAKE_CURRENT_SOURCE_DIR}/x86_64/test_jumptable_own_label_macho.s")
set(own_label_macho_obj
    "${CMAKE_CURRENT_BINARY_DIR}/test_jumptable_own_label_macho.o")
add_custom_command(
  OUTPUT ${own_label_macho_obj}
  COMMAND ${CLANG_EXEC} -target x86_64-apple-macos11 -c
          ${own_label_macho_src} -o ${own_label_macho_obj}
  DEPENDS ${own_label_macho_src}
  COMMENT "Compiling Mach-O own-label table dispatch fixture")
list(APPEND TEST_OBJECTS ${own_label_macho_obj})

set(macho_i386_src
    "${CMAKE_CURRENT_SOURCE_DIR}/format/test_macho_i386.c")
set(macho_i386_obj
    "${CMAKE_CURRENT_BINARY_DIR}/test_macho_i386.o")
set(macho_i386_nopic_obj
    "${CMAKE_CURRENT_BINARY_DIR}/test_macho_i386_nopic.o")
add_custom_command(
  OUTPUT ${macho_i386_obj}
  COMMAND ${CLANG_EXEC} -target i386-apple-macos10.6 -O0 -ffreestanding
          -fno-stack-protector -c ${macho_i386_src} -o ${macho_i386_obj}
  DEPENDS ${macho_i386_src}
  COMMENT "Compiling test_macho_i386.c -> .o (PIC i386 Mach-O)")
add_custom_command(
  OUTPUT ${macho_i386_nopic_obj}
  COMMAND ${CLANG_EXEC} -target i386-apple-macos10.6 -O0 -ffreestanding
          -fno-stack-protector -fno-pic -c ${macho_i386_src}
          -o ${macho_i386_nopic_obj}
  DEPENDS ${macho_i386_src}
  COMMENT "Compiling test_macho_i386.c -> .o (no-PIC i386 Mach-O)")
list(APPEND TEST_OBJECTS ${macho_i386_obj} ${macho_i386_nopic_obj})

if(APPLE)
  set(call_abi_a64_macho_src
      "${CMAKE_CURRENT_SOURCE_DIR}/aarch64/test_call_abi_a64_macho.c")
  set(call_abi_a64_macho_provider_src
      "${CMAKE_CURRENT_SOURCE_DIR}/aarch64/test_call_abi_provider_a64_macho.c")
  set(call_arg_phi_a64_macho_src
      "${CMAKE_CURRENT_SOURCE_DIR}/aarch64/test_call_arg_phi_a64_macho.s")
  set(call_arg_phi_a64_macho_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_call_arg_phi_a64_macho")
  set(reentrant_feasible_phi_a64_macho_src
      "${CMAKE_CURRENT_SOURCE_DIR}/format/test_reentrant_feasible_phi_a64_macho.s")
  set(reentrant_feasible_phi_a64_macho_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_reentrant_feasible_phi_a64_macho")
  set(bounded_mixed_pointer_table_a64_macho_src
      "${CMAKE_CURRENT_SOURCE_DIR}/format/test_bounded_mixed_pointer_table_a64_macho.s")
  set(bounded_mixed_pointer_table_a64_macho_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_bounded_mixed_pointer_table_a64_macho")
  set(scalar_index_cycle_a64_macho_src
      "${CMAKE_CURRENT_SOURCE_DIR}/format/test_scalar_index_cycle_a64_macho.s")
  set(scalar_index_cycle_a64_macho_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_scalar_index_cycle_a64_macho")
  set(coalesced_tail_table_a64_macho_src
      "${CMAKE_CURRENT_SOURCE_DIR}/format/test_coalesced_tail_table_a64_macho.s")
  set(coalesced_tail_table_a64_macho_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_coalesced_tail_table_a64_macho")
  set(writable_pointer_induction_a64_macho_src
      "${CMAKE_CURRENT_SOURCE_DIR}/format/test_writable_pointer_table_induction_a64_macho.s")
  set(writable_pointer_induction_a64_macho_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_writable_pointer_table_induction_a64_macho")
  set(writable_pointer_induction_x64_macho_src
      "${CMAKE_CURRENT_SOURCE_DIR}/format/test_writable_pointer_table_induction_x64_macho.s")
  set(writable_pointer_induction_x64_macho_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_writable_pointer_table_induction_x64_macho")
  foreach(slice IN ITEMS arm64 arm64e)
    get_filename_component(call_abi_name "${call_abi_a64_macho_src}" NAME_WE)
    if(slice STREQUAL arm64e)
      string(APPEND call_abi_name "_arm64e")
    endif()
    set(call_abi_provider "lib${call_abi_name}.dylib")
    set(call_abi_dylib "${CMAKE_CURRENT_BINARY_DIR}/${call_abi_provider}")
    set(call_abi_exe "${CMAKE_CURRENT_BINARY_DIR}/${call_abi_name}")
    add_custom_command(
      OUTPUT ${call_abi_dylib}
      COMMAND /usr/bin/clang -target ${slice}-apple-macos14 -dynamiclib
              -fno-stack-protector ${call_abi_a64_macho_provider_src}
              -Wl,-install_name,@rpath/${call_abi_provider} -o ${call_abi_dylib}
      DEPENDS ${call_abi_a64_macho_provider_src}
      COMMENT "Linking ${slice} Mach-O call-ABI provider")
    add_custom_command(
      OUTPUT ${call_abi_exe}
      COMMAND /usr/bin/clang -target ${slice}-apple-macos14 -fno-stack-protector
              ${call_abi_a64_macho_src} ${call_abi_dylib}
              -Wl,-e,_indirect_double_call -o ${call_abi_exe}
      DEPENDS ${call_abi_a64_macho_src} ${call_abi_dylib}
      COMMENT "Linking ${slice} Mach-O call-ABI fixture")
    list(APPEND TEST_OBJECTS ${call_abi_exe})
  endforeach()
  add_custom_command(
    OUTPUT ${call_arg_phi_a64_macho_exe}
    COMMAND /usr/bin/clang -target arm64-apple-macos14
            ${call_arg_phi_a64_macho_src} -o ${call_arg_phi_a64_macho_exe}
    DEPENDS ${call_arg_phi_a64_macho_src}
    COMMENT "Linking AArch64 Mach-O call-argument PHI fixture")
  add_custom_command(
    OUTPUT ${reentrant_feasible_phi_a64_macho_exe}
    COMMAND /usr/bin/clang -target arm64-apple-macos14
            ${reentrant_feasible_phi_a64_macho_src}
            -o ${reentrant_feasible_phi_a64_macho_exe}
    DEPENDS ${reentrant_feasible_phi_a64_macho_src}
    COMMENT "Linking AArch64 Mach-O reentrant feasible-edge PHI fixture")
  add_custom_command(
    OUTPUT ${bounded_mixed_pointer_table_a64_macho_exe}
    COMMAND /usr/bin/clang -target arm64-apple-macos14
            ${bounded_mixed_pointer_table_a64_macho_src}
            -o ${bounded_mixed_pointer_table_a64_macho_exe}
    DEPENDS ${bounded_mixed_pointer_table_a64_macho_src}
    COMMENT "Linking AArch64 Mach-O bounded mixed pointer-table fixture")
  add_custom_command(
    OUTPUT ${scalar_index_cycle_a64_macho_exe}
    COMMAND /usr/bin/clang -target arm64-apple-macos14
            ${scalar_index_cycle_a64_macho_src}
            -o ${scalar_index_cycle_a64_macho_exe}
    DEPENDS ${scalar_index_cycle_a64_macho_src}
    COMMENT "Linking AArch64 Mach-O scalar index-cycle table fixture")
  add_custom_command(
    OUTPUT ${coalesced_tail_table_a64_macho_exe}
    COMMAND /usr/bin/clang -target arm64-apple-macos14
            ${coalesced_tail_table_a64_macho_src}
            -o ${coalesced_tail_table_a64_macho_exe}
    DEPENDS ${coalesced_tail_table_a64_macho_src}
    COMMENT "Linking AArch64 Mach-O coalesced-row tail table fixture")
  add_custom_command(
    OUTPUT ${writable_pointer_induction_a64_macho_exe}
    COMMAND /usr/bin/clang -target arm64-apple-macos14
            ${writable_pointer_induction_a64_macho_src}
            -o ${writable_pointer_induction_a64_macho_exe}
    DEPENDS ${writable_pointer_induction_a64_macho_src}
    COMMENT "Linking AArch64 Mach-O writable pointer-table induction fixture")
  add_custom_command(
    OUTPUT ${writable_pointer_induction_x64_macho_exe}
    COMMAND /usr/bin/clang -target x86_64-apple-macos14
            ${writable_pointer_induction_x64_macho_src}
            -o ${writable_pointer_induction_x64_macho_exe}
    DEPENDS ${writable_pointer_induction_x64_macho_src}
    COMMENT "Linking x64 Mach-O writable pointer-table induction fixture")
  list(APPEND TEST_OBJECTS ${call_arg_phi_a64_macho_exe}
                           ${reentrant_feasible_phi_a64_macho_exe}
                           ${bounded_mixed_pointer_table_a64_macho_exe}
                           ${scalar_index_cycle_a64_macho_exe}
                           ${coalesced_tail_table_a64_macho_exe}
                           ${writable_pointer_induction_a64_macho_exe}
                           ${writable_pointer_induction_x64_macho_exe})
endif()

# These freestanding Mach-O fixtures need no SDK or target libraries. LLD can
# link them on non-Apple hosts so loader and IR checks run there as well.
if(NOT APPLE)
  find_program(MACHO_LLD_EXEC NAMES ld64.lld ld.lld lld)
  if(MACHO_LLD_EXEC)
    foreach(fixture_name test_bounded_mixed_pointer_table_a64_macho
                         test_scalar_index_cycle_a64_macho
                         test_coalesced_tail_table_a64_macho)
      set(fixture_src "${CMAKE_CURRENT_SOURCE_DIR}/format/${fixture_name}.s")
      set(fixture_obj "${CMAKE_CURRENT_BINARY_DIR}/${fixture_name}.o")
      set(fixture_exe "${CMAKE_CURRENT_BINARY_DIR}/${fixture_name}")
      add_custom_command(
        OUTPUT ${fixture_obj}
        COMMAND ${CLANG_EXEC} -target arm64-apple-macos14 -c ${fixture_src}
                -o ${fixture_obj}
        DEPENDS ${fixture_src}
        COMMENT "Assembling ${fixture_name} (AArch64 Mach-O)"
        VERBATIM)
      add_custom_command(
        OUTPUT ${fixture_exe}
        COMMAND ${MACHO_LLD_EXEC} -flavor darwin -arch arm64
                -platform_version macos 14.0 14.0 -e _main
                -o ${fixture_exe} ${fixture_obj}
        DEPENDS ${fixture_obj}
        COMMENT "Linking ${fixture_name} (AArch64 Mach-O)"
        VERBATIM)
      list(APPEND TEST_OBJECTS ${fixture_exe})
    endforeach()
  endif()
endif()

# A fixture for another architecture can include the x86-64 source of the
# same name; it is rebuilt when that source changes.
function(neverd_shared_fixture_source src out)
  set(shared)
  foreach(name test_extern_calls test_extern_table test_return_join)
    if(src MATCHES "/${name}_")
      set(shared ${CMAKE_CURRENT_SOURCE_DIR}/x86_64/${name}.c)
    endif()
  endforeach()
  set(${out} ${shared} PARENT_SCOPE)
endfunction()

foreach(src ${X86_64_TEST_SOURCES})
  get_filename_component(base ${src} NAME_WE)
  set(obj "${CMAKE_CURRENT_BINARY_DIR}/${base}.o")
  set(extra_flags)
  if(src MATCHES "test_jumptable_cgoto")
    # -O0 keeps the computed-goto label table decoupled from the indirect branch
    # by a spill/reload relay (the shared multi-site dispatch the const-base
    # absolute resolver recovers); -O1 would inline the load into the branch.
    set(extra_flags -O0)
  elseif(src MATCHES "test_jumptable_recursive")
    # A position-independent table, whose offsets carry no relocation.
    set(extra_flags -O1 -fPIC)
  elseif(src MATCHES "test_jumptable_guard_chain")
    # -O0 compares a sparse switch's cases one by one, and the dense switch
    # after it gets a position-independent table.
    set(extra_flags -O0 -fPIC)
  elseif(src MATCHES "test_switch|test_jumptable")
    set(extra_flags -O1)
  elseif(src MATCHES "test_bmi")
    set(extra_flags -mbmi -mbmi2 -mlzcnt -mpopcnt -mcrc32)
  elseif(src MATCHES "test_adx")
    set(extra_flags -madx -mbmi -mlzcnt -mpopcnt -mmovbe)
  elseif(src MATCHES "test_sse_avx")
    set(extra_flags -msse4.2 -mavx)
  elseif(src MATCHES "test_flags_misc")
    set(extra_flags -mbmi -mlzcnt -mpopcnt)
  elseif(src MATCHES "test_debug_records|test_debug_params")
    # The records and signatures under test come from the DWARF description.
    set(extra_flags -g)
  elseif(src MATCHES "test_o0_switch_break")
    # A position-independent table: its entries carry no relocation, so the
    # break-only case blocks they name are not retained as address-taken.
    set(extra_flags -fPIC)
  elseif(src MATCHES "test_return_join")
    set(extra_flags -O2)
  elseif(src MATCHES "test_extern_calls_nopic")
    set(extra_flags -O2 -fno-pic -fcommon)
  elseif(src MATCHES "test_extern_calls")
    # Position-independent, so its data references go through the GOT.
    set(extra_flags -O2 -fPIC -fcommon)
  elseif(src MATCHES "test_extern_table")
    set(extra_flags -O2 -fno-pic)
  endif()
  add_custom_command(
    OUTPUT ${obj}
    COMMAND ${CLANG_EXEC} -target x86_64-linux-gnu -nostdlib -static
            -O0 -fno-stack-protector -fno-pie ${extra_flags} -c
            ${CMAKE_CURRENT_SOURCE_DIR}/${src} -o ${obj}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/${src}
    COMMENT "Compiling ${src} -> ${base}.o (x86_64 ELF)"
  )
  list(APPEND TEST_OBJECTS ${obj})
endforeach()

foreach(src ${X86_32_TEST_SOURCES})
  neverd_shared_fixture_source(${src} shared_src)
  get_filename_component(base ${src} NAME_WE)
  set(obj "${CMAKE_CURRENT_BINARY_DIR}/${base}.o")
  set(x86_32_extra_flags)
  if(src MATCHES "test_fp32")
    set(x86_32_extra_flags -msse2)
  elseif(src MATCHES "test_debug_params32")
    # The signatures under test come from the DWARF description.
    set(x86_32_extra_flags -g)
  elseif(src MATCHES "test_debug_regparm32")
    # Optimized, the description locates each parameter where it enters.
    set(x86_32_extra_flags -g -O2)
  elseif(src MATCHES "test_return_join")
    set(x86_32_extra_flags -O2)
  elseif(src MATCHES "test_extern_calls_nopic")
    set(x86_32_extra_flags -O2 -fno-pic -fcommon)
  elseif(src MATCHES "test_extern_calls")
    set(x86_32_extra_flags -O2 -fPIC -fcommon)
  elseif(src MATCHES "test_extern_table")
    set(x86_32_extra_flags -O2 -fno-pic)
  elseif(src MATCHES "test_jumptable_foreign_store")
    # -O0 PIC: the GOT base is spilled once and reloaded in the loop.
    set(x86_32_extra_flags -fPIC)
  elseif(src MATCHES "test_jumptable_realigned_frame")
    # Every prologue aligns ESP, and locals are addressed from the result.
    set(x86_32_extra_flags -fPIC -mstackrealign)
  endif()
  add_custom_command(
    OUTPUT ${obj}
    COMMAND ${CLANG_EXEC} -target i386-linux-gnu -m32 -nostdlib -static
            -O0 -fno-stack-protector -fno-pie ${x86_32_extra_flags} -c
            ${CMAKE_CURRENT_SOURCE_DIR}/${src} -o ${obj}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/${src} ${shared_src}
    COMMENT "Compiling ${src} -> ${base}.o (i386 ELF)"
  )
  list(APPEND TEST_OBJECTS ${obj})
endforeach()

set(stack_cgoto_i386_pic_src
    "${CMAKE_CURRENT_SOURCE_DIR}/x86_32/test_jumptable_stack_loc8_pic.c")
set(stack_cgoto_i386_pic_obj
    "${CMAKE_CURRENT_BINARY_DIR}/test_jumptable_stack_loc8_pic.o")
add_custom_command(
  OUTPUT ${stack_cgoto_i386_pic_obj}
  COMMAND ${CLANG_EXEC} -target i386-linux-gnu -nostdlib -c -O0
          -fno-stack-protector -fno-exceptions -fno-unwind-tables
          -fno-asynchronous-unwind-tables -march=pentium4
          ${stack_cgoto_i386_pic_src} -o ${stack_cgoto_i386_pic_obj}
  DEPENDS ${stack_cgoto_i386_pic_src}
  COMMENT "Compiling PIC i386 stack-materialized jump-table fixture")
list(APPEND TEST_OBJECTS ${stack_cgoto_i386_pic_obj})

# Keep exact adjacent table ownership probes independent of compiler loop
# peeling: two five-entry GOTOFF runs and two dispatches per run.
set(i386_adjacent_twotable_src
    "${CMAKE_CURRENT_SOURCE_DIR}/x86_32/test_i386_adjacent_gotoff.S")
set(i386_adjacent_twotable_obj
    "${CMAKE_CURRENT_BINARY_DIR}/test_i386_adjacent_twotable.o")
add_custom_command(
  OUTPUT ${i386_adjacent_twotable_obj}
  COMMAND ${CLANG_EXEC} -target i386-linux-gnu -nostdlib -nostdlibinc -c -O2
          -fno-stack-protector -fno-exceptions -fno-unwind-tables
          -fno-asynchronous-unwind-tables -march=pentium4
          ${i386_adjacent_twotable_src} -o ${i386_adjacent_twotable_obj}
  DEPENDS ${i386_adjacent_twotable_src}
  COMMENT "Assembling adjacent i386 GOTOFF tables")
list(APPEND TEST_OBJECTS ${i386_adjacent_twotable_obj})

# O0 uses an EBP-relative GOT spill across three independent switch loops.
set(i386_three_switch_loops_src
    "${CMAKE_CURRENT_SOURCE_DIR}/x86_32/test_i386_three_switch_loops.c")
set(i386_three_switch_loops_obj
    "${CMAKE_CURRENT_BINARY_DIR}/test_i386_three_switch_loops.o")
add_custom_command(
  OUTPUT ${i386_three_switch_loops_obj}
  COMMAND ${CLANG_EXEC} -target i386-linux-gnu -nostdlib -nostdlibinc -c -O0
          -fno-stack-protector -fno-exceptions -fno-unwind-tables
          -fno-asynchronous-unwind-tables -march=pentium4
          ${i386_three_switch_loops_src} -o ${i386_three_switch_loops_obj}
  DEPENDS ${i386_three_switch_loops_src}
  COMMENT "Compiling O0 i386 PIC switch loops with a shared GOT spill")
list(APPEND TEST_OBJECTS ${i386_three_switch_loops_obj})

# A third adjacent run must join the same all-or-nothing ownership proof.
set(i386_three_switch_loops_o2_obj
    "${CMAKE_CURRENT_BINARY_DIR}/test_i386_three_switch_loops_o2.o")
add_custom_command(
  OUTPUT ${i386_three_switch_loops_o2_obj}
  COMMAND ${CLANG_EXEC} -target i386-linux-gnu -nostdlib -nostdlibinc -c -O2
          -fno-stack-protector -fno-exceptions -fno-unwind-tables
          -fno-asynchronous-unwind-tables -march=pentium4
          -DNEVERD_GOTOFF_THREE_RUNS=1
          ${i386_adjacent_twotable_src} -o ${i386_three_switch_loops_o2_obj}
  DEPENDS ${i386_adjacent_twotable_src}
  COMMENT "Assembling three-run i386 GOTOFF tables")
list(APPEND TEST_OBJECTS ${i386_three_switch_loops_o2_obj})

# A GOT spill beside a masked byte ring: mask 15 misses the slot, 31 may not.
set(i386_ring_spill_src "${CMAKE_CURRENT_SOURCE_DIR}/x86_32/test_i386_ring_spill.S")
foreach(ring_mask 15 31)
  set(i386_ring_spill_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_i386_ring_spill_${ring_mask}.o")
  add_custom_command(
    OUTPUT ${i386_ring_spill_obj}
    COMMAND ${CLANG_EXEC} -target i386-linux-gnu -nostdlib -nostdlibinc -c
            -DRING_MASK=${ring_mask} ${i386_ring_spill_src}
            -o ${i386_ring_spill_obj}
    DEPENDS ${i386_ring_spill_src}
    COMMENT "Assembling the i386 GOT spill beside a ring of mask ${ring_mask}")
  list(APPEND TEST_OBJECTS ${i386_ring_spill_obj})
  # The same ring behind an aligned vector clear: 1 before the spill, where a
  # peeled first iteration has it, 2 in the loop between spill and reload.
  foreach(aligned_clear 1 2)
    set(i386_ring_clear_obj
        "${CMAKE_CURRENT_BINARY_DIR}/test_i386_ring_spill_${ring_mask}_clear${aligned_clear}.o")
    add_custom_command(
      OUTPUT ${i386_ring_clear_obj}
      COMMAND ${CLANG_EXEC} -target i386-linux-gnu -nostdlib -nostdlibinc -c
              -DRING_MASK=${ring_mask} -DALIGNED_CLEAR=${aligned_clear}
              ${i386_ring_spill_src} -o ${i386_ring_clear_obj}
      DEPENDS ${i386_ring_spill_src}
      COMMENT "Assembling the i386 GOT spill beside a cleared ring of mask ${ring_mask}, form ${aligned_clear}")
    list(APPEND TEST_OBJECTS ${i386_ring_clear_obj})
  endforeach()
endforeach()

set(i386_adjacent_function_pointer_src
    "${CMAKE_CURRENT_SOURCE_DIR}/x86_32/test_i386_adjacent_function_pointer_runs.S")
set(i386_adjacent_function_pointer_obj
    "${CMAKE_CURRENT_BINARY_DIR}/test_i386_adjacent_function_pointer_runs.o")
add_custom_command(
  OUTPUT ${i386_adjacent_function_pointer_obj}
  COMMAND ${CLANG_EXEC} -target i386-linux-gnu -nostdlib -nostdlibinc -c
          ${i386_adjacent_function_pointer_src}
          -o ${i386_adjacent_function_pointer_obj}
  DEPENDS ${i386_adjacent_function_pointer_src}
  COMMENT "Compiling adjacent i386 GOT-relative function-pointer runs")
list(APPEND TEST_OBJECTS ${i386_adjacent_function_pointer_obj})

foreach(src ${AARCH64_TEST_SOURCES})
  neverd_shared_fixture_source(${src} shared_src)
  get_filename_component(base ${src} NAME_WE)
  set(obj "${CMAKE_CURRENT_BINARY_DIR}/${base}.o")
  set(a64_extra_flags)
  if(src MATCHES "test_jumptable_index_identity_a64")
    set(a64_extra_flags -O1 -march=armv8.1-a+lse)
  elseif(src MATCHES "test_switch|test_jumptable")
    set(a64_extra_flags -O1)
  elseif(src MATCHES "test_fp_a64")
    set(a64_extra_flags -march=armv8.6-a+bf16)
  elseif(src MATCHES "test_hbc_a64")
    set(a64_extra_flags -march=armv8.8-a+hbc)
  elseif(src MATCHES "test_mem_a64")
    set(a64_extra_flags -march=armv8.4-a)
  elseif(src MATCHES "test_faminmax_a64")
    set(a64_extra_flags -march=armv9.4-a+faminmax)
  elseif(src MATCHES "test_atomic_a64")
    set(a64_extra_flags -march=armv9.4-a+lse128+the+d128+rcpc3)
  elseif(src MATCHES "test_lse_builtin_a64")
    set(a64_extra_flags -march=armv8.1-a+lse)
  elseif(src MATCHES "test_mops_a64")
    set(a64_extra_flags -march=armv8.8-a+mops)
  elseif(src MATCHES "test_mte_a64")
    set(a64_extra_flags -march=armv8.5-a+memtag)
  elseif(src MATCHES "test_pauth_a64")
    set(a64_extra_flags -march=armv8.3-a+pauth)
  elseif(src MATCHES "test_entry_register_a64")
    set(a64_extra_flags -march=armv8.3-a+crypto+pauth)
  elseif(src MATCHES "test_sve_(length|state|store)_a64")
    set(a64_extra_flags -march=armv8.2-a+sve -msve-vector-bits=256)
  elseif(src MATCHES "test_return_join")
    set(a64_extra_flags -O2)
  elseif(src MATCHES "test_extern_calls_nopic")
    set(a64_extra_flags -O2 -fno-pic -fcommon)
  elseif(src MATCHES "test_extern_calls")
    set(a64_extra_flags -O2 -fPIC -fcommon)
  elseif(src MATCHES "test_extern_table")
    set(a64_extra_flags -O2 -fno-pic)
  endif()
  add_custom_command(
    OUTPUT ${obj}
    COMMAND ${CLANG_EXEC} -target aarch64-linux-gnu -nostdlib -static
            -O0 -fno-stack-protector ${a64_extra_flags} -c
            ${CMAKE_CURRENT_SOURCE_DIR}/${src} -o ${obj}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/${src} ${shared_src}
    COMMENT "Compiling ${src} -> ${base}.o (AArch64 ELF)"
  )
  list(APPEND TEST_OBJECTS ${obj})
endforeach()

foreach(src ${ARM32_TEST_SOURCES})
  neverd_shared_fixture_source(${src} shared_src)
  get_filename_component(base ${src} NAME_WE)
  set(obj "${CMAKE_CURRENT_BINARY_DIR}/${base}.o")
  set(arm_extra_flags)
  if(src MATCHES "test_switch|test_jumptable")
    set(arm_extra_flags -O1)
  elseif(src MATCHES "test_return_join")
    set(arm_extra_flags -O2)
  elseif(src MATCHES "test_extern_calls_nopic")
    set(arm_extra_flags -O2 -fno-pic -fcommon)
  elseif(src MATCHES "test_extern_calls")
    set(arm_extra_flags -O2 -fPIC -fcommon)
  elseif(src MATCHES "test_extern_table")
    set(arm_extra_flags -O2 -fno-pic)
  endif()
  add_custom_command(
    OUTPUT ${obj}
    COMMAND ${CLANG_EXEC} -target arm-linux-gnueabi -march=armv7-a -nostdlib -static
            -O0 -fno-stack-protector -marm ${arm_extra_flags} -c
            ${CMAKE_CURRENT_SOURCE_DIR}/${src} -o ${obj}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/${src} ${shared_src}
    COMMENT "Compiling ${src} -> ${base}.o (ARM32 ELF)"
  )
  list(APPEND TEST_OBJECTS ${obj})
endforeach()

# --- Compile patch-specific test sources (no inline asm) ---
set(PATCH_TEST_SOURCES_X64 x86_64/test_patch_switch.c x86_64/test_patch_xcall.c)
set(PATCH_TEST_SOURCES_A64 aarch64/test_patch_switch_a64.c aarch64/test_patch_xcall_a64.c)
set(PATCH_TEST_SOURCES_ARM arm32/test_patch_switch_arm.c arm32/test_patch_xcall_arm.c)

foreach(src ${PATCH_TEST_SOURCES_X64})
  get_filename_component(base ${src} NAME_WE)
  set(obj "${CMAKE_CURRENT_BINARY_DIR}/${base}.o")
  add_custom_command(
    OUTPUT ${obj}
    COMMAND ${CLANG_EXEC} -target x86_64-linux-gnu -nostdlib -static
            -O1 -fno-stack-protector -fno-pie -c
            ${CMAKE_CURRENT_SOURCE_DIR}/${src} -o ${obj}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/${src}
    COMMENT "Compiling ${src} -> ${base}.o (x86_64 ELF)")
  list(APPEND TEST_OBJECTS ${obj})
endforeach()
foreach(src ${PATCH_TEST_SOURCES_A64})
  get_filename_component(base ${src} NAME_WE)
  set(obj "${CMAKE_CURRENT_BINARY_DIR}/${base}.o")
  add_custom_command(
    OUTPUT ${obj}
    COMMAND ${CLANG_EXEC} -target aarch64-linux-gnu -nostdlib -static
            -O1 -fno-stack-protector -c
            ${CMAKE_CURRENT_SOURCE_DIR}/${src} -o ${obj}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/${src}
    COMMENT "Compiling ${src} -> ${base}.o (AArch64 ELF)")
  list(APPEND TEST_OBJECTS ${obj})
endforeach()
foreach(src ${PATCH_TEST_SOURCES_ARM})
  get_filename_component(base ${src} NAME_WE)
  set(obj "${CMAKE_CURRENT_BINARY_DIR}/${base}.o")
  add_custom_command(
    OUTPUT ${obj}
    COMMAND ${CLANG_EXEC} -target arm-linux-gnueabi -march=armv7-a -nostdlib -static
            -O1 -fno-stack-protector -marm -c
            ${CMAKE_CURRENT_SOURCE_DIR}/${src} -o ${obj}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/${src}
    COMMENT "Compiling ${src} -> ${base}.o (ARM32 ELF)")
  list(APPEND TEST_OBJECTS ${obj})
endforeach()

# --- Compile COFF/PE test binary ---
find_program(LLD_LINK_EXEC lld-link)

# Fixed i686 instructions preserve a CALL table in executable storage and a
# JMP table in .rdata across compiler versions. No external runtime is needed.
set(_mingw_style_dir "${CMAKE_CURRENT_BINARY_DIR}/mingw-style")
set(_mingw_style_src
    "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/test_coff_mingw_style_tables.s")
set(_mingw_style_obj "${_mingw_style_dir}/test_coff_mingw_style_tables.obj")
set(_mingw_style_exe "${_mingw_style_dir}/test_coff_mingw_style_tables.exe")
if(LLD_LINK_EXEC AND CLANG_EXEC)
  add_custom_command(
    OUTPUT "${_mingw_style_obj}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${_mingw_style_dir}"
    COMMAND ${CLANG_EXEC} -target i686-pc-windows-msvc -c
            ${_mingw_style_src} -o "${_mingw_style_obj}"
    DEPENDS "${_mingw_style_src}" VERBATIM)
  add_custom_command(
    OUTPUT "${_mingw_style_exe}"
    COMMAND "${LLD_LINK_EXEC}" /machine:x86 /subsystem:console /entry:main
            /nodefaultlib /safeseh:no /base:0x400000 "${_mingw_style_obj}" "/out:${_mingw_style_exe}"
    DEPENDS "${_mingw_style_obj}" VERBATIM)
  add_custom_target(neverd-mingw-style-tables-fixture
    DEPENDS "${_mingw_style_exe}")
  foreach(_consumer NeverDLiftTests NeverDRelocatedFunctionEntryTests)
    add_dependencies(${_consumer} neverd-mingw-style-tables-fixture)
    target_compile_definitions(${_consumer} PRIVATE
      NEVERD_MINGW_STYLE_TABLES_FIXTURE="${_mingw_style_exe}"
      NEVERD_MINGW_STYLE_TABLES_SOURCE="${_mingw_style_src}")
  endforeach()
  target_compile_definitions(NeverDRelocatedFunctionEntryTests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
endif()
if(LLD_LINK_EXEC)
  set(call_arg_phi_a64_pe_src
      "${CMAKE_CURRENT_SOURCE_DIR}/aarch64/test_call_arg_phi_a64_pe.s")
  set(call_arg_phi_a64_pe_def
      "${CMAKE_CURRENT_SOURCE_DIR}/aarch64/test_call_arg_phi_a64_pe.def")
  set(call_arg_phi_a64_pe_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_call_arg_phi_a64_pe.obj")
  set(call_arg_phi_a64_pe_import_lib
      "${CMAKE_CURRENT_BINARY_DIR}/test_call_arg_phi_a64_pe.lib")
  set(call_arg_phi_a64_pe_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_call_arg_phi_a64_pe.exe")
  add_custom_command(
    OUTPUT ${call_arg_phi_a64_pe_obj}
    COMMAND ${CLANG_EXEC} -target aarch64-pc-windows-msvc -c
            ${call_arg_phi_a64_pe_src} -o ${call_arg_phi_a64_pe_obj}
    DEPENDS ${call_arg_phi_a64_pe_src}
    COMMENT "Compiling AArch64 PE call-argument PHI fixture")
  add_custom_command(
    OUTPUT ${call_arg_phi_a64_pe_import_lib}
    COMMAND ${LLD_LINK_EXEC} /dll /noentry /machine:arm64
            /def:${call_arg_phi_a64_pe_def}
            /implib:${call_arg_phi_a64_pe_import_lib}
            /out:${CMAKE_CURRENT_BINARY_DIR}/test_call_arg_phi_provider_a64_pe.dll
    DEPENDS ${call_arg_phi_a64_pe_def}
    COMMENT "Generating AArch64 PE call-argument import library")
  add_custom_command(
    OUTPUT ${call_arg_phi_a64_pe_exe}
    COMMAND ${LLD_LINK_EXEC} /machine:arm64 /entry:start /subsystem:console
            /nodefaultlib ${call_arg_phi_a64_pe_obj}
            ${call_arg_phi_a64_pe_import_lib}
            /out:${call_arg_phi_a64_pe_exe}
    DEPENDS ${call_arg_phi_a64_pe_obj} ${call_arg_phi_a64_pe_import_lib}
    COMMENT "Linking AArch64 PE call-argument PHI fixture")
  list(APPEND TEST_OBJECTS ${call_arg_phi_a64_pe_obj}
                           ${call_arg_phi_a64_pe_import_lib}
                           ${call_arg_phi_a64_pe_exe})

  set(native_pointer_pe_src
      "${CMAKE_CURRENT_SOURCE_DIR}/format/test_pe_pointer_reloc_x64.s")
  set(native_pointer_pe_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_pe_pointer_reloc_x64.obj")
  set(native_pointer_pe_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_pe_pointer_reloc_x64.exe")
  set(native_pointer_pe_x86_src
      "${CMAKE_CURRENT_SOURCE_DIR}/format/test_pe_pointer_reloc_x86.s")
  set(native_pointer_pe_x86_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_pe_pointer_reloc_x86.obj")
  set(native_pointer_pe_x86_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_pe_pointer_reloc_x86.exe")
  add_custom_command(
    OUTPUT ${native_pointer_pe_obj}
    COMMAND ${CLANG_EXEC} -target x86_64-pc-windows-msvc -c
            ${native_pointer_pe_src} -o ${native_pointer_pe_obj}
    DEPENDS ${native_pointer_pe_src}
    COMMENT "Compiling x64 PE pointer-relocation fixture")
  add_custom_command(
    OUTPUT ${native_pointer_pe_exe}
    COMMAND ${LLD_LINK_EXEC} /entry:main /subsystem:console /nodefaultlib
            /machine:x64 /dynamicbase /fixed:no ${native_pointer_pe_obj}
            /out:${native_pointer_pe_exe}
    DEPENDS ${native_pointer_pe_obj}
    COMMENT "Linking x64 PE pointer-relocation fixture")
  add_custom_command(
    OUTPUT ${native_pointer_pe_x86_obj}
    COMMAND ${CLANG_EXEC} -target i686-pc-windows-msvc -c
            ${native_pointer_pe_x86_src} -o ${native_pointer_pe_x86_obj}
    DEPENDS ${native_pointer_pe_x86_src}
    COMMENT "Compiling x86 PE pointer-relocation fixture")
  add_custom_command(
    OUTPUT ${native_pointer_pe_x86_exe}
    COMMAND ${LLD_LINK_EXEC} /entry:start /subsystem:console /nodefaultlib
            /machine:x86 /safeseh:no /dynamicbase /fixed:no
            ${native_pointer_pe_x86_obj} /out:${native_pointer_pe_x86_exe}
    DEPENDS ${native_pointer_pe_x86_obj}
    COMMENT "Linking x86 PE pointer-relocation fixture")
  list(APPEND TEST_OBJECTS ${native_pointer_pe_obj} ${native_pointer_pe_exe}
                           ${native_pointer_pe_x86_obj}
                           ${native_pointer_pe_x86_exe})

  set(rematerialized_table_a64_pe_src
      "${CMAKE_CURRENT_SOURCE_DIR}/format/test_rematerialized_table_base_a64_pe.s")
  set(rematerialized_table_a64_pe_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_rematerialized_table_base_a64_pe.obj")
  set(rematerialized_table_a64_pe_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_rematerialized_table_base_a64_pe.exe")
  set(rematerialized_table_x64_pe_src
      "${CMAKE_CURRENT_SOURCE_DIR}/format/test_rematerialized_table_base_x64_pe.s")
  set(rematerialized_table_x64_pe_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_rematerialized_table_base_x64_pe.obj")
  set(rematerialized_table_x64_pe_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_rematerialized_table_base_x64_pe.exe")
  add_custom_command(
    OUTPUT ${rematerialized_table_a64_pe_obj}
    COMMAND ${CLANG_EXEC} -target aarch64-pc-windows-msvc -c
            ${rematerialized_table_a64_pe_src}
            -o ${rematerialized_table_a64_pe_obj}
    DEPENDS ${rematerialized_table_a64_pe_src}
    COMMENT "Compiling AArch64 PE rematerialized table-base fixture")
  add_custom_command(
    OUTPUT ${rematerialized_table_a64_pe_exe}
    COMMAND ${LLD_LINK_EXEC} /machine:arm64 /entry:start /subsystem:console
            /nodefaultlib /dynamicbase /fixed:no
            ${rematerialized_table_a64_pe_obj}
            /out:${rematerialized_table_a64_pe_exe}
    DEPENDS ${rematerialized_table_a64_pe_obj}
    COMMENT "Linking AArch64 PE rematerialized table-base fixture")
  add_custom_command(
    OUTPUT ${rematerialized_table_x64_pe_obj}
    COMMAND ${CLANG_EXEC} -target x86_64-pc-windows-msvc -c
            ${rematerialized_table_x64_pe_src}
            -o ${rematerialized_table_x64_pe_obj}
    DEPENDS ${rematerialized_table_x64_pe_src}
    COMMENT "Compiling x64 PE rematerialized table-base fixture")
  add_custom_command(
    OUTPUT ${rematerialized_table_x64_pe_exe}
    COMMAND ${LLD_LINK_EXEC} /machine:x64 /entry:main /subsystem:console
            /nodefaultlib /dynamicbase /fixed:no
            ${rematerialized_table_x64_pe_obj}
            /out:${rematerialized_table_x64_pe_exe}
    DEPENDS ${rematerialized_table_x64_pe_obj}
    COMMENT "Linking x64 PE rematerialized table-base fixture")
  list(APPEND TEST_OBJECTS
       ${rematerialized_table_a64_pe_obj}
       ${rematerialized_table_a64_pe_exe}
       ${rematerialized_table_x64_pe_obj}
       ${rematerialized_table_x64_pe_exe})

  set(reentrant_feasible_phi_a64_pe_src
      "${CMAKE_CURRENT_SOURCE_DIR}/format/test_reentrant_feasible_phi_a64_pe.s")
  set(reentrant_feasible_phi_a64_pe_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_reentrant_feasible_phi_a64_pe.obj")
  set(reentrant_feasible_phi_a64_pe_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_reentrant_feasible_phi_a64_pe.exe")
  add_custom_command(
    OUTPUT ${reentrant_feasible_phi_a64_pe_obj}
    COMMAND ${CLANG_EXEC} -target aarch64-pc-windows-msvc -c
            ${reentrant_feasible_phi_a64_pe_src}
            -o ${reentrant_feasible_phi_a64_pe_obj}
    DEPENDS ${reentrant_feasible_phi_a64_pe_src}
    COMMENT "Compiling AArch64 PE reentrant feasible-edge PHI fixture")
  add_custom_command(
    OUTPUT ${reentrant_feasible_phi_a64_pe_exe}
    COMMAND ${LLD_LINK_EXEC} /machine:arm64 /entry:start /subsystem:console
            /nodefaultlib /dynamicbase /fixed:no
            ${reentrant_feasible_phi_a64_pe_obj}
            /out:${reentrant_feasible_phi_a64_pe_exe}
    DEPENDS ${reentrant_feasible_phi_a64_pe_obj}
    COMMENT "Linking AArch64 PE reentrant feasible-edge PHI fixture")
  list(APPEND TEST_OBJECTS
       ${reentrant_feasible_phi_a64_pe_obj}
       ${reentrant_feasible_phi_a64_pe_exe})

  set(writable_pointer_induction_a64_pe_src
      "${CMAKE_CURRENT_SOURCE_DIR}/format/test_writable_pointer_table_induction_a64_pe.s")
  set(writable_pointer_induction_a64_pe_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_writable_pointer_table_induction_a64_pe.obj")
  set(writable_pointer_induction_a64_pe_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_writable_pointer_table_induction_a64_pe.exe")
  set(writable_pointer_induction_x64_pe_src
      "${CMAKE_CURRENT_SOURCE_DIR}/format/test_writable_pointer_table_induction_x64_pe.s")
  set(writable_pointer_induction_x64_pe_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_writable_pointer_table_induction_x64_pe.obj")
  set(writable_pointer_induction_x64_pe_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_writable_pointer_table_induction_x64_pe.exe")
  add_custom_command(
    OUTPUT ${writable_pointer_induction_a64_pe_obj}
    COMMAND ${CLANG_EXEC} -target aarch64-pc-windows-msvc -c
            ${writable_pointer_induction_a64_pe_src}
            -o ${writable_pointer_induction_a64_pe_obj}
    DEPENDS ${writable_pointer_induction_a64_pe_src}
    COMMENT "Compiling AArch64 PE writable pointer-table induction fixture")
  add_custom_command(
    OUTPUT ${writable_pointer_induction_a64_pe_exe}
    COMMAND ${LLD_LINK_EXEC} /machine:arm64 /entry:start /subsystem:console
            /nodefaultlib /dynamicbase /fixed:no
            ${writable_pointer_induction_a64_pe_obj}
            /out:${writable_pointer_induction_a64_pe_exe}
    DEPENDS ${writable_pointer_induction_a64_pe_obj}
    COMMENT "Linking AArch64 PE writable pointer-table induction fixture")
  add_custom_command(
    OUTPUT ${writable_pointer_induction_x64_pe_obj}
    COMMAND ${CLANG_EXEC} -target x86_64-pc-windows-msvc -c
            ${writable_pointer_induction_x64_pe_src}
            -o ${writable_pointer_induction_x64_pe_obj}
    DEPENDS ${writable_pointer_induction_x64_pe_src}
    COMMENT "Compiling x64 PE writable pointer-table induction fixture")
  add_custom_command(
    OUTPUT ${writable_pointer_induction_x64_pe_exe}
    COMMAND ${LLD_LINK_EXEC} /machine:x64 /entry:main /subsystem:console
            /nodefaultlib /dynamicbase /fixed:no
            ${writable_pointer_induction_x64_pe_obj}
            /out:${writable_pointer_induction_x64_pe_exe}
    DEPENDS ${writable_pointer_induction_x64_pe_obj}
    COMMENT "Linking x64 PE writable pointer-table induction fixture")
  list(APPEND TEST_OBJECTS
       ${writable_pointer_induction_a64_pe_obj}
       ${writable_pointer_induction_a64_pe_exe}
       ${writable_pointer_induction_x64_pe_obj}
       ${writable_pointer_induction_x64_pe_exe})

  set(coff_src "${CMAKE_CURRENT_SOURCE_DIR}/x86_64/test_patch_coff.c")
  set(coff_obj "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff.obj")
  set(coff_exe "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff.exe")
  add_custom_command(
    OUTPUT ${coff_obj}
    COMMAND ${CLANG_EXEC} -target x86_64-pc-windows-msvc -O1
            -fno-inline-functions -c ${coff_src} -o ${coff_obj}
    DEPENDS ${coff_src}
    COMMENT "Compiling test_patch_coff.c -> .obj (x86_64 COFF)")
  add_custom_command(
    OUTPUT ${coff_exe}
    COMMAND ${LLD_LINK_EXEC} /entry:mainCRTStartup /subsystem:console /nodefaultlib ${coff_obj} /out:${coff_exe}
    DEPENDS ${coff_obj}
    COMMENT "Linking test_patch_coff.obj -> .exe (x86_64 PE)")
  list(APPEND TEST_OBJECTS ${coff_obj} ${coff_exe})

  set(coff_seh_guard_src
      "${CMAKE_CURRENT_SOURCE_DIR}/x86_64/test_patch_coff_seh_guard.s")
  set(coff_seh_guard_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff_seh_guard.obj")
  set(coff_seh_guard_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff_seh_guard.exe")
  add_custom_command(
    OUTPUT ${coff_seh_guard_obj}
    COMMAND ${CLANG_EXEC} -target x86_64-pc-windows-msvc -c
            ${coff_seh_guard_src} -o ${coff_seh_guard_obj}
    DEPENDS ${coff_seh_guard_src}
    COMMENT "Compiling guarded x64 SEH fixture")
  add_custom_command(
    OUTPUT ${coff_seh_guard_exe}
    COMMAND ${LLD_LINK_EXEC} /entry:seh_fixture_entry /subsystem:console
            /nodefaultlib /guard:cf /guard:ehcont
            /export:guarded_main /export:may_throw_stub
            /export:__C_specific_handler ${coff_seh_guard_obj}
            /out:${coff_seh_guard_exe}
    DEPENDS ${coff_seh_guard_obj}
    COMMENT "Linking guarded x64 SEH fixture")
  list(APPEND TEST_OBJECTS ${coff_seh_guard_obj} ${coff_seh_guard_exe})

  set(coff_seh_nested_src
      "${CMAKE_CURRENT_SOURCE_DIR}/x86_64/test_patch_coff_seh_nested.s")
  set(coff_seh_nested_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff_seh_nested.obj")
  set(coff_seh_nested_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff_seh_nested.exe")
  add_custom_command(
    OUTPUT ${coff_seh_nested_obj}
    COMMAND ${CLANG_EXEC} -target x86_64-pc-windows-msvc -c
            ${coff_seh_nested_src} -o ${coff_seh_nested_obj}
    DEPENDS ${coff_seh_nested_src}
    COMMENT "Compiling nested x64 SEH fixture")
  add_custom_command(
    OUTPUT ${coff_seh_nested_exe}
    COMMAND ${LLD_LINK_EXEC} /entry:nested_entry /subsystem:console
            /nodefaultlib /export:nested_main /export:nested_may_throw
            /export:__C_specific_handler ${coff_seh_nested_obj}
            /out:${coff_seh_nested_exe}
    DEPENDS ${coff_seh_nested_obj}
    COMMENT "Linking nested x64 SEH fixture")
  list(APPEND TEST_OBJECTS ${coff_seh_nested_obj} ${coff_seh_nested_exe})

  # One CF-instrumented object, linked without /guard:cf (CF_INSTRUMENTED
  # only) and with it (enforced).
  set(coff_guard_src "${CMAKE_CURRENT_SOURCE_DIR}/x86_64/test_patch_coff_guard.c")
  set(coff_guard_obj "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff_guard.obj")
  set(coff_guard_dormant_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff_guard_dormant.exe")
  set(coff_guard_enforced_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff_guard_enforced.exe")
  add_custom_command(
    OUTPUT ${coff_guard_obj}
    COMMAND ${CLANG_EXEC} -target x86_64-pc-windows-msvc -O1
            -fno-inline-functions -Xclang -cfguard -c ${coff_guard_src}
            -o ${coff_guard_obj}
    DEPENDS ${coff_guard_src}
    COMMENT "Compiling CF-instrumented x64 COFF fixture")
  add_custom_command(
    OUTPUT ${coff_guard_dormant_exe}
    COMMAND ${LLD_LINK_EXEC} /entry:mainCRTStartup /subsystem:console
            /nodefaultlib ${coff_guard_obj} /out:${coff_guard_dormant_exe}
    DEPENDS ${coff_guard_obj}
    COMMENT "Linking CF-instrumented x64 PE without /guard:cf")
  add_custom_command(
    OUTPUT ${coff_guard_enforced_exe}
    COMMAND ${LLD_LINK_EXEC} /entry:mainCRTStartup /subsystem:console
            /nodefaultlib /guard:cf ${coff_guard_obj}
            /out:${coff_guard_enforced_exe}
    DEPENDS ${coff_guard_obj}
    COMMENT "Linking CF-instrumented x64 PE with /guard:cf")
  list(APPEND TEST_OBJECTS ${coff_guard_obj} ${coff_guard_dormant_exe}
       ${coff_guard_enforced_exe})

  set(mingw_startup_seh_src
      "${CMAKE_CURRENT_SOURCE_DIR}/x86_64/test_mingw_startup_seh.s")
  set(mingw_startup_seh_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_mingw_startup_seh.obj")
  set(mingw_startup_seh_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_mingw_startup_seh.exe")
  add_custom_command(
    OUTPUT ${mingw_startup_seh_obj}
    COMMAND ${CLANG_EXEC} -target x86_64-pc-windows-msvc -c
            ${mingw_startup_seh_src} -o ${mingw_startup_seh_obj}
    DEPENDS ${mingw_startup_seh_src}
    COMMENT "Compiling MinGW-style x64 SEH startup fixture")
  add_custom_command(
    OUTPUT ${mingw_startup_seh_exe}
    COMMAND ${LLD_LINK_EXEC} /entry:mingw_entry /subsystem:console
            /nodefaultlib /export:mingw_entry /export:mingw_entry_fpreset
            /export:startup_filter /export:__C_specific_handler
            ${mingw_startup_seh_obj} /out:${mingw_startup_seh_exe}
    DEPENDS ${mingw_startup_seh_obj}
    COMMENT "Linking MinGW-style x64 SEH startup fixture")
  list(APPEND TEST_OBJECTS ${mingw_startup_seh_obj} ${mingw_startup_seh_exe})

  set(own_label_win64_src
      "${CMAKE_CURRENT_SOURCE_DIR}/x86_64/test_jumptable_own_label_win64.s")
  set(own_label_win64_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_jumptable_own_label_win64.obj")
  add_custom_command(
    OUTPUT ${own_label_win64_obj}
    COMMAND ${CLANG_EXEC} -target x86_64-pc-windows-msvc -c
            ${own_label_win64_src} -o ${own_label_win64_obj}
    DEPENDS ${own_label_win64_src}
    COMMENT "Compiling Win64 own-label table dispatch fixture")
  list(APPEND TEST_OBJECTS ${own_label_win64_obj})

  set(coff_cxx_fh3_src
      "${CMAKE_CURRENT_SOURCE_DIR}/x86_64/test_patch_coff_cxx_fh3.s")
  set(coff_cxx_fh3_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff_cxx_fh3.obj")
  set(coff_cxx_fh3_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff_cxx_fh3.exe")
  add_custom_command(
    OUTPUT ${coff_cxx_fh3_obj}
    COMMAND ${CLANG_EXEC} -target x86_64-pc-windows-msvc -c
            ${coff_cxx_fh3_src} -o ${coff_cxx_fh3_obj}
    DEPENDS ${coff_cxx_fh3_src}
    COMMENT "Compiling x64 FH3 reconstruction fixture")
  add_custom_command(
    OUTPUT ${coff_cxx_fh3_exe}
    COMMAND ${LLD_LINK_EXEC} /entry:cxx_fixture_entry /subsystem:console
            /nodefaultlib
            /export:cxx_main /export:cxx_may_throw
            /export:__CxxFrameHandler3 ${coff_cxx_fh3_obj}
            /out:${coff_cxx_fh3_exe}
    DEPENDS ${coff_cxx_fh3_obj}
    COMMENT "Linking x64 FH3 reconstruction fixture")
  list(APPEND TEST_OBJECTS ${coff_cxx_fh3_obj} ${coff_cxx_fh3_exe})

  set(coff_cxx_fh4_src
      "${CMAKE_CURRENT_SOURCE_DIR}/x86_64/test_patch_coff_cxx_fh4.s")
  set(coff_cxx_fh4_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff_cxx_fh4.obj")
  set(coff_cxx_fh4_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff_cxx_fh4.exe")
  add_custom_command(
    OUTPUT ${coff_cxx_fh4_obj}
    COMMAND ${CLANG_EXEC} -target x86_64-pc-windows-msvc -c
            ${coff_cxx_fh4_src} -o ${coff_cxx_fh4_obj}
    DEPENDS ${coff_cxx_fh4_src}
    COMMENT "Compiling x64 FH4 reconstruction fixture")
  add_custom_command(
    OUTPUT ${coff_cxx_fh4_exe}
    COMMAND ${LLD_LINK_EXEC} /entry:cxx_fh4_fixture_entry /subsystem:console
            /nodefaultlib
            /export:cxx_fh4_main /export:cxx_fh4_may_throw
            /export:__CxxFrameHandler4 ${coff_cxx_fh4_obj}
            /out:${coff_cxx_fh4_exe}
    DEPENDS ${coff_cxx_fh4_obj}
    COMMENT "Linking x64 FH4 reconstruction fixture")
  list(APPEND TEST_OBJECTS ${coff_cxx_fh4_obj} ${coff_cxx_fh4_exe})

  set(coff_cxx_fh4_typed_src
      "${CMAKE_CURRENT_SOURCE_DIR}/x86_64/test_patch_coff_cxx_fh4_typed.s")
  set(coff_cxx_fh4_typed_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff_cxx_fh4_typed.obj")
  set(coff_cxx_fh4_typed_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff_cxx_fh4_typed.exe")
  add_custom_command(
    OUTPUT ${coff_cxx_fh4_typed_obj}
    COMMAND ${CLANG_EXEC} -target x86_64-pc-windows-msvc -c
            ${coff_cxx_fh4_typed_src} -o ${coff_cxx_fh4_typed_obj}
    DEPENDS ${coff_cxx_fh4_typed_src}
    COMMENT "Compiling x64 typed FH4 reconstruction fixture")
  add_custom_command(
    OUTPUT ${coff_cxx_fh4_typed_exe}
    COMMAND ${LLD_LINK_EXEC} /entry:cxx_fh4_typed_fixture_entry
            /subsystem:console /nodefaultlib
            /export:cxx_fh4_typed_main /export:cxx_fh4_typed_may_throw
            /export:__CxxFrameHandler4 ${coff_cxx_fh4_typed_obj}
            /out:${coff_cxx_fh4_typed_exe}
    DEPENDS ${coff_cxx_fh4_typed_obj}
    COMMENT "Linking x64 typed FH4 reconstruction fixture")
  list(APPEND TEST_OBJECTS ${coff_cxx_fh4_typed_obj}
       ${coff_cxx_fh4_typed_exe})

  set(coff_cxx_fh4_gs_src
      "${CMAKE_CURRENT_SOURCE_DIR}/x86_64/test_patch_coff_cxx_fh4_gs.s")
  set(coff_cxx_fh4_gs_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff_cxx_fh4_gs.obj")
  set(coff_cxx_fh4_gs_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff_cxx_fh4_gs.exe")
  add_custom_command(
    OUTPUT ${coff_cxx_fh4_gs_obj}
    COMMAND ${CLANG_EXEC} -target x86_64-pc-windows-msvc -c
            ${coff_cxx_fh4_gs_src} -o ${coff_cxx_fh4_gs_obj}
    DEPENDS ${coff_cxx_fh4_gs_src}
    COMMENT "Compiling x64 GS-wrapped FH4 reconstruction fixture")
  add_custom_command(
    OUTPUT ${coff_cxx_fh4_gs_exe}
    COMMAND ${LLD_LINK_EXEC} /entry:cxx_fh4_gs_fixture_entry
            /subsystem:console /nodefaultlib
            /export:cxx_fh4_gs_main /export:cxx_fh4_gs_may_throw
            /export:__GSHandlerCheck_EH4
            /export:__security_cookie /export:__security_check_cookie
            ${coff_cxx_fh4_gs_obj} /out:${coff_cxx_fh4_gs_exe}
    DEPENDS ${coff_cxx_fh4_gs_obj}
    COMMENT "Linking x64 GS-wrapped FH4 reconstruction fixture")
  list(APPEND TEST_OBJECTS ${coff_cxx_fh4_gs_obj} ${coff_cxx_fh4_gs_exe})

  set(coff_arm_src "${CMAKE_CURRENT_SOURCE_DIR}/format/test_pe_arm.c")

  set(coff_a64_obj "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff_a64.obj")
  set(coff_a64_exe "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff_a64.exe")
  add_custom_command(
    OUTPUT ${coff_a64_obj}
    COMMAND ${CLANG_EXEC} -target aarch64-pc-windows-msvc -O0
            -ffreestanding -fno-stack-protector -funwind-tables -c
            ${coff_arm_src} -o ${coff_a64_obj}
    DEPENDS ${coff_arm_src}
    COMMENT "Compiling test_pe_arm.c -> .obj (AArch64 COFF)")
  add_custom_command(
    OUTPUT ${coff_a64_exe}
    COMMAND ${LLD_LINK_EXEC} /entry:mainCRTStartup /subsystem:console
            /nodefaultlib /export:pe_leaf /export:pe_stacky
            ${coff_a64_obj} /out:${coff_a64_exe}
    DEPENDS ${coff_a64_obj}
    COMMENT "Linking test_patch_coff_a64.obj -> .exe (AArch64 PE)")

  set(coff_a64_seh_src
      "${CMAKE_CURRENT_SOURCE_DIR}/format/test_patch_coff_a64_seh.s")
  set(coff_a64_seh_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff_a64_seh.obj")
  set(coff_a64_seh_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff_a64_seh.exe")
  add_custom_command(
    OUTPUT ${coff_a64_seh_obj}
    COMMAND ${CLANG_EXEC} -target aarch64-pc-windows-msvc -c
            ${coff_a64_seh_src} -o ${coff_a64_seh_obj}
    DEPENDS ${coff_a64_seh_src}
    COMMENT "Compiling AArch64 native SEH reconstruction fixture")
  add_custom_command(
    OUTPUT ${coff_a64_seh_exe}
    COMMAND ${LLD_LINK_EXEC} /machine:arm64 /entry:a64_seh_fixture_entry
            /subsystem:console /nodefaultlib /export:a64_seh_main
            /export:a64_seh_may_throw /export:__C_specific_handler
            ${coff_a64_seh_obj} /out:${coff_a64_seh_exe}
    DEPENDS ${coff_a64_seh_obj}
    COMMENT "Linking AArch64 native SEH reconstruction fixture")

  set(coff_a64_cxx_fh3_src
      "${CMAKE_CURRENT_SOURCE_DIR}/format/test_patch_coff_a64_cxx_fh3.s")
  set(coff_a64_cxx_fh3_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff_a64_cxx_fh3.obj")
  set(coff_a64_cxx_fh3_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff_a64_cxx_fh3.exe")
  add_custom_command(
    OUTPUT ${coff_a64_cxx_fh3_obj}
    COMMAND ${CLANG_EXEC} -target aarch64-pc-windows-msvc -c
            ${coff_a64_cxx_fh3_src} -o ${coff_a64_cxx_fh3_obj}
    DEPENDS ${coff_a64_cxx_fh3_src}
    COMMENT "Compiling AArch64 FH3 reconstruction fixture")
  add_custom_command(
    OUTPUT ${coff_a64_cxx_fh3_exe}
    COMMAND ${LLD_LINK_EXEC} /machine:arm64
            /entry:a64_cxx_fh3_fixture_entry /subsystem:console /nodefaultlib
            /export:a64_cxx_fh3_main /export:a64_cxx_fh3_may_throw
            /export:__CxxFrameHandler3 ${coff_a64_cxx_fh3_obj}
            /out:${coff_a64_cxx_fh3_exe}
    DEPENDS ${coff_a64_cxx_fh3_obj}
    COMMENT "Linking AArch64 FH3 reconstruction fixture")

  set(coff_arm_obj "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff_arm.obj")
  set(coff_arm_seh_src
      "${CMAKE_CURRENT_SOURCE_DIR}/format/test_patch_coff_arm_seh.s")
  set(coff_arm_seh_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff_arm_seh.obj")
  set(coff_arm_seh_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff_arm_seh.exe")
  set(coff_arm_tiny_src
      "${CMAKE_CURRENT_SOURCE_DIR}/format/test_pe_tiny_thumb.s")
  set(coff_arm_tiny_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff_arm_tiny.obj")
  set(coff_arm_exe "${CMAKE_CURRENT_BINARY_DIR}/test_patch_coff_arm.exe")
  add_custom_command(
    OUTPUT ${coff_arm_obj}
    COMMAND ${CLANG_EXEC} -target thumbv7-pc-windows-msvc -O0
            -ffreestanding -fno-stack-protector -funwind-tables -c
            ${coff_arm_src} -o ${coff_arm_obj}
    DEPENDS ${coff_arm_src}
    COMMENT "Compiling test_pe_arm.c -> .obj (ARM32 COFF)")
  add_custom_command(
    OUTPUT ${coff_arm_tiny_obj}
    COMMAND ${CLANG_EXEC} -target thumbv7-pc-windows-msvc -c
            ${coff_arm_tiny_src} -o ${coff_arm_tiny_obj}
    DEPENDS ${coff_arm_tiny_src}
    COMMENT "Compiling test_pe_tiny_thumb.s -> .obj (ARM32 COFF)")
  add_custom_command(
    OUTPUT ${coff_arm_seh_obj}
    COMMAND ${CLANG_EXEC} -target thumbv7-pc-windows-msvc -c
            ${coff_arm_seh_src} -o ${coff_arm_seh_obj}
    DEPENDS ${coff_arm_seh_src}
    COMMENT "Compiling ARM32 native SEH reconstruction fixture")
  add_custom_command(
    OUTPUT ${coff_arm_seh_exe}
    COMMAND ${LLD_LINK_EXEC} /machine:arm
            /entry:arm32_seh_fixture_entry /subsystem:console /nodefaultlib
            /export:arm32_seh_main /export:arm32_seh_may_throw
            /export:__C_specific_handler ${coff_arm_seh_obj}
            /out:${coff_arm_seh_exe}
    DEPENDS ${coff_arm_seh_obj}
    COMMENT "Linking ARM32 native SEH reconstruction fixture")
  add_custom_command(
    OUTPUT ${coff_arm_exe}
    COMMAND ${LLD_LINK_EXEC} /entry:mainCRTStartup /subsystem:console
            /nodefaultlib /export:pe_leaf /export:pe_stacky /export:pe_tiny
            /export:pe_after_tiny ${coff_arm_obj} ${coff_arm_tiny_obj}
            /out:${coff_arm_exe}
    DEPENDS ${coff_arm_obj} ${coff_arm_tiny_obj}
    COMMENT "Linking ARM32 COFF objects -> test_patch_coff_arm.exe")

  list(APPEND TEST_OBJECTS
    ${coff_a64_obj} ${coff_a64_exe}
    ${coff_arm_obj}
    ${coff_arm_tiny_obj} ${coff_arm_exe})
  list(APPEND COFF_NATIVE_EH_TEST_OBJECTS
    ${coff_a64_seh_obj} ${coff_a64_seh_exe}
    ${coff_a64_cxx_fh3_obj} ${coff_a64_cxx_fh3_exe}
    ${coff_arm_seh_obj} ${coff_arm_seh_exe})
endif()

# --- Link into ELF executables for patch testing ---
find_program(LLD_EXEC ld.lld)
set(ELF_EXECUTABLES "")
if(LLD_EXEC)
  set(call_arg_phi_a64_elf_src
      "${CMAKE_CURRENT_SOURCE_DIR}/aarch64/test_call_arg_phi_a64_elf.s")
  set(call_arg_phi_a64_elf_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_call_arg_phi_a64_elf.o")
  set(call_arg_phi_a64_elf_so
      "${CMAKE_CURRENT_BINARY_DIR}/test_call_arg_phi_a64_elf.so")
  add_custom_command(
    OUTPUT ${call_arg_phi_a64_elf_obj}
    COMMAND ${CLANG_EXEC} -target aarch64-linux-gnu -fPIC -c
            ${call_arg_phi_a64_elf_src} -o ${call_arg_phi_a64_elf_obj}
    DEPENDS ${call_arg_phi_a64_elf_src}
    COMMENT "Compiling AArch64 ELF call-argument PHI fixture")
  add_custom_command(
    OUTPUT ${call_arg_phi_a64_elf_so}
    COMMAND ${LLD_EXEC} -shared -m aarch64linux
            -o ${call_arg_phi_a64_elf_so} ${call_arg_phi_a64_elf_obj}
    DEPENDS ${call_arg_phi_a64_elf_obj}
    COMMENT "Linking AArch64 ELF call-argument PHI fixture")
  list(APPEND ELF_EXECUTABLES ${call_arg_phi_a64_elf_obj}
                              ${call_arg_phi_a64_elf_so})

  # Landing pads that a jump and the unwinder both enter, the shape rustc
  # gives panic_with_hook.  Linking resolves the LSDA pointer in .eh_frame.
  set(landing_pad_chain_a64_src
      "${CMAKE_CURRENT_SOURCE_DIR}/aarch64/test_landing_pad_chain_a64.s")
  set(landing_pad_chain_a64_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_landing_pad_chain_a64.o")
  set(landing_pad_chain_a64_so
      "${CMAKE_CURRENT_BINARY_DIR}/test_landing_pad_chain_a64.so")
  add_custom_command(
    OUTPUT ${landing_pad_chain_a64_obj}
    COMMAND ${CLANG_EXEC} -target aarch64-linux-gnu -fPIC -c
            ${landing_pad_chain_a64_src} -o ${landing_pad_chain_a64_obj}
    DEPENDS ${landing_pad_chain_a64_src}
    COMMENT "Compiling AArch64 landing-pad chain fixture")
  add_custom_command(
    OUTPUT ${landing_pad_chain_a64_so}
    COMMAND ${LLD_EXEC} -shared -m aarch64linux --eh-frame-hdr
            -o ${landing_pad_chain_a64_so} ${landing_pad_chain_a64_obj}
    DEPENDS ${landing_pad_chain_a64_obj}
    COMMENT "Linking AArch64 landing-pad chain fixture")
  list(APPEND ELF_EXECUTABLES ${landing_pad_chain_a64_obj}
                              ${landing_pad_chain_a64_so})

  # An i386 shared library as GCC builds one: its PLT entry jumps through the
  # GOT by the address in EBX.
  set(pic_library_i386_src
      "${CMAKE_CURRENT_SOURCE_DIR}/x86_32/test_pic_library_i386.s")
  set(pic_library_i386_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_pic_library_i386.o")
  set(pic_library_i386_so
      "${CMAKE_CURRENT_BINARY_DIR}/test_pic_library_i386.so")
  add_custom_command(
    OUTPUT ${pic_library_i386_obj}
    COMMAND ${CLANG_EXEC} -target i386-linux-gnu -c ${pic_library_i386_src}
            -o ${pic_library_i386_obj}
    DEPENDS ${pic_library_i386_src}
    COMMENT "Compiling i386 PIC library fixture")
  add_custom_command(
    OUTPUT ${pic_library_i386_so}
    COMMAND ${LLD_EXEC} -shared -m elf_i386 --eh-frame-hdr
            -o ${pic_library_i386_so} ${pic_library_i386_obj}
    DEPENDS ${pic_library_i386_obj}
    COMMENT "Linking i386 PIC library fixture")
  list(APPEND ELF_EXECUTABLES ${pic_library_i386_obj} ${pic_library_i386_so})

  # GCC's hot/cold partitioning: an x86-64 cleanup moved to `.cold`, linked
  # with its symbols and stripped.
  set(gcc_cold_x64_src
      "${CMAKE_CURRENT_SOURCE_DIR}/x86_64/test_gcc_cold_fragment_x64.s")
  set(gcc_cold_x64_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_gcc_cold_fragment_x64.o")
  set(gcc_cold_x64_so
      "${CMAKE_CURRENT_BINARY_DIR}/test_gcc_cold_fragment_x64.so")
  set(gcc_cold_x64_stripped
      "${CMAKE_CURRENT_BINARY_DIR}/test_gcc_cold_fragment_x64_stripped.so")
  add_custom_command(
    OUTPUT ${gcc_cold_x64_obj}
    COMMAND ${CLANG_EXEC} -target x86_64-linux-gnu -c ${gcc_cold_x64_src}
            -o ${gcc_cold_x64_obj}
    DEPENDS ${gcc_cold_x64_src}
    COMMENT "Compiling x86-64 GCC cold fragment fixture")
  add_custom_command(
    OUTPUT ${gcc_cold_x64_so} ${gcc_cold_x64_stripped}
    COMMAND ${LLD_EXEC} -shared --eh-frame-hdr -o ${gcc_cold_x64_so}
            ${gcc_cold_x64_obj}
    COMMAND ${LLD_EXEC} -shared --eh-frame-hdr -s -o ${gcc_cold_x64_stripped}
            ${gcc_cold_x64_obj}
    DEPENDS ${gcc_cold_x64_obj}
    COMMENT "Linking x86-64 GCC cold fragment fixtures")
  list(APPEND ELF_EXECUTABLES ${gcc_cold_x64_obj} ${gcc_cold_x64_so}
                              ${gcc_cold_x64_stripped})

  # A frameless function's isolated trap part, whose FDE begins with the
  # entry rule, entry-like parts that stay functions, a part only a switch's
  # table enters, and one that begins with a landing pad; linked with their
  # symbols and stripped.
  foreach(entry_like_fixture test_gcc_frameless_cold_x64
                             test_entry_like_parts_x64
                             test_gcc_cold_case_x64 test_gcc_cold_pad_x64)
    set(entry_like_src
        "${CMAKE_CURRENT_SOURCE_DIR}/x86_64/${entry_like_fixture}.s")
    set(entry_like_obj "${CMAKE_CURRENT_BINARY_DIR}/${entry_like_fixture}.o")
    set(entry_like_so "${CMAKE_CURRENT_BINARY_DIR}/${entry_like_fixture}.so")
    set(entry_like_stripped
        "${CMAKE_CURRENT_BINARY_DIR}/${entry_like_fixture}_stripped.so")
    add_custom_command(
      OUTPUT ${entry_like_obj}
      COMMAND ${CLANG_EXEC} -target x86_64-linux-gnu -c ${entry_like_src}
              -o ${entry_like_obj}
      DEPENDS ${entry_like_src}
      COMMENT "Compiling x86-64 ${entry_like_fixture} fixture")
    add_custom_command(
      OUTPUT ${entry_like_so} ${entry_like_stripped}
      COMMAND ${LLD_EXEC} -shared --eh-frame-hdr -o ${entry_like_so}
              ${entry_like_obj}
      COMMAND ${LLD_EXEC} -shared --eh-frame-hdr -s -o ${entry_like_stripped}
              ${entry_like_obj}
      DEPENDS ${entry_like_obj}
      COMMENT "Linking x86-64 ${entry_like_fixture} fixtures")
    list(APPEND ELF_EXECUTABLES ${entry_like_obj} ${entry_like_so}
                                ${entry_like_stripped})
  endforeach()

  # The same part entered through a table of absolute addresses, which only
  # a program at a fixed address reads in its jump. A library beside it gives
  # its calls import stubs.
  set(cold_case_abs_src
      "${CMAKE_CURRENT_SOURCE_DIR}/x86_64/test_gcc_cold_case_abs_x64.s")
  set(cold_case_abs_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_gcc_cold_case_abs_x64.o")
  set(cold_case_abs_elf
      "${CMAKE_CURRENT_BINARY_DIR}/test_gcc_cold_case_abs_x64.elf")
  set(cold_case_library "${CMAKE_CURRENT_BINARY_DIR}/test_gcc_cold_case_x64.so")
  add_custom_command(
    OUTPUT ${cold_case_abs_obj}
    COMMAND ${CLANG_EXEC} -target x86_64-linux-gnu -c ${cold_case_abs_src}
            -o ${cold_case_abs_obj}
    DEPENDS ${cold_case_abs_src}
    COMMENT "Compiling x86-64 absolute cold case fixture")
  add_custom_command(
    OUTPUT ${cold_case_abs_elf}
    COMMAND ${LLD_EXEC} --eh-frame-hdr --unresolved-symbols=ignore-all
            -e cold_case_pick -o ${cold_case_abs_elf} ${cold_case_abs_obj}
            ${cold_case_library}
    DEPENDS ${cold_case_abs_obj} ${cold_case_library}
    COMMENT "Linking x86-64 absolute cold case fixture")
  list(APPEND ELF_EXECUTABLES ${cold_case_abs_obj} ${cold_case_abs_elf})

  # x86-64 indirect jumps with restored, live and unknown stack frames,
  # linked and stripped so no relocation names the table one of them reads.
  set(tail_frame_x64_src
      "${CMAKE_CURRENT_SOURCE_DIR}/x86_64/test_indirect_tail_frame_x64.s")
  set(tail_frame_x64_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_indirect_tail_frame_x64.o")
  set(tail_frame_x64_so
      "${CMAKE_CURRENT_BINARY_DIR}/test_indirect_tail_frame_x64.so")
  add_custom_command(
    OUTPUT ${tail_frame_x64_obj}
    COMMAND ${CLANG_EXEC} -target x86_64-linux-gnu -c ${tail_frame_x64_src}
            -o ${tail_frame_x64_obj}
    DEPENDS ${tail_frame_x64_src}
    COMMENT "Compiling x86-64 indirect tail frame fixture")
  add_custom_command(
    OUTPUT ${tail_frame_x64_so}
    COMMAND ${LLD_EXEC} -shared --eh-frame-hdr -s -o ${tail_frame_x64_so}
            ${tail_frame_x64_obj}
    DEPENDS ${tail_frame_x64_obj}
    COMMENT "Linking x86-64 indirect tail frame fixture")
  list(APPEND ELF_EXECUTABLES ${tail_frame_x64_obj} ${tail_frame_x64_so})

  # A state machine whose first state is a constant, linked so its table holds
  # plain offsets: exact scalar recovery first takes the dispatch as a direct
  # branch, then withdraws that guess once the cases loop back.
  set(scalar_retracted_x64_src
      "${CMAKE_CURRENT_SOURCE_DIR}/x86_64/test_jumptable_scalar_retracted.s")
  set(scalar_retracted_x64_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_jumptable_scalar_retracted.o")
  set(scalar_retracted_x64_so
      "${CMAKE_CURRENT_BINARY_DIR}/test_jumptable_scalar_retracted.so")
  add_custom_command(
    OUTPUT ${scalar_retracted_x64_obj}
    COMMAND ${CLANG_EXEC} -target x86_64-linux-gnu -c
            ${scalar_retracted_x64_src} -o ${scalar_retracted_x64_obj}
    DEPENDS ${scalar_retracted_x64_src}
    COMMENT "Compiling x86-64 withdrawn scalar dispatch fixture")
  add_custom_command(
    OUTPUT ${scalar_retracted_x64_so}
    COMMAND ${LLD_EXEC} -shared -o ${scalar_retracted_x64_so}
            ${scalar_retracted_x64_obj}
    DEPENDS ${scalar_retracted_x64_obj}
    COMMENT "Linking x86-64 withdrawn scalar dispatch fixture")
  list(APPEND ELF_EXECUTABLES ${scalar_retracted_x64_obj}
                              ${scalar_retracted_x64_so})

  # A constant index into an absolute table, linked as a static executable
  # that runs at its link address, so the table holds plain addresses.
  set(fixed_const_index_x64_src
      "${CMAKE_CURRENT_SOURCE_DIR}/x86_64/test_jumptable_fixed_constant_index.s")
  set(fixed_const_index_x64_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_jumptable_fixed_constant_index.o")
  set(fixed_const_index_x64_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_jumptable_fixed_constant_index.exe")
  add_custom_command(
    OUTPUT ${fixed_const_index_x64_obj}
    COMMAND ${CLANG_EXEC} -target x86_64-linux-gnu -c
            ${fixed_const_index_x64_src} -o ${fixed_const_index_x64_obj}
    DEPENDS ${fixed_const_index_x64_src}
    COMMENT "Compiling x86-64 fixed-image constant-index fixture")
  add_custom_command(
    OUTPUT ${fixed_const_index_x64_exe}
    COMMAND ${LLD_EXEC} -static -e _start -o ${fixed_const_index_x64_exe}
            ${fixed_const_index_x64_obj}
    DEPENDS ${fixed_const_index_x64_obj}
    COMMENT "Linking x86-64 fixed-image constant-index fixture")
  list(APPEND ELF_EXECUTABLES ${fixed_const_index_x64_obj}
                              ${fixed_const_index_x64_exe})

  # A static executable whose build ID authenticates the -g DWARF of two
  # callees, called with the address of their caller's buffer merged from
  # two paths into the argument register.
  set(frame_argument_src
      "${CMAKE_CURRENT_SOURCE_DIR}/x86_64/test_debug_frame_argument.c")
  set(frame_argument_callers_src
      "${CMAKE_CURRENT_SOURCE_DIR}/x86_64/test_debug_frame_argument_callers.s")
  set(frame_argument_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_debug_frame_argument_exe.o")
  set(frame_argument_callers_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_debug_frame_argument_callers.o")
  set(frame_argument_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_debug_frame_argument.exe")
  add_custom_command(
    OUTPUT ${frame_argument_obj}
    COMMAND ${CLANG_EXEC} -target x86_64-linux-gnu -O1 -fno-pic -g -c
            ${frame_argument_src} -o ${frame_argument_obj}
    DEPENDS ${frame_argument_src}
    COMMENT "Compiling x86-64 debug frame argument callees")
  add_custom_command(
    OUTPUT ${frame_argument_callers_obj}
    COMMAND ${CLANG_EXEC} -target x86_64-linux-gnu -c
            ${frame_argument_callers_src} -o ${frame_argument_callers_obj}
    DEPENDS ${frame_argument_callers_src}
    COMMENT "Assembling x86-64 debug frame argument callers")
  add_custom_command(
    OUTPUT ${frame_argument_exe}
    COMMAND ${LLD_EXEC} --build-id -static -e _start -o ${frame_argument_exe}
            ${frame_argument_callers_obj} ${frame_argument_obj}
    DEPENDS ${frame_argument_obj} ${frame_argument_callers_obj}
    COMMENT "Linking x86-64 debug frame argument fixture")
  list(APPEND ELF_EXECUTABLES ${frame_argument_obj}
       ${frame_argument_callers_obj} ${frame_argument_exe})

  # An AArch64 executable whose FDEs give each function exception metadata:
  # a machine-outlined sequence reads its caller's frame through x29.
  set(outlined_frame_a64_src
      "${CMAKE_CURRENT_SOURCE_DIR}/aarch64/test_outlined_caller_frame_a64.s")
  set(outlined_frame_a64_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_outlined_caller_frame_a64_exe.o")
  set(outlined_frame_a64_exe
      "${CMAKE_CURRENT_BINARY_DIR}/test_outlined_caller_frame_a64.exe")
  add_custom_command(
    OUTPUT ${outlined_frame_a64_obj}
    COMMAND ${CLANG_EXEC} -target aarch64-linux-gnu -c
            ${outlined_frame_a64_src} -o ${outlined_frame_a64_obj}
    DEPENDS ${outlined_frame_a64_src}
    COMMENT "Assembling AArch64 outlined caller-frame fixture")
  add_custom_command(
    OUTPUT ${outlined_frame_a64_exe}
    COMMAND ${LLD_EXEC} -static -e ocf_caller -o ${outlined_frame_a64_exe}
            ${outlined_frame_a64_obj}
    DEPENDS ${outlined_frame_a64_obj}
    COMMENT "Linking AArch64 outlined caller-frame fixture")
  list(APPEND ELF_EXECUTABLES ${outlined_frame_a64_obj}
       ${outlined_frame_a64_exe})

  # Two static executables whose build ID authenticates their DWARF: one
  # built with line tables only, which records no signature, and one built
  # with -g, which records every one, `void dfs_none(void)` included.
  foreach(debug_level line_tables full_signatures)
    set(debug_src
        "${CMAKE_CURRENT_SOURCE_DIR}/x86_64/test_debug_${debug_level}.c")
    set(debug_obj "${CMAKE_CURRENT_BINARY_DIR}/test_debug_${debug_level}_exe.o")
    set(debug_exe "${CMAKE_CURRENT_BINARY_DIR}/test_debug_${debug_level}.exe")
    if(debug_level STREQUAL "line_tables")
      set(debug_flag -gline-tables-only)
      set(debug_entry dlt_caller)
    else()
      set(debug_flag -g)
      set(debug_entry dfs_caller)
    endif()
    add_custom_command(
      OUTPUT ${debug_obj}
      COMMAND ${CLANG_EXEC} -target x86_64-linux-gnu -O1 -fno-pic
              ${debug_flag} -c ${debug_src} -o ${debug_obj}
      DEPENDS ${debug_src}
      COMMENT "Compiling x86-64 ${debug_level} debug fixture")
    add_custom_command(
      OUTPUT ${debug_exe}
      COMMAND ${LLD_EXEC} --build-id -static -e ${debug_entry}
              -o ${debug_exe} ${debug_obj}
      DEPENDS ${debug_obj}
      COMMENT "Linking x86-64 ${debug_level} debug fixture")
    list(APPEND ELF_EXECUTABLES ${debug_obj} ${debug_exe})
  endforeach()

  # Functions that never return, and callers whose compiler knew it, linked
  # and stripped.
  set(noreturn_calls_x64_src
      "${CMAKE_CURRENT_SOURCE_DIR}/x86_64/test_noreturn_calls_x64.s")
  set(noreturn_calls_x64_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_noreturn_calls_x64.o")
  set(noreturn_calls_x64_stripped
      "${CMAKE_CURRENT_BINARY_DIR}/test_noreturn_calls_x64_stripped.so")
  add_custom_command(
    OUTPUT ${noreturn_calls_x64_obj}
    COMMAND ${CLANG_EXEC} -target x86_64-linux-gnu -c ${noreturn_calls_x64_src}
            -o ${noreturn_calls_x64_obj}
    DEPENDS ${noreturn_calls_x64_src}
    COMMENT "Compiling x86-64 no-return call fixture")
  add_custom_command(
    OUTPUT ${noreturn_calls_x64_stripped}
    COMMAND ${LLD_EXEC} -shared --eh-frame-hdr -s -o
            ${noreturn_calls_x64_stripped} ${noreturn_calls_x64_obj}
    DEPENDS ${noreturn_calls_x64_obj}
    COMMENT "Linking x86-64 no-return call fixture")
  list(APPEND ELF_EXECUTABLES ${noreturn_calls_x64_obj}
                              ${noreturn_calls_x64_stripped})

  # A byte write of RDX after an int call through a PLT entry.
  set(plt_byte_write_x64_src
      "${CMAKE_CURRENT_SOURCE_DIR}/x86_64/test_plt_byte_write_x64.s")
  set(plt_byte_write_x64_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_plt_byte_write_x64.o")
  set(plt_byte_write_x64_so
      "${CMAKE_CURRENT_BINARY_DIR}/test_plt_byte_write_x64.so")
  add_custom_command(
    OUTPUT ${plt_byte_write_x64_obj}
    COMMAND ${CLANG_EXEC} -target x86_64-linux-gnu -c ${plt_byte_write_x64_src}
            -o ${plt_byte_write_x64_obj}
    DEPENDS ${plt_byte_write_x64_src}
    COMMENT "Compiling x86-64 PLT byte-write fixture")
  add_custom_command(
    OUTPUT ${plt_byte_write_x64_so}
    COMMAND ${LLD_EXEC} -shared --eh-frame-hdr -o ${plt_byte_write_x64_so}
            ${plt_byte_write_x64_obj}
    DEPENDS ${plt_byte_write_x64_obj}
    COMMENT "Linking x86-64 PLT byte-write fixture")
  list(APPEND ELF_EXECUTABLES ${plt_byte_write_x64_obj}
                              ${plt_byte_write_x64_so})

  # Calls through PLT entries whose callees return a register pair.
  set(plt_pair_returns_x64_src
      "${CMAKE_CURRENT_SOURCE_DIR}/x86_64/test_plt_pair_returns_x64.s")
  set(plt_pair_returns_x64_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_plt_pair_returns_x64.o")
  set(plt_pair_returns_x64_so
      "${CMAKE_CURRENT_BINARY_DIR}/test_plt_pair_returns_x64.so")
  add_custom_command(
    OUTPUT ${plt_pair_returns_x64_obj}
    COMMAND ${CLANG_EXEC} -target x86_64-linux-gnu -c ${plt_pair_returns_x64_src}
            -o ${plt_pair_returns_x64_obj}
    DEPENDS ${plt_pair_returns_x64_src}
    COMMENT "Compiling x86-64 PLT pair-return fixture")
  add_custom_command(
    OUTPUT ${plt_pair_returns_x64_so}
    COMMAND ${LLD_EXEC} -shared --eh-frame-hdr -o ${plt_pair_returns_x64_so}
            ${plt_pair_returns_x64_obj}
    DEPENDS ${plt_pair_returns_x64_obj}
    COMMENT "Linking x86-64 PLT pair-return fixture")
  list(APPEND ELF_EXECUTABLES ${plt_pair_returns_x64_obj}
                              ${plt_pair_returns_x64_so})

  # Switch tables of an i386 shared library, relative to its GOT address.
  set(pic_switch_i386_src
      "${CMAKE_CURRENT_SOURCE_DIR}/x86_32/test_pic_switch_i386.s")
  set(pic_switch_i386_obj "${CMAKE_CURRENT_BINARY_DIR}/test_pic_switch_i386.o")
  set(pic_switch_i386_so "${CMAKE_CURRENT_BINARY_DIR}/test_pic_switch_i386.so")
  add_custom_command(
    OUTPUT ${pic_switch_i386_obj}
    COMMAND ${CLANG_EXEC} -target i386-linux-gnu -c ${pic_switch_i386_src}
            -o ${pic_switch_i386_obj}
    DEPENDS ${pic_switch_i386_src}
    COMMENT "Compiling i386 PIC switch fixture")
  add_custom_command(
    OUTPUT ${pic_switch_i386_so}
    COMMAND ${LLD_EXEC} -shared -m elf_i386 -o ${pic_switch_i386_so}
            ${pic_switch_i386_obj}
    DEPENDS ${pic_switch_i386_obj}
    COMMENT "Linking i386 PIC switch fixture")
  list(APPEND ELF_EXECUTABLES ${pic_switch_i386_obj} ${pic_switch_i386_so})

  set(native_pointer_elf_src
      "${CMAKE_CURRENT_SOURCE_DIR}/format/test_elf_pointer_reloc_x64.s")
  set(native_pointer_elf_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_elf_pointer_reloc_x64.o")
  set(native_pointer_elf
      "${CMAKE_CURRENT_BINARY_DIR}/test_elf_pointer_reloc_x64")
  set(native_pointer_elf_relr
      "${CMAKE_CURRENT_BINARY_DIR}/test_elf_pointer_relr_x64")
  set(native_pointer_elf_android_relr
      "${CMAKE_CURRENT_BINARY_DIR}/test_elf_pointer_android_relr_x64")
  set(native_pointer_elf_android_packed
      "${CMAKE_CURRENT_BINARY_DIR}/test_elf_pointer_android_packed_x64")
  add_custom_command(
    OUTPUT ${native_pointer_elf_obj}
    COMMAND ${CLANG_EXEC} -target x86_64-linux-gnu -c
            ${native_pointer_elf_src} -o ${native_pointer_elf_obj}
    DEPENDS ${native_pointer_elf_src}
    COMMENT "Compiling x64 ELF pointer-relocation fixture")
  add_custom_command(
    OUTPUT ${native_pointer_elf}
    COMMAND ${LLD_EXEC} -pie -z relro --entry=_start
            ${native_pointer_elf_obj} -o ${native_pointer_elf}
    DEPENDS ${native_pointer_elf_obj}
    COMMENT "Linking x64 ELF pointer-relocation fixture")
  add_custom_command(
    OUTPUT ${native_pointer_elf_relr}
    COMMAND ${LLD_EXEC} -pie -z relro --pack-dyn-relocs=relr
            --entry=_start ${native_pointer_elf_obj}
            -o ${native_pointer_elf_relr}
    DEPENDS ${native_pointer_elf_obj}
    COMMENT "Linking x64 ELF packed-pointer-relocation fixture")
  add_custom_command(
    OUTPUT ${native_pointer_elf_android_relr}
    COMMAND ${LLD_EXEC} -pie -z relro --pack-dyn-relocs=relr
            --use-android-relr-tags --entry=_start ${native_pointer_elf_obj}
            -o ${native_pointer_elf_android_relr}
    DEPENDS ${native_pointer_elf_obj}
    COMMENT "Linking x64 ELF Android-RELR pointer fixture")
  add_custom_command(
    OUTPUT ${native_pointer_elf_android_packed}
    COMMAND ${LLD_EXEC} -pie -z relro --pack-dyn-relocs=android
            --entry=_start ${native_pointer_elf_obj}
            -o ${native_pointer_elf_android_packed}
    DEPENDS ${native_pointer_elf_obj}
    COMMENT "Linking x64 ELF Android-packed pointer fixture")
  list(APPEND ELF_EXECUTABLES ${native_pointer_elf_obj} ${native_pointer_elf}
                              ${native_pointer_elf_relr}
                              ${native_pointer_elf_android_relr}
                              ${native_pointer_elf_android_packed})

  set(rematerialized_table_a64_elf_src
      "${CMAKE_CURRENT_SOURCE_DIR}/format/test_rematerialized_table_base_a64_elf.s")
  set(rematerialized_table_a64_elf_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_rematerialized_table_base_a64_elf.o")
  set(rematerialized_table_a64_elf
      "${CMAKE_CURRENT_BINARY_DIR}/test_rematerialized_table_base_a64_elf")
  set(rematerialized_table_x64_elf_src
      "${CMAKE_CURRENT_SOURCE_DIR}/format/test_rematerialized_table_base_x64_elf.s")
  set(rematerialized_table_x64_elf_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_rematerialized_table_base_x64_elf.o")
  set(rematerialized_table_x64_elf
      "${CMAKE_CURRENT_BINARY_DIR}/test_rematerialized_table_base_x64_elf")
  add_custom_command(
    OUTPUT ${rematerialized_table_a64_elf_obj}
    COMMAND ${CLANG_EXEC} -target aarch64-linux-gnu -fPIC -c
            ${rematerialized_table_a64_elf_src}
            -o ${rematerialized_table_a64_elf_obj}
    DEPENDS ${rematerialized_table_a64_elf_src}
    COMMENT "Compiling AArch64 ELF rematerialized table-base fixture")
  add_custom_command(
    OUTPUT ${rematerialized_table_a64_elf}
    COMMAND ${LLD_EXEC} -pie -z relro -m aarch64linux --entry=_start
            ${rematerialized_table_a64_elf_obj}
            -o ${rematerialized_table_a64_elf}
    DEPENDS ${rematerialized_table_a64_elf_obj}
    COMMENT "Linking AArch64 ELF rematerialized table-base fixture")
  add_custom_command(
    OUTPUT ${rematerialized_table_x64_elf_obj}
    COMMAND ${CLANG_EXEC} -target x86_64-linux-gnu -fPIC -c
            ${rematerialized_table_x64_elf_src}
            -o ${rematerialized_table_x64_elf_obj}
    DEPENDS ${rematerialized_table_x64_elf_src}
    COMMENT "Compiling x64 ELF rematerialized table-base fixture")
  add_custom_command(
    OUTPUT ${rematerialized_table_x64_elf}
    COMMAND ${LLD_EXEC} -pie -z relro --entry=_start
            ${rematerialized_table_x64_elf_obj}
            -o ${rematerialized_table_x64_elf}
    DEPENDS ${rematerialized_table_x64_elf_obj}
    COMMENT "Linking x64 ELF rematerialized table-base fixture")
  list(APPEND ELF_EXECUTABLES
       ${rematerialized_table_a64_elf_obj}
       ${rematerialized_table_a64_elf}
       ${rematerialized_table_x64_elf_obj}
       ${rematerialized_table_x64_elf})

  set(reentrant_feasible_phi_a64_elf_src
      "${CMAKE_CURRENT_SOURCE_DIR}/format/test_reentrant_feasible_phi_a64_elf.s")
  set(reentrant_feasible_phi_a64_elf_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_reentrant_feasible_phi_a64_elf.o")
  set(reentrant_feasible_phi_a64_elf
      "${CMAKE_CURRENT_BINARY_DIR}/test_reentrant_feasible_phi_a64_elf")
  add_custom_command(
    OUTPUT ${reentrant_feasible_phi_a64_elf_obj}
    COMMAND ${CLANG_EXEC} -target aarch64-linux-gnu -fPIC -c
            ${reentrant_feasible_phi_a64_elf_src}
            -o ${reentrant_feasible_phi_a64_elf_obj}
    DEPENDS ${reentrant_feasible_phi_a64_elf_src}
    COMMENT "Compiling AArch64 ELF reentrant feasible-edge PHI fixture")
  add_custom_command(
    OUTPUT ${reentrant_feasible_phi_a64_elf}
    COMMAND ${LLD_EXEC} -pie -m aarch64linux --entry=_start
            ${reentrant_feasible_phi_a64_elf_obj}
            -o ${reentrant_feasible_phi_a64_elf}
    DEPENDS ${reentrant_feasible_phi_a64_elf_obj}
    COMMENT "Linking AArch64 ELF reentrant feasible-edge PHI fixture")
  list(APPEND ELF_EXECUTABLES
       ${reentrant_feasible_phi_a64_elf_obj}
       ${reentrant_feasible_phi_a64_elf})

  set(writable_pointer_induction_a64_elf_src
      "${CMAKE_CURRENT_SOURCE_DIR}/format/test_writable_pointer_table_induction_a64_elf.s")
  set(writable_pointer_induction_a64_elf_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_writable_pointer_table_induction_a64_elf.o")
  set(writable_pointer_induction_a64_elf
      "${CMAKE_CURRENT_BINARY_DIR}/test_writable_pointer_table_induction_a64_elf")
  set(writable_pointer_induction_x64_elf_src
      "${CMAKE_CURRENT_SOURCE_DIR}/format/test_writable_pointer_table_induction_x64_elf.s")
  set(writable_pointer_induction_x64_elf_obj
      "${CMAKE_CURRENT_BINARY_DIR}/test_writable_pointer_table_induction_x64_elf.o")
  set(writable_pointer_induction_x64_elf
      "${CMAKE_CURRENT_BINARY_DIR}/test_writable_pointer_table_induction_x64_elf")
  add_custom_command(
    OUTPUT ${writable_pointer_induction_a64_elf_obj}
    COMMAND ${CLANG_EXEC} -target aarch64-linux-gnu -fPIC -c
            ${writable_pointer_induction_a64_elf_src}
            -o ${writable_pointer_induction_a64_elf_obj}
    DEPENDS ${writable_pointer_induction_a64_elf_src}
    COMMENT "Compiling AArch64 ELF writable pointer-table induction fixture")
  add_custom_command(
    OUTPUT ${writable_pointer_induction_a64_elf}
    COMMAND ${LLD_EXEC} -pie -m aarch64linux --entry=_start
            ${writable_pointer_induction_a64_elf_obj}
            -o ${writable_pointer_induction_a64_elf}
    DEPENDS ${writable_pointer_induction_a64_elf_obj}
    COMMENT "Linking AArch64 ELF writable pointer-table induction fixture")
  add_custom_command(
    OUTPUT ${writable_pointer_induction_x64_elf_obj}
    COMMAND ${CLANG_EXEC} -target x86_64-linux-gnu -fPIC -c
            ${writable_pointer_induction_x64_elf_src}
            -o ${writable_pointer_induction_x64_elf_obj}
    DEPENDS ${writable_pointer_induction_x64_elf_src}
    COMMENT "Compiling x64 ELF writable pointer-table induction fixture")
  add_custom_command(
    OUTPUT ${writable_pointer_induction_x64_elf}
    COMMAND ${LLD_EXEC} -pie --entry=_start
            ${writable_pointer_induction_x64_elf_obj}
            -o ${writable_pointer_induction_x64_elf}
    DEPENDS ${writable_pointer_induction_x64_elf_obj}
    COMMENT "Linking x64 ELF writable pointer-table induction fixture")
  list(APPEND ELF_EXECUTABLES
       ${writable_pointer_induction_a64_elf_obj}
       ${writable_pointer_induction_a64_elf}
       ${writable_pointer_induction_x64_elf_obj}
       ${writable_pointer_induction_x64_elf})

  # Patch-success fixtures publish the native unwind index and leave a
  # deterministic file-backed gap after each growable unwind section.  The
  # low-level tests separately require byte-identical failure when a real image
  # has no such capacity.
  set(unwind_slack_src
      "${CMAKE_CURRENT_SOURCE_DIR}/eh/unwind_patch_slack.c")
  set(dwarf_unwind_slack_x64
      "${CMAKE_CURRENT_BINARY_DIR}/unwind_patch_slack_x64.o")
  set(dwarf_unwind_slack_a64
      "${CMAKE_CURRENT_BINARY_DIR}/unwind_patch_slack_a64.o")
  set(arm_unwind_slack
      "${CMAKE_CURRENT_BINARY_DIR}/unwind_patch_slack_arm.o")
  add_custom_command(
    OUTPUT ${dwarf_unwind_slack_x64}
    COMMAND ${CLANG_EXEC} -target x86_64-linux-gnu -nostdlib -static
            -DNEVERD_DWARF_EH_SLACK=1 -c ${unwind_slack_src}
            -o ${dwarf_unwind_slack_x64}
    DEPENDS ${unwind_slack_src}
    COMMENT "Compiling x86_64 unwind patch capacity fixture")
  add_custom_command(
    OUTPUT ${dwarf_unwind_slack_a64}
    COMMAND ${CLANG_EXEC} -target aarch64-linux-gnu -nostdlib -static
            -DNEVERD_DWARF_EH_SLACK=1 -c ${unwind_slack_src}
            -o ${dwarf_unwind_slack_a64}
    DEPENDS ${unwind_slack_src}
    COMMENT "Compiling AArch64 unwind patch capacity fixture")
  add_custom_command(
    OUTPUT ${arm_unwind_slack}
    COMMAND ${CLANG_EXEC} -target arm-linux-gnueabi -march=armv7-a
            -nostdlib -static -marm -DNEVERD_ARM_EHABI_SLACK=1
            -c ${unwind_slack_src} -o ${arm_unwind_slack}
    DEPENDS ${unwind_slack_src}
    COMMENT "Compiling ARM EHABI patch capacity fixture")

  # x86_64 ELF executables
  foreach(base_name test_switch test_jumptable_enhanced test_patch_switch test_patch_xcall test_roundtrip)
    set(obj_file "${CMAKE_CURRENT_BINARY_DIR}/${base_name}.o")
    set(elf_file "${CMAKE_CURRENT_BINARY_DIR}/${base_name}_elf")
    add_custom_command(
      OUTPUT ${elf_file}
      COMMAND ${LLD_EXEC} -o ${elf_file} --image-base=0x400000
              --eh-frame-hdr --section-start=.eh_frame=0x400800
              --section-start=.neverd.eh_frame.limit=0x401000
              --section-start=.eh_frame_hdr=0x401800
              --section-start=.neverd.eh_frame_hdr.limit=0x401c00
              --section-start=.text=0x402000 -e _start ${obj_file}
              ${dwarf_unwind_slack_x64}
      DEPENDS ${obj_file} ${dwarf_unwind_slack_x64}
      COMMENT "Linking ${base_name} -> x86_64 ELF executable")
    list(APPEND ELF_EXECUTABLES ${elf_file})
  endforeach()

  # AArch64 ELF executables
  foreach(a64_base test_patch_switch_a64 test_patch_xcall_a64 test_switch_a64)
    set(a64_obj "${CMAKE_CURRENT_BINARY_DIR}/${a64_base}.o")
    set(a64_elf "${CMAKE_CURRENT_BINARY_DIR}/${a64_base}_elf")
    add_custom_command(
      OUTPUT ${a64_elf}
      COMMAND ${LLD_EXEC} -m aarch64linux -o ${a64_elf}
              --image-base=0x400000 --eh-frame-hdr
              --section-start=.eh_frame=0x400800
              --section-start=.neverd.eh_frame.limit=0x401000
              --section-start=.eh_frame_hdr=0x402000
              --section-start=.neverd.eh_frame_hdr.limit=0x403000
              --section-start=.text=0x410000 -e _start ${a64_obj}
              ${dwarf_unwind_slack_a64}
      DEPENDS ${a64_obj} ${dwarf_unwind_slack_a64}
      COMMENT "Linking ${a64_base} -> AArch64 ELF executable")
    list(APPEND ELF_EXECUTABLES ${a64_elf})
  endforeach()

  # ARM32 ELF executables
  foreach(arm_base test_patch_switch_arm test_patch_xcall_arm test_switch_arm)
    set(arm_obj "${CMAKE_CURRENT_BINARY_DIR}/${arm_base}.o")
    set(arm_elf "${CMAKE_CURRENT_BINARY_DIR}/${arm_base}_elf")
    add_custom_command(
      OUTPUT ${arm_elf}
      COMMAND ${LLD_EXEC} -m armelf -o ${arm_elf} --image-base=0x400000
              --section-start=.ARM.exidx=0x400800
              --section-start=.neverd.arm_exidx.limit=0x401800
              --section-start=.text=0x410000 -e _start ${arm_obj}
              ${arm_unwind_slack}
      DEPENDS ${arm_obj} ${arm_unwind_slack}
      COMMENT "Linking ${arm_base} -> ARM32 ELF executable")
    list(APPEND ELF_EXECUTABLES ${arm_elf})
  endforeach()
endif()

add_custom_target(lift-test-objects DEPENDS ${TEST_OBJECTS} ${ELF_EXECUTABLES})
add_custom_target(lift-x87-test-objects
  DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/test_x87_fpu32.o")
add_dependencies(NeverDX87CallGraphTests neverd lift-x87-test-objects)
add_dependencies(NeverDLiftTests lift-test-objects)
add_dependencies(NeverDJumpTableTests lift-test-objects)
add_dependencies(NeverDNativePointerRelocationBoundaryTests lift-test-objects)
if(COFF_NATIVE_EH_TEST_OBJECTS)
  add_custom_target(lift-coff-native-eh-test-objects
                    DEPENDS ${COFF_NATIVE_EH_TEST_OBJECTS})
  add_dependencies(NeverDLiftTests lift-coff-native-eh-test-objects)
endif()

add_neverd_unittest(NeverDLLVMCAllocaTests
  core/LLVMCAllocaTests.cpp
  LINK_COMPONENTS BackendC
)

add_neverd_unittest(NeverDCSourcePresentationTests
  core/CSourcePresentationTests.cpp
  core/CStringCommentTests.cpp
  LINK_COMPONENTS BackendC Types
)
target_include_directories(NeverDCSourcePresentationTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)
target_include_directories(NeverDLLVMCAllocaTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDLLVMCIntrinsicSemanticTests
  core/LLVMCIntrinsicSemanticTests.cpp
  core/LLVMCFunnelShiftTests.cpp
  LINK_COMPONENTS BackendC
)
target_include_directories(NeverDLLVMCIntrinsicSemanticTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# The feature repository retains compiler-produced objects and their manifests.
# Use those objects, rather than a hand-written stand-in for a standard library.
set(_library_feature_dir "${CMAKE_CURRENT_BINARY_DIR}/library-features/libcxx")
set(_library_feature_archive
  "${CMAKE_SOURCE_DIR}/signatures/features/evidence/libcxx-23git-arm64-macos-abi1-alternate-clang22.tar.gz")
add_custom_command(
  OUTPUT "${_library_feature_dir}/accessors-inline.o"
  COMMAND ${CMAKE_COMMAND} -E make_directory "${_library_feature_dir}"
  COMMAND ${CMAKE_COMMAND} -E chdir "${_library_feature_dir}"
    ${CMAKE_COMMAND} -E tar xzf "${_library_feature_archive}"
  DEPENDS "${_library_feature_archive}"
  VERBATIM)
add_custom_target(neverd-library-feature-fixtures
  DEPENDS "${_library_feature_dir}/accessors-inline.o")
add_neverd_unittest(NeverDLibraryRecognitionTests
  core/LibraryRecognitionTests.cpp
  LINK_COMPONENTS Pipeline Sigs)
add_dependencies(NeverDLibraryRecognitionTests neverd-library-feature-fixtures)
target_compile_definitions(NeverDLibraryRecognitionTests PRIVATE
  NEVERD_LIBRARY_FEATURE_DIR="${CMAKE_SOURCE_DIR}/signatures/features/rules"
  NEVERD_LIBRARY_FIXTURE_DIR="${_library_feature_dir}")

if(TARGET neverd-worker AND Python3_Interpreter_FOUND)
  add_test(NAME NeverDWorkerLibraryFeatures
    COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_SOURCE_DIR}/tools/neverd-worker/tests/library_features_test.py"
      "$<TARGET_FILE:neverd-worker>"
      "${_library_feature_dir}/accessors-inline.o"
      "${CMAKE_SOURCE_DIR}/signatures/features/rules/libcxx-23git-arm64-macos-abi1-alternate-clang22.json")
  set_tests_properties(NeverDWorkerLibraryFeatures PROPERTIES TIMEOUT 60 LABELS "unit;library-recognition;worker")
endif()

if(TARGET neverd AND Python3_Interpreter_FOUND AND CLANG_EXEC)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND
     CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$" AND
     NOT CMAKE_CROSSCOMPILING)
    add_test(NAME NeverDX86TBMPipeline
      COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/x86/tbm_pipeline_test.py"
        "$<TARGET_FILE:neverd>" "${CLANG_EXEC}")
    set_tests_properties(NeverDX86TBMPipeline PROPERTIES
      TIMEOUT 600 LABELS "unit;x86;source;cli")
    add_test(NAME NeverDX86ADXPipeline
      COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/x86/adx_pipeline_test.py"
        "$<TARGET_FILE:neverd>" "${CLANG_EXEC}")
    set_tests_properties(NeverDX86ADXPipeline PROPERTIES
      TIMEOUT 600 LABELS "unit;x86;source;cli")
    add_test(NAME NeverDX86BMI2Pipeline
      COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/x86/bmi2_pipeline_test.py"
        "$<TARGET_FILE:neverd>" "${CLANG_EXEC}")
    set_tests_properties(NeverDX86BMI2Pipeline PROPERTIES
      TIMEOUT 600 LABELS "unit;x86;source;cli")
    add_test(NAME NeverDX86BMILogicPipeline
      COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/x86/bmi_logic_pipeline_test.py"
        "$<TARGET_FILE:neverd>" "${CLANG_EXEC}")
    set_tests_properties(NeverDX86BMILogicPipeline PROPERTIES
      TIMEOUT 600 LABELS "unit;x86;source;cli")
    add_test(NAME NeverDX86BitCountPipeline
      COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/x86/bitcount_pipeline_test.py"
        "$<TARGET_FILE:neverd>" "${CLANG_EXEC}")
    set_tests_properties(NeverDX86BitCountPipeline PROPERTIES
      TIMEOUT 600 LABELS "unit;x86;source;cli")
    add_test(NAME NeverDX86BEXTRPipeline
      COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/x86/bextr_pipeline_test.py"
        "$<TARGET_FILE:neverd>" "${CLANG_EXEC}")
    set_tests_properties(NeverDX86BEXTRPipeline PROPERTIES
      TIMEOUT 600 LABELS "unit;x86;source;cli")
  endif()
  add_test(NAME NeverDLibraryFeatureCLI
    COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/library_cli_test.py"
      "$<TARGET_FILE:neverd>"
      "${_library_feature_dir}/accessors-inline.o"
      "${CMAKE_SOURCE_DIR}/signatures/features/rules/libcxx-23git-arm64-macos-abi1-alternate-clang22.json"
      "${CLANG_EXEC}")
  set_tests_properties(NeverDLibraryFeatureCLI PROPERTIES
    TIMEOUT 120 LABELS "unit;library-recognition;cli")
endif()

# Link the original MSVC /Z7 objects locally so their CodeView locations can be
# authenticated to an actual PE/PDB pair on every host with lld-link. The ATL
# fixtures are analysis-only: unresolved platform calls are never executed.
if(LLD_LINK_EXEC AND CLANG_EXEC)
  set(_library_msvc_dir "${CMAKE_CURRENT_BINARY_DIR}/library-features/msvc")
  set(_library_msvc_archive "${CMAKE_SOURCE_DIR}/signatures/features/evidence/msvc-14.44.35207-x64-release.tar.gz")
  add_custom_command(
    OUTPUT "${_library_msvc_dir}/accessors-inline.obj"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${_library_msvc_dir}"
    COMMAND ${CMAKE_COMMAND} -E chdir "${_library_msvc_dir}"
      ${CMAKE_COMMAND} -E tar xzf "${_library_msvc_archive}"
    DEPENDS "${_library_msvc_archive}" VERBATIM)
  add_custom_command(
    OUTPUT "${_library_msvc_dir}/link-storage.obj"
    COMMAND "${CLANG_EXEC}" -target x86_64-pc-windows-msvc -c
      "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/library_link_storage.c"
      -o "${_library_msvc_dir}/link-storage.obj"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/library_link_storage.c"
      "${_library_msvc_dir}/accessors-inline.obj" VERBATIM)
  set(_library_msvc_outputs)
  # A real import thunk lets the PE loader authenticate the exception
  # personality without a Windows runtime implementation on the build host.
  foreach(_runtime vcruntime vcruntime_base)
    add_custom_command(
      OUTPUT "${_library_msvc_dir}/${_runtime}.lib"
      COMMAND "${LLD_LINK_EXEC}" /lib /machine:x64
        "/def:${CMAKE_CURRENT_SOURCE_DIR}/fixtures/library_${_runtime}.def"
        "/out:${_library_msvc_dir}/${_runtime}.lib"
      DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/library_${_runtime}.def"
        "${_library_msvc_dir}/accessors-inline.obj" VERBATIM)
  endforeach()
  foreach(_profile accessors-inline accessors-negative-configuration atl_string-inline atl_com-inline)
    add_custom_command(
      OUTPUT "${_library_msvc_dir}/${_profile}.dll" "${_library_msvc_dir}/${_profile}.pdb"
      COMMAND "${LLD_LINK_EXEC}" /dll /noentry /nodefaultlib /force:unresolved
        /opt:noref /opt:noicf /debug:full "/out:${_profile}.dll" "/pdb:${_profile}.pdb" "${_profile}.obj" link-storage.obj vcruntime.lib vcruntime_base.lib
      WORKING_DIRECTORY "${_library_msvc_dir}"
      DEPENDS "${_library_msvc_dir}/accessors-inline.obj" "${_library_msvc_dir}/link-storage.obj" "${_library_msvc_dir}/vcruntime.lib" "${_library_msvc_dir}/vcruntime_base.lib" VERBATIM)
    list(APPEND _library_msvc_outputs "${_library_msvc_dir}/${_profile}.dll")
  endforeach()
  add_custom_target(neverd-library-msvc-fixtures DEPENDS ${_library_msvc_outputs})
  target_sources(NeverDLibraryRecognitionTests PRIVATE core/MsvcLibraryRecognitionTests.cpp)
  add_dependencies(NeverDLibraryRecognitionTests neverd-library-msvc-fixtures)
  target_compile_definitions(NeverDLibraryRecognitionTests PRIVATE
    NEVERD_LIBRARY_MSVC_FIXTURE_DIR="${_library_msvc_dir}")
  if(TARGET neverd AND Python3_Interpreter_FOUND)
    add_test(NAME NeverDLibraryFeatureMsvcCLI
      COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/library_cli_test.py"
        "$<TARGET_FILE:neverd>"
        "${_library_msvc_dir}/accessors-inline.dll"
        "${CMAKE_SOURCE_DIR}/signatures/features/rules/msvc-14.44.35207-x64-release-stl.json"
        "${CLANG_EXEC}" msvc-names)
    set_tests_properties(NeverDLibraryFeatureMsvcCLI PROPERTIES
      TIMEOUT 120 LABELS "unit;library-recognition;cli")
  endif()
else()
  message(STATUS "MSVC library consumer fixtures skipped: lld-link unavailable")
endif()

set(_library_libc_dir "${CMAKE_CURRENT_BINARY_DIR}/library-features/musl")
set(_library_libc_archive "${CMAKE_SOURCE_DIR}/signatures/features/evidence/musl-1.2.5-x64-clang22-memory.tar.gz")
add_custom_command(
  OUTPUT "${_library_libc_dir}/library-memory.elf" "${_library_libc_dir}/library-memory.truth.json"
  COMMAND ${CMAKE_COMMAND} -E make_directory "${_library_libc_dir}"
  COMMAND ${CMAKE_COMMAND} -E chdir "${_library_libc_dir}"
    ${CMAKE_COMMAND} -E tar xzf "${_library_libc_archive}"
  DEPENDS "${_library_libc_archive}" VERBATIM)
add_custom_target(neverd-library-libc-fixtures
  DEPENDS "${_library_libc_dir}/library-memory.elf" "${_library_libc_dir}/library-memory.truth.json")
target_sources(NeverDLibraryRecognitionTests PRIVATE core/LibcLibraryRecognitionTests.cpp)
add_dependencies(NeverDLibraryRecognitionTests neverd-library-libc-fixtures)
target_compile_definitions(NeverDLibraryRecognitionTests PRIVATE
  NEVERD_LIBRARY_LIBC_FIXTURE_DIR="${_library_libc_dir}")

add_neverd_unittest(NeverDX86FPStateAccuracyTests
  x86_64/X86_64_FPStateAccuracyTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX86FPStateAccuracyTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)
set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES
  "${CMAKE_CURRENT_SOURCE_DIR}/x86_64/X86FPStateTestExecution.cmake")

add_neverd_unittest(NeverDX86FPConversionAccuracyTests
  x86_64/X86_64_FPConversionAccuracyTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX86FPConversionAccuracyTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)
add_neverd_unittest(NeverDX86FPScalarConvertStateTests
  x86_64/X86_64_FPScalarConvertStateTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX86FPScalarConvertStateTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)
add_neverd_unittest(NeverDX86FPPackedConvertStateTests
  x86_64/X86_64_FPPackedConvertStateTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX86FPPackedConvertStateTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)
add_neverd_unittest(NeverDX86F16CStateTests
  x86_64/X86_64_F16CStateTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX86F16CStateTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)

add_neverd_unittest(NeverDX86X87ConstantTests
  x86_64/X86_64_X87ConstantTests.cpp
  x86_64/X87NativeStateTests.cpp
  x86_64/X87EnvironmentTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX86X87ConstantTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)

add_neverd_unittest(NeverDX86X87SignAccuracyTests
  x86_64/X86_64_X87SignAccuracyTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX86X87SignAccuracyTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)

add_neverd_unittest(NeverDX86X87IntegerLoadTests
  x86_64/X86_64_X87IntegerLoadTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX86X87IntegerLoadTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)

add_neverd_unittest(NeverDX86X87ConvertStateTests
  x86_64/X86_64_X87ConvertStateTests.cpp
  x86_64/X86_64_X87FaultTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX86X87ConvertStateTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)

add_neverd_unittest(NeverDX86ThreeDNowContextTests
  x86_64/X86ThreeDNowContextTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX86ThreeDNowContextTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)

add_neverd_unittest(NeverDX87MMXStateTests
  x86_64/X87MMXStateTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX87MMXStateTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)

add_neverd_unittest(NeverDX86ComiStateTests
  x86_64/X86_64_ComiStateTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX86ComiStateTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)
add_neverd_unittest(NeverDX86MaskCompareStateTests
  x86_64/X86_64_MaskCompareStateTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX86MaskCompareStateTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)
add_neverd_unittest(NeverDX86FPRoundAccuracyTests
  TIMEOUT 300
  x86_64/X86_64_FPRoundAccuracyTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX86FPRoundAccuracyTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)
add_neverd_unittest(NeverDX86FPApprox12AccuracyTests
  x86_64/X86_64_FPApprox12AccuracyTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX86FPApprox12AccuracyTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)
add_neverd_unittest(NeverDX86EncodingAccuracyTests
  x86_64/X86_64_EncodingAccuracyTests.cpp
  LINK_COMPONENTS Decode Lift Loader)

add_neverd_unittest(NeverDX86FPMinMaxAccuracyTests
  x86_64/X86_64_FPMinMaxAccuracyTests.cpp
  LINK_COMPONENTS IRLow Loader)

add_neverd_unittest(NeverDX86FPArithStateAccuracyTests
  x86_64/X86_64_FPArithStateAccuracyTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX86FPArithStateAccuracyTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)

add_neverd_unittest(NeverDX86FPFmaStateAccuracyTests
  x86_64/X86_64_FPFmaStateAccuracyTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX86FPFmaStateAccuracyTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)

add_neverd_unittest(NeverDX86RdSspAccuracyTests
  x86_64/X86_64_RdSspAccuracyTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX86RdSspAccuracyTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)

add_neverd_unittest(NeverDX86SIMDAccuracyTests
  x86_64/X86_64_SIMDAccuracyTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX86SIMDAccuracyTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)

add_neverd_unittest(NeverDX86SourceAccuracyTests
  x86_64/X86_64_SourceAccuracyTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX86SourceAccuracyTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)

add_neverd_unittest(NeverDX86StateAccuracyTests
  x86_64/X86_64_StateAccuracyTests.cpp
  LINK_COMPONENTS Pipeline BackendC CodeGen)
target_include_directories(NeverDX86StateAccuracyTests PRIVATE
  ${CMAKE_SOURCE_DIR}/unittests)

add_neverd_unittest(NeverDMedCachedCallTargetTests
  core/MedCachedCallTargetTests.cpp
  LINK_COMPONENTS BackendC)

add_neverd_unittest(NeverDWindowsEHSourceTests
  eh/COFFExceptionIRTests.cpp LINK_COMPONENTS Pipeline BackendC)
target_include_directories(NeverDWindowsEHSourceTests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})
target_compile_definitions(NeverDWindowsEHSourceTests PRIVATE
  NEVERD_RUNTIME_FIXTURE_COMPILER="${NEVERD_HOST_RUNTIME_FIXTURE_COMPILER_EXECUTABLE}")

add_neverd_unittest(NeverDHighPointerTypeInferenceTests
  core/DeclaredTypeTests.cpp
  core/HighPointerTypeInferenceTests.cpp
  core/HighCVirtualCallTests.cpp LINK_COMPONENTS BackendC Types)
target_compile_definitions(NeverDHighPointerTypeInferenceTests PRIVATE
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
add_neverd_unittest(NeverDDebugCallReceiverTests
  core/DebugCallReceiverTests.cpp LINK_COMPONENTS Pipeline)
add_neverd_unittest(NeverDCDisplayFrameRecordTests
  core/CDisplayFrameRecordTests.cpp LINK_COMPONENTS BackendC)
add_neverd_unittest(NeverDHighCFrameStorageTests
  core/CFrameRecordTests.cpp
  core/HighCFrameStorageTests.cpp
  core/HighCResultNamesTests.cpp
  LINK_COMPONENTS BackendC)
add_neverd_unittest(NeverDHighCObservedReadTests
  core/HighCObservedReadTests.cpp
  LINK_COMPONENTS BackendC IRHigh IRMed)
add_neverd_unittest(NeverDCMemberCallTests
  core/CMemberCallTests.cpp
  LINK_COMPONENTS BackendC
  LINK_LIBS LLVMAsmParser)

add_neverd_unittest(NeverDCOFFOrdinalImportTests
  format/COFFOrdinalImportTests.cpp

  LINK_COMPONENTS
  Loader
)

target_include_directories(NeverDCOFFOrdinalImportTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

# Value identity at the Win64 argument-forwarding boundary.
target_sources(NeverDLiftTests PRIVATE core/HighCallParameterForwardingTests.cpp)
add_neverd_unittest(NeverDHighCallParameterForwardingTests
  core/HighCallParameterForwardingTests.cpp
  LINK_COMPONENTS IRHigh IRMed IRLow)
target_include_directories(NeverDHighCallParameterForwardingTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})

target_sources(NeverDLiftTests PRIVATE core/MedPhiPlacementTests.cpp)
add_neverd_unittest(NeverDMedPhiPlacementTests
  core/MedPhiPlacementTests.cpp
  LINK_COMPONENTS IRMed IRLow)
target_include_directories(NeverDMedPhiPlacementTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})

target_sources(NeverDLiftTests PRIVATE core/MedTempLivenessTests.cpp)
add_neverd_unittest(NeverDMedTempLivenessTests
  core/MedTempLivenessTests.cpp
  LINK_COMPONENTS IRMed IRLow)
target_include_directories(NeverDMedTempLivenessTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})

target_sources(NeverDLiftTests PRIVATE core/HighFlagReadTests.cpp)
add_neverd_unittest(NeverDHighFlagReadTests
  core/HighFlagReadTests.cpp
  LINK_COMPONENTS BackendC)
