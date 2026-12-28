include(${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDPerformance.cmake)
neverd_add_item_packing()

add_neverd_component_library(NeverDFast
  FastBytecode.cpp
  FastCodeLabels.cpp
  FastDecompile.cpp
  FastElements.cpp
  FastEvaluate.cpp
  FastExplore.cpp
  FastFixedAddresses.cpp
  FastFlow.cpp
  FastGivenArguments.cpp
  FastGraph.cpp
  FastImageBytes.cpp
  FastImageNames.cpp
  FastJumps.cpp
  FastKept.cpp
  FastLoopTests.cpp
  FastOpenTables.cpp
  FastParameters.cpp
  FastPrint.cpp
  FastPrototype.cpp
  FastPrintRegions.cpp
  FastPrintReturnSwitch.cpp
  FastRegisters.cpp
  FastResultBytes.cpp
  FastStructure.cpp
  FastTextStore.cpp
  FastValue.cpp
  FastVectors.cpp
  AArch64/FastAArch64Intrinsics.cpp
  AArch64/FastAArch64JumpTables.cpp
  AArch64/FastAArch64Registers.cpp
  ARM/FastARMJumpTables.cpp
  ARM/FastARMRegisters.cpp
  MIPS/FastMIPSIntrinsics.cpp
  MIPS/FastMIPSJumpTables.cpp
  MIPS/FastMIPSRegisters.cpp
  PowerPC/FastPowerPCJumpTables.cpp
  PowerPC/FastPowerPCRegisters.cpp
  RISCV/FastRISCVIntrinsics.cpp
  RISCV/FastRISCVJumpTables.cpp
  RISCV/FastRISCVRegisters.cpp
  SPARC/FastSPARCRegisters.cpp
  AVR/FastAVRRegisters.cpp
  Xtensa/FastXtensaRegisters.cpp
  X86/FastX86Intrinsics.cpp
  X86/FastX86JumpTables.cpp
  X86/FastX86Registers.cpp
  X86/FastX86WindowsImports.cpp
  X86/FastX87.cpp

  LINK_COMPONENTS
  Decode
  EVM
  SBF
  IR
  LibC
  Loader
  Types

  LINK_LIBS neverd_item_packing
)

# Derive i386 import adjustments and Win64 kernel arguments from the
# configured headers. Cross builds cannot necessarily run a target executable.
if(NOT CMAKE_CROSSCOMPILING)
  add_executable(NeverDFastImportGenerator EXCLUDE_FROM_ALL
    X86/GenerateX86ImportPops.cpp)
  target_link_libraries(NeverDFastImportGenerator PRIVATE NeverDTypes)
  set_target_properties(NeverDFastImportGenerator PROPERTIES
    FOLDER "NeverD/Generators"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generators")
  set(ImportIndexDir "${CMAKE_CURRENT_BINARY_DIR}/imports/$<CONFIG>")
  set(ImportIndex "${ImportIndexDir}/FastX86ImportPops.inc")
  add_custom_command(
    OUTPUT "${ImportIndex}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${ImportIndexDir}"
    COMMAND NeverDFastImportGenerator "${ImportIndex}.tmp"
    COMMAND "${CMAKE_COMMAND}" -E rename "${ImportIndex}.tmp" "${ImportIndex}"
    DEPENDS NeverDFastImportGenerator
    COMMENT "Indexing Windows declarations for FAST"
    VERBATIM)
  target_sources(NeverDFast PRIVATE "${ImportIndex}")
  set_source_files_properties(X86/FastX86WindowsImports.cpp PROPERTIES
    COMPILE_DEFINITIONS NEVERD_FAST_X86_IMPORT_INDEX
    INCLUDE_DIRECTORIES "${ImportIndexDir}")
endif()
