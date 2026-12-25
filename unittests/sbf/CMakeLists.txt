add_neverd_unittest(NeverDSBFEmitterTests
  SBFEmitterTests.cpp
  SBFSourcePartitionTests.cpp

  LINK_COMPONENTS
  SBF
)

target_include_directories(NeverDSBFEmitterTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDSBFSourceDifferentialTests
  SBFSourceDifferentialTests.cpp

  LINK_COMPONENTS
  Loader
  Support
  SBF
)

target_include_directories(NeverDSBFSourceDifferentialTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDSBFLLVMEmitterTests
  SBFLLVMEmitterTests.cpp

  LINK_COMPONENTS
  SBF
)

target_include_directories(NeverDSBFLLVMEmitterTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDSBFLLVMDifferentialTests
  SBFLLVMDifferentialTests.cpp

  LINK_COMPONENTS
  SBF

  LINK_LIBS
  ${NEVERD_LLVM_JIT_LIBS}
)

target_include_directories(NeverDSBFLLVMDifferentialTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDSBFSemanticTests
  SBFSemanticTests.cpp

  LINK_COMPONENTS
  Loader
  SBF
)

target_include_directories(NeverDSBFSemanticTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDSBFMetadataTests
  SBFMetadataTests.cpp

  LINK_COMPONENTS
  SBF
)

target_include_directories(NeverDSBFMetadataTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDSBFSolanaModelTests
  SBFSerializedInputTests.cpp
  SBFSolanaModelTests.cpp
  SBFSolanaCPITests.cpp
  SBFSolanaPDATests.cpp
  SBFSolanaRecoveryTests.cpp
  SBFWordRecoveryTests.cpp

  LINK_COMPONENTS
  Loader
  Support
  SBF
)

target_include_directories(NeverDSBFSolanaModelTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDSBFAnalyzerTests
  SBFAnalyzerTests.cpp
  SBFAnalysisReportTests.cpp
  SBFCallXContextTests.cpp
  SBFCallXQualificationTests.cpp
  SBFCallXRelocatedClosureTests.cpp
  SBFCheckedInputContextTests.cpp
  SBFImmutableLoadTests.cpp

  LINK_COMPONENTS
  Loader
  SBF
)

add_neverd_unittest(NeverDSBFVerifierTests
  SBFVerifierTests.cpp

  LINK_COMPONENTS
  Loader
  SBF
)

target_include_directories(NeverDSBFVerifierTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

target_include_directories(NeverDSBFAnalyzerTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${CMAKE_SOURCE_DIR}/lib/sbf/analysis
  ${LLVM_INCLUDE_DIRS}
)

add_test(NAME NeverDSBFCorpusRunnerTests
  COMMAND ${Python3_EXECUTABLE} -m unittest scripts.tests.test_sbf_corpus)
set_tests_properties(NeverDSBFCorpusRunnerTests PROPERTIES
  WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
  LABELS NeverDSBFCorpusRunnerTests)

add_neverd_unittest(NeverDSBFProgramImageTests
  SBFProgramImageTests.cpp
  SBFRegisterTraceTests.cpp
  ${CMAKE_SOURCE_DIR}/tools/neverd-sbf-corpus/SBFRegisterTrace.cpp

  LINK_COMPONENTS
  Loader
  SBF
)

target_include_directories(NeverDSBFProgramImageTests PRIVATE
  ${CMAKE_SOURCE_DIR}/tools/neverd-sbf-corpus
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDSBFMalformedCorpusTests
  SBFMalformedCorpusTests.cpp

  LINK_COMPONENTS
  Loader
  Support
  SBF
)

target_include_directories(NeverDSBFMalformedCorpusTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDSBFISAConformanceTests
  SBFISAConformanceTests.cpp

  LINK_COMPONENTS
  Loader
  SBF
)

target_include_directories(NeverDSBFISAConformanceTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDSBFLoaderTests
  SBFLoaderTests.cpp

  LINK_COMPONENTS
  Loader
  Support
  SBF
)

target_include_directories(NeverDSBFLoaderTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDSBFIntegrationTests
  SBFIntegrationTests.cpp

  LINK_LIBS
  neverd_shared
)

# The integration fixture also uses internal SBF and LLVM support helpers.
# ELF and Mach-O resolve those symbols from neverd_shared, but the Windows
# import library only exposes public DLL exports, so link the component archive
# explicitly on Windows.
if(WIN32)
  target_link_libraries(NeverDSBFIntegrationTests PRIVATE NeverDSBF NeverDSupport)
endif()

target_include_directories(NeverDSBFIntegrationTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${LLVM_INCLUDE_DIRS}
)

add_neverd_unittest(NeverDSBFUpstreamConformanceTests
  SBFUpstreamConformanceTests.cpp

  LINK_COMPONENTS
  Loader
  Support
  SBF
)

target_include_directories(NeverDSBFUpstreamConformanceTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${LLVM_INCLUDE_DIRS}
)

# This suite is always discoverable but skips unless both NEVERD_SBPF_ORACLE
# and NEVERD_SBPF_ROOT select an independently built official oracle and its
# pinned corpus.  Keeping it separate makes the process boundary visible in
# CTest labels and release logs.
add_neverd_unittest(NeverDSBFExternalOracleTests
  SBFExternalOracleTests.cpp

  LINK_COMPONENTS
  Loader
  Support
  SBF
)

target_include_directories(NeverDSBFExternalOracleTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${LLVM_INCLUDE_DIRS}
)

# Agave publishes its validator-compatible ELF-loader input/output records in
# Firedancer's pinned test-vector corpus. The executable stays discoverable in
# every build, skips when no root is selected, and fails closed when CI sets
# NEVERD_REQUIRE_AGAVE_CONFORMANCE=1.
add_neverd_unittest(NeverDSBFAgaveConformanceTests
  SBFAgaveConformanceTests.cpp

  LINK_COMPONENTS
  Loader
  Support
  SBF
)

target_include_directories(NeverDSBFAgaveConformanceTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${LLVM_INCLUDE_DIRS}
)
