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
  FastLibraryRecords.cpp
  FastLoopTests.cpp
  FastOpenTables.cpp
  FastParameters.cpp
  FastPrint.cpp
  FastPropagation.cpp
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
  M68K/FastM68KRegisters.cpp
  SPU/FastSPURegisters.cpp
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

# Tables derived from the configured headers when NeverD is built: each by a
# program of its own, for one source to include. Cross builds cannot
# necessarily run a target executable; there the source reads the headers.
function(neverd_fast_table Generator Directory Table)
  cmake_parse_arguments(PARSE_ARGV 3 TABLE "" "FOR;DEFINITION;COMMENT"
    "SOURCES")
  add_executable(${Generator} EXCLUDE_FROM_ALL ${TABLE_SOURCES})
  target_link_libraries(${Generator} PRIVATE NeverDTypes)
  set_target_properties(${Generator} PROPERTIES
    FOLDER "NeverD/Generators"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generators")
  set(TableDir "${CMAKE_CURRENT_BINARY_DIR}/${Directory}/$<CONFIG>")
  set(TablePath "${TableDir}/${Table}")
  add_custom_command(
    OUTPUT "${TablePath}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${TableDir}"
    COMMAND ${Generator} "${TablePath}.tmp"
    COMMAND "${CMAKE_COMMAND}" -E rename "${TablePath}.tmp" "${TablePath}"
    DEPENDS ${Generator}
    COMMENT "${TABLE_COMMENT}"
    VERBATIM)
  target_sources(NeverDFast PRIVATE "${TablePath}")
  set_source_files_properties(${TABLE_FOR} PROPERTIES
    COMPILE_DEFINITIONS ${TABLE_DEFINITION}
    INCLUDE_DIRECTORIES "${TableDir}")
endfunction()
if(NOT CMAKE_CROSSCOMPILING)
  # The i386 import adjustments and Win64 kernel arguments.
  neverd_fast_table(NeverDFastImportGenerator imports FastX86ImportPops.inc
    SOURCES X86/GenerateX86ImportPops.cpp
    FOR X86/FastX86WindowsImports.cpp
    DEFINITION NEVERD_FAST_X86_IMPORT_INDEX
    COMMENT "Indexing Windows declarations for FAST")
  # The records library routines take and return pointers to.
  neverd_fast_table(NeverDFastRecordGenerator records FastLibraryRecords.inc
    SOURCES GenerateLibraryRecords.cpp FastRecordRows.cpp
    FOR FastLibraryRecords.cpp
    DEFINITION NEVERD_FAST_LIBRARY_RECORDS
    COMMENT "Indexing the records of library routines for FAST")
else()
  target_sources(NeverDFast PRIVATE FastRecordRows.cpp)
endif()
