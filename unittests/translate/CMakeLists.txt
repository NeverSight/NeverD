add_library(NeverDX86LocalApicProofs OBJECT
  x86/X86LocalApicProofs.cpp
  x86/X86LocalApicArrivalProofs.cpp
  x86/X86LocalApicPriorityProofs.cpp)
target_compile_features(NeverDX86LocalApicProofs PRIVATE cxx_std_20)
target_include_directories(NeverDX86LocalApicProofs PRIVATE
  "${CMAKE_SOURCE_DIR}/include")
set_target_properties(NeverDX86LocalApicProofs PROPERTIES FOLDER "NeverD/Tests")
add_dependencies(NeverDUnitTests NeverDX86LocalApicProofs)

add_neverd_unittest(NeverDX64PagedExecutionTests
  x86/X64PagedExecutionTests.cpp
  LINK_COMPONENTS Pipeline X64PagedEventDelivery
)
target_compile_definitions(NeverDX64PagedExecutionTests PRIVATE
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}"
  NEVERD_BINARY="$<TARGET_FILE:neverd>"
  TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../lift")

add_neverd_unittest(NeverDX86PagingTests
  x86/X86PagingTests.cpp
  x86/X86CompatibilityPagingTests.cpp
  x86/X86LegacySegmentTests.cpp
  x86/X86LegacySegmentExecutionTests.cpp
  x86/X86LegacyExecutionTests.cpp
  x86/X86LegacyTaskTests.cpp
  x86/X86LegacyVM86Tests.cpp
  x86/X86LegacyReturnContinuationTests.cpp
  x86/X86PagingNativeTests.cpp
  x86/X64PagedEventDeliveryTests.cpp

  LINK_COMPONENTS
  Translate
  X64PagedEventDelivery
)

add_neverd_unittest(NeverDX86LegacySourceTests
  x86/X86LegacySourceTests.cpp
  LINK_COMPONENTS Pipeline Translate
  LINK_LIBS neverd_shared
)
target_compile_definitions(NeverDX86LegacySourceTests PRIVATE
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}"
  NEVERD_BINARY="$<TARGET_FILE:neverd>"
  TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../lift")
add_dependencies(NeverDX86LegacySourceTests neverd)

add_neverd_unittest(NeverDTranslationContractTests
  ${CMAKE_SOURCE_DIR}/tools/neverd/NeverDTranslateOutput.cpp
  GuestMemoryRuntimeTests.cpp
  GuestStateTests.cpp
  NativeTranslationSessionTests.cpp
  ResolvedHostTargetTests.cpp
  RuntimeCodeMemoryTests.cpp
  RuntimeGuestStateTests.cpp
  RuntimeHelpersTests.cpp
  RuntimeSymbolRegistryTests.cpp
  TranslationIRVerifierTests.cpp
  TranslationArtifactVerifierTests.cpp
  TranslationJITLinkerTests.cpp
  TranslationCLIContractTests.cpp
  TranslationLinkGraphVerifierTests.cpp
  TranslationObjectCompilerTests.cpp
  TranslationObjectRequestTests.cpp
  x86/X86TranslationBlockBuilderTests.cpp
  x86/X86TranslationBlockLowererTests.cpp
  x86/X87PortableRuntimeTests.cpp

  LINK_COMPONENTS
  Support
  Translate

  LINK_LIBS
  LLVMObjectYAML
)

target_include_directories(NeverDTranslationContractTests PRIVATE
  ${CMAKE_SOURCE_DIR}/include
  ${CMAKE_SOURCE_DIR}/lib/translate
  ${CMAKE_SOURCE_DIR}/tools/neverd
  ${LLVM_INCLUDE_DIRS}
)

target_compile_definitions(NeverDTranslationContractTests PRIVATE
  NEVERD_BINARY="$<TARGET_FILE:neverd>"
)

if(TARGET neverd)
  add_dependencies(NeverDTranslationContractTests neverd)
endif()

if(TARGET neverd_shared)
  # Pins the standalone C layout and the owned libneverd translation boundary
  # without folding the shared-library ABI into the internal C++ contract
  # suite.
  add_neverd_unittest(NeverDTranslationCAPITests
    TranslationCAPIHeaderC.c
    TranslationCAPITests.cpp

    LINK_LIBS
    neverd_shared
    LLVMObject
    LLVMTargetParser
  )

  target_include_directories(NeverDTranslationCAPITests PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${LLVM_INCLUDE_DIRS}
  )

  # The public translation ABI must retain its frozen layout even when a
  # consumer compiles C enum tags with the smallest possible representation.
  if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(TranslationCAPIHeaderC.c PROPERTIES
      COMPILE_OPTIONS "-fshort-enums"
    )
  endif()
  if(MSVC)
    # File-scope _Static_assert is C11.  MSVC compiles .c as C89 unless told.
    set_source_files_properties(TranslationCAPIHeaderC.c PROPERTIES
      COMPILE_OPTIONS /std:c11)
  endif()

  # Compile the emitted SDK exactly as a native C consumer sees it.
  # Deliberately do not link neverd_shared: its PUBLIC source-tree include
  # directory must not mask an incomplete staged include hierarchy.  The
  # utility dependency waits for neverd_shared's linked output and POST_BUILD
  # SDK copy.  A direct library dependency allows Ninja to start either C
  # compilation before linking, while the staged headers are still absent.
  add_executable(NeverDStagedCSDKHeaderTests
    StagedCSDKCanonicalHeader.c
    StagedCSDKFlatHeader.c
  )

  set_target_properties(NeverDStagedCSDKHeaderTests PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED YES
    C_EXTENSIONS NO
    FOLDER "NeverD/Tests"
  )

  target_include_directories(NeverDStagedCSDKHeaderTests PRIVATE
    "$<TARGET_FILE_DIR:neverd_shared>/sdk"
  )

  add_custom_target(NeverDStagedCSDKHeadersReady
    DEPENDS "$<TARGET_FILE:neverd_shared>"
  )
  add_dependencies(NeverDStagedCSDKHeaderTests NeverDStagedCSDKHeadersReady)
  add_dependencies(NeverDUnitTests NeverDStagedCSDKHeaderTests)

  add_test(
    NAME NeverDStagedCSDKHeaderTests
    COMMAND NeverDStagedCSDKHeaderTests
  )
  set_tests_properties(NeverDStagedCSDKHeaderTests PROPERTIES
    LABELS NeverDStagedCSDKHeaderTests
    TIMEOUT 30
  )

  add_test(
    NAME NeverDTranslationPythonIntegration
    COMMAND "${CMAKE_COMMAND}" -E env
            "PYTHONPATH=${CMAKE_SOURCE_DIR}/pluginsdk/python"
            "NEVERD_TEST_LIBNEVERD=$<TARGET_FILE:neverd_shared>"
            "${Python3_EXECUTABLE}" -m unittest discover
            -s "${CMAKE_SOURCE_DIR}/pluginsdk/python/tests"
            -p "test_translation_integration.py" -v
  )
  set_tests_properties(NeverDTranslationPythonIntegration PROPERTIES
    LABELS "NeverDTranslationPythonIntegration"
  )
endif()

add_neverd_unittest(NeverDX87PortableExecutionTests
  x86/X87PortableExecutionTests.cpp
  x86/X87PortableRuntimeCHeader.c

  LINK_COMPONENTS
  Translate

  LINK_LIBS
  neverd_x87_runtime
)
set_target_properties(NeverDX87PortableExecutionTests PROPERTIES
  C_STANDARD 11
  C_STANDARD_REQUIRED YES
  C_EXTENSIONS NO)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  set_source_files_properties(x86/X87PortableRuntimeCHeader.c PROPERTIES
    COMPILE_OPTIONS "-fshort-enums")
endif()

add_neverd_unittest(NeverDX87PortablePreparationTests
  x86/X87PortablePreparationTests.cpp

  LINK_COMPONENTS
  Pipeline
  BackendLLVM
  BackendC
  IRMed
)

add_neverd_unittest(NeverDX87PortableEmissionTests
  x86/X87PortableEmissionTests.cpp

  LINK_COMPONENTS
  Pipeline
  BackendLLVM
  BackendC
  IRMed
)

add_neverd_unittest(NeverDX87PortableGeneratedTests
  x86/X87PortableGeneratedTests.cpp

  LINK_COMPONENTS
  Pipeline
  BackendLLVM
  BackendC
  IRMed
  Translate

  LINK_LIBS
  neverd_x87_runtime
)
target_compile_definitions(NeverDX87PortableGeneratedTests PRIVATE
  NEVERD_X87_RUNTIME_PATH="$<TARGET_FILE:neverd_x87_runtime>")
if(NEVERD_TEST_CLANG_EXECUTABLE)
  target_compile_definitions(NeverDX87PortableGeneratedTests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
endif()

add_neverd_unittest(NeverDX87TranslationRuntimeTests
  x86/RuntimeX87GuestStateTests.cpp
  x86/RuntimeX87HelpersTests.cpp

  LINK_COMPONENTS
  Translate
)

add_neverd_unittest(NeverDX87TranslationTests
  x86/X87TranslationTests.cpp
  x86/X87TranslationFrozenTests.cpp
  x86/X87TranslationResetTests.cpp

  LINK_COMPONENTS
  Translate
)

add_executable(NeverDX87PortableBenchmark x86/X87PortableBenchmark.cpp)
target_link_libraries(NeverDX87PortableBenchmark PRIVATE NeverDTranslate neverd_x87_runtime)
set_target_properties(NeverDX87PortableBenchmark PROPERTIES FOLDER "NeverD/Tests")


# Extra measurements for the native KVM diagnostic branch only. Each
# invocation executes exactly one unmodified GoogleTest method.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_custom_target(NeverDPagedOracleReplay)
  add_dependencies(NeverDPagedOracleReplay NeverDX64PagedExecutionTests NeverDX86PagingTests)
  function(neverd_measure_paged_oracle name owner method)
    add_test(NAME "${name}" COMMAND "${owner}" "--gtest_filter=${method}"
      --gtest_also_run_disabled_tests)
    set_tests_properties("${name}" PROPERTIES
      LABELS NeverDPagedOracleReplay
      SKIP_REGULAR_EXPRESSION [==[\[  SKIPPED \]]==]
      ENVIRONMENT "NEVERD_SIGNATURE_CACHE=off" TIMEOUT 120)
    if(name MATCHES "Pinned")
      set_tests_properties("${name}" PROPERTIES PROCESSOR_AFFINITY TRUE)
    endif()
    if(name MATCHES "Alone")
      set_tests_properties("${name}" PROPERTIES RUN_SERIAL TRUE)
    endif()
  endfunction()
  foreach(trial RANGE 1 6)
    foreach(mode IN ITEMS Mixed MixedPinned Alone AlonePinned)
      set(group "PagedOracle.${mode}.${trial}")
      neverd_measure_paged_oracle("${group}.Long" NeverDX64PagedExecutionTests
        X64PagedDebugRegisterTest.OriginalRegistersPrefixesAndFaultPriority)
      foreach(index IN ITEMS 0 1)
        neverd_measure_paged_oracle("${group}.Legacy${index}" NeverDX86PagingTests
          "LegacyDebugRegister/X86LegacyDebugRegisterNativeTest.OriginalGeneralDetectAndPriority/${index}")
        neverd_measure_paged_oracle("${group}.Width${index}" NeverDX86PagingTests
          "LegacyDebugRegister/X86LegacyDebugRegisterNativeTest.OriginalRegisterWidthsAndAliases/${index}")
      endforeach()
      foreach(index IN ITEMS 0 1 2 3)
        neverd_measure_paged_oracle("${group}.Pages${index}" NeverDX86PagingTests
          "PagingModes/X86PagingNativeTest.OriginalInstructionsMatchPagingFaultsAndCommit/${index}")
      endforeach()
    endforeach()
  endforeach()
endif()
