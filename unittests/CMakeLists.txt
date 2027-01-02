cmake_minimum_required(VERSION 3.20)

include(FetchContent)
FetchContent_Declare(
  googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG        v1.17.0
  FIND_PACKAGE_ARGS NAMES GTest
)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)
include("${CMAKE_CURRENT_LIST_DIR}/../cmake/NeverDGoogleTest.cmake")
neverd_configure_googletest()

enable_testing()
include(GoogleTest)

add_subdirectory(allocator)

# Cross-target compiler fixtures require Clang's driver and GNU inline-assembly
# syntax.  Detect it once for the complete test tree; do not silently treat the
# configured C compiler as equivalent (notably cl.exe and GCC-only installs).
set(_neverd_bundled_test_clang
    "${LLVM_TOOLS_BINARY_DIR}/clang${CMAKE_EXECUTABLE_SUFFIX}")
if(EXISTS "${_neverd_bundled_test_clang}")
  get_filename_component(NEVERD_TEST_CLANG_EXECUTABLE
    "${_neverd_bundled_test_clang}" ABSOLUTE)
else()
  find_program(_neverd_host_test_clang NAMES clang)
  if(_neverd_host_test_clang)
    get_filename_component(NEVERD_TEST_CLANG_EXECUTABLE
      "${_neverd_host_test_clang}" ABSOLUTE)
  else()
    set(NEVERD_TEST_CLANG_EXECUTABLE "")
  endif()
endif()

set(NEVERD_IR_TEST_CLANG_EXECUTABLE "" CACHE FILEPATH
  "Clang driver for tests that compile the linked LLVM's textual IR")
if(NOT NEVERD_IR_TEST_CLANG_EXECUTABLE)
  set(NEVERD_IR_TEST_CLANG_EXECUTABLE "${NEVERD_TEST_CLANG_EXECUTABLE}")
elseif(NOT EXISTS "${NEVERD_IR_TEST_CLANG_EXECUTABLE}")
  message(FATAL_ERROR "IR fixture Clang does not exist: ${NEVERD_IR_TEST_CLANG_EXECUTABLE}")
endif()

# Host runtime and syntax fixtures target the configured host and are compatible
# with GNU-style GCC/Clang C drivers.  Prefer the detected `clang` executable
# even when CMake itself uses cl.exe (the supported Windows CI setup), then
# fall back only to a configured GNU-style C driver.  Never pass cl.exe or
# clang-cl their GNU assembly or command-line options.
if(NEVERD_TEST_CLANG_EXECUTABLE)
  set(NEVERD_HOST_RUNTIME_FIXTURE_COMPILER_EXECUTABLE
    "${NEVERD_TEST_CLANG_EXECUTABLE}")
elseif(CMAKE_C_COMPILER_ID STREQUAL "GNU" OR
       CMAKE_C_COMPILER_ID STREQUAL "AppleClang" OR
       (CMAKE_C_COMPILER_ID STREQUAL "Clang" AND
        NOT MSVC AND
        NOT (CMAKE_C_SIMULATE_ID STREQUAL "MSVC") AND
        (NOT DEFINED CMAKE_C_COMPILER_FRONTEND_VARIANT OR
         CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "GNU")))
  get_filename_component(NEVERD_HOST_RUNTIME_FIXTURE_COMPILER_EXECUTABLE
    "${CMAKE_C_COMPILER}" ABSOLUTE)
else()
  set(NEVERD_HOST_RUNTIME_FIXTURE_COMPILER_EXECUTABLE "")
endif()

add_subdirectory(patch)

add_neverd_unittest(NeverDTestProcessTests
  TestProcessTests.cpp
)

add_neverd_unittest(NeverDLLVMTargetInitializationTests
  LLVMTargetInitializationTests.cpp
  LINK_COMPONENTS Support
)
target_include_directories(NeverDLLVMTargetInitializationTests PRIVATE
  "${NEVERD_LLVM_TARGET_INCLUDE_DIR}")

add_neverd_unittest(NeverDCloneModuleTests
  CloneModuleTests.cpp
  LINK_COMPONENTS Support
)

if(TARGET NeverDProjectDatabase)
  add_neverd_unittest(NeverDProjectDatabaseTests
    ProjectDatabaseTests.cpp
    LINK_LIBS NeverDProjectDatabase neverd_project_sqlite ZLIB::ZLIB LLVMSupport)
  target_include_directories(NeverDProjectDatabaseTests PRIVATE ${LLVM_INCLUDE_DIRS})
endif()

add_neverd_unittest(NeverDUpdateTests
  UpdateTests.cpp
  LINK_LIBS NeverDUpdate
)
target_include_directories(NeverDUpdateTests PRIVATE
  "${CMAKE_SOURCE_DIR}/include")

add_neverd_unittest(NeverDSupportThreadTests
  SupportThreadTests.cpp
  LINK_LIBS neverd_task_scheduler
)
target_include_directories(NeverDSupportThreadTests PRIVATE
  "${CMAKE_SOURCE_DIR}/include")

add_neverd_unittest(NeverDSupportSharedValueTests
  SupportSharedValueTests.cpp
)
target_include_directories(NeverDSupportSharedValueTests PRIVATE
  "${CMAKE_SOURCE_DIR}/include")

add_neverd_unittest(NeverDSupportWideIntegerTests
  SupportWideIntegerTests.cpp
)
target_include_directories(NeverDSupportWideIntegerTests PRIVATE
  "${CMAKE_SOURCE_DIR}/include")

add_neverd_unittest(NeverDModelArtifactTests
  model/ModelArtifactTests.cpp
  LINK_COMPONENTS Model)

add_neverd_unittest(NeverDJVMRecoveryTests
  jvm/JVMRecoveryTests.cpp
  LINK_COMPONENTS JVMRecovery
)
target_compile_definitions(NeverDJVMRecoveryTests PRIVATE
  JVM_ARTIFACT_MANIFEST="${CMAKE_CURRENT_SOURCE_DIR}/jvm/fixtures/classes.json")

add_neverd_unittest(NeverDPythonRecoveryTests
  python/PythonRecoveryTests.cpp
  LINK_COMPONENTS PythonRecovery
)
target_compile_definitions(NeverDPythonRecoveryTests PRIVATE
  PYTHON_ARTIFACT_MANIFEST="${CMAKE_CURRENT_SOURCE_DIR}/python/fixtures/artifacts.json")

add_neverd_unittest(NeverDLuaRecoveryTests
  lua/LuaRecoveryTests.cpp
  LINK_COMPONENTS LuaRecovery
)
target_compile_definitions(NeverDLuaRecoveryTests PRIVATE
  LUA_DUMP_MANIFEST="${CMAKE_CURRENT_SOURCE_DIR}/lua/fixtures/dumps.json"
  LUA_RELEASE_MANIFEST="${CMAKE_CURRENT_SOURCE_DIR}/lua/fixtures/releases.json")

add_subdirectory(acceleration)
add_subdirectory(digest)
add_subdirectory(fast)

add_neverd_unittest(NeverDExportTableTests
  ExportTableTests.cpp
  "${CMAKE_SOURCE_DIR}/tools/neverd/ExportTable.cpp"
  LINK_LIBS neverd_tool_json LLVMSupport
)
target_include_directories(NeverDExportTableTests PRIVATE
  "${CMAKE_SOURCE_DIR}/tools/neverd" ${LLVM_INCLUDE_DIRS})

add_neverd_unittest(NeverDLowUndefinedDigestTests
  LowUndefinedDigestTests.cpp
  LINK_COMPONENTS IRLowValidation IR
)

add_neverd_unittest(NeverDInstructionRelocationsTests
  InstructionRelocationsTests.cpp
  LINK_COMPONENTS Decode Loader
)

add_neverd_unittest(NeverDStringScanTests
  StringScanTests.cpp
  LINK_COMPONENTS Support
)

add_neverd_unittest(NeverDAppleCompressionTests
  AppleCompressionTests.cpp
  LINK_COMPONENTS Compression
)

add_neverd_unittest(NeverDInflateTests
  InflateTests.cpp
  LINK_COMPONENTS Compression
  LINK_LIBS ZLIB::ZLIB
)

add_neverd_unittest(NeverDRemoteDebugTests
  RemoteDebugTests.cpp
  LINK_COMPONENTS RemoteDebug
)

add_neverd_unittest(NeverDInstructionPatternTests
  InstructionPatternTests.cpp
  LINK_COMPONENTS Decode IRLow Support
)

add_neverd_unittest(NeverDSupportHostMemoryTests
  SupportHostMemoryTests.cpp
  LINK_COMPONENTS Support
)

add_neverd_unittest(NeverDSupportSHA512Tests
  SupportSHA512Tests.cpp
  LINK_COMPONENTS Digest
)

add_neverd_unittest(NeverDTextEncodingTests
  TextEncodingTests.cpp
  LINK_COMPONENTS Support
)

add_neverd_unittest(NeverDCaseListTests
  CaseListTests.cpp
)
target_include_directories(NeverDCaseListTests PRIVATE
  "${CMAKE_SOURCE_DIR}/include")

add_neverd_unittest(NeverDGraphCyclesTests
  GraphCyclesTests.cpp
)
target_include_directories(NeverDGraphCyclesTests PRIVATE
  "${CMAKE_SOURCE_DIR}/include")

add_neverd_unittest(NeverDBinaryDiffTests
  BinaryDiffTests.cpp
  BinaryDiffCallAlignmentTests.cpp
  BinaryDiffLineageTests.cpp
  BinaryDiffDataFlowTests.cpp
  BinaryDiffArgumentAccessTests.cpp
  BinaryDiffLLVMDataFlowTests.cpp
  BinaryDiffParameterViewTests.cpp
  BinaryDiffProgressTests.cpp
  BinaryDiffBranchProgressTests.cpp
  BinaryDiffModularProgressTests.cpp
  BinaryDiffInvariantBoundProgressTests.cpp
  BinaryDiffParameterBoundProgressTests.cpp
  BinaryDiffFlowBindingTests.cpp
  BinaryDiffFlowRegionsTests.cpp
  BinaryDiffFlowFragmentsTests.cpp
  BinaryDiffImpactTests.cpp
  BinaryDiffCallEffectTests.cpp
  BinaryDiffObservationTests.cpp
  BinaryDiffReviewTests.cpp
  BinaryDiffScalarValidationTests.cpp
  BinaryDiffSourceAlignmentTests.cpp
  LINK_COMPONENTS Diff
  LINK_LIBS LLVMAsmParser
)
add_neverd_unittest(NeverDBinaryDiffFlowPipelineTests
  BinaryDiffDataFlowPipelineTests.cpp
  LINK_COMPONENTS Diff Pipeline
)

add_neverd_unittest(NeverDSourceVariableFlowTests
  SourceVariableFlowTests.cpp
  LINK_COMPONENTS IR
)
add_neverd_unittest(NeverDSourceStackFrameTests
  SourceStackFrameTests.cpp
  LINK_COMPONENTS IR
)
add_neverd_unittest(NeverDRegisterFlowTests
  RegisterFlowTests.cpp
  LINK_COMPONENTS IR
)
add_neverd_unittest(NeverDSourceCallABITests
  SourceCallABITests.cpp
  lift/mips/MIPSRecordABITests.cpp
  LINK_COMPONENTS IR
)
add_neverd_unittest(NeverDHighVariableEditsTests
  HighVariableEditsTests.cpp
  LINK_COMPONENTS IRHigh
)
add_neverd_unittest(NeverDLLVMVariableEditsTests
  LLVMVariableEditsTests.cpp
  LINK_COMPONENTS BackendC
)

add_neverd_unittest(NeverDPipelineOutcomeTests
  PipelineOutcomeTests.cpp
  CalleeSignatureMemoTests.cpp
  PipelineSourceStackAccessesTests.cpp
  LINK_COMPONENTS Pipeline BackendC
)
add_neverd_unittest(NeverDAnalysisRecoveryTests
  AnalysisRecoveryTests.cpp
  LINK_COMPONENTS Pipeline BackendLLVM
)
target_include_directories(NeverDPipelineOutcomeTests PRIVATE
  "${CMAKE_SOURCE_DIR}/lib/pipeline")

add_neverd_unittest(NeverDFunctionAdmissionTests
  FunctionAdmissionTests.cpp
  LINK_COMPONENTS Pipeline
)

# These fixtures require externally supplied, natively verified MSVC images.
# Keep their optional input separate from the mandatory portable pipeline owner.
add_neverd_unittest(NeverDNativeFinallyInputTests
  NativeFinallyInputTests.cpp
  NativeFinallyReentryInputTests.cpp
  LINK_COMPONENTS Pipeline
)

add_neverd_unittest(NeverDSourceDialectTests
  backend/SourceDialectTests.cpp
  LINK_COMPONENTS BackendC Types
)

add_neverd_unittest(NeverDSourcePatchLayoutTests
  SourcePatchLayoutTests.cpp
  LINK_COMPONENTS CodeGen
)
add_neverd_unittest(NeverDCodegenDiagnosticTests
  backend/CodegenDiagnosticTests.cpp
  LINK_COMPONENTS CodeGen
)
add_neverd_unittest(NeverDMIPSObjectTests
  backend/MIPSObjectCapabilityTests.cpp
  LINK_COMPONENTS CodeGen
)
if(TARGET LLVMMipsCodeGen)
  target_sources(NeverDMIPSObjectTests PRIVATE backend/MIPSObjectTests.cpp)
endif()
add_neverd_unittest(NeverDItaniumHandlerTests
  lift/eh/ItaniumHandlerBodiesTests.cpp
  LINK_COMPONENTS BackendC Types
)
add_neverd_unittest(NeverDSourceAnchorTests
  lift/core/HighIRSourceMapTests.cpp
  lift/core/CSourceAnchorTests.cpp
  lift/core/CSourceDefinitionTests.cpp
  LINK_COMPONENTS Pipeline BackendC
)
target_include_directories(NeverDSourceDialectTests PRIVATE
  "${CMAKE_SOURCE_DIR}/lib/backend/c"
  "${CMAKE_SOURCE_DIR}/lib/backend/c/dialect")
target_compile_definitions(NeverDSourceDialectTests PRIVATE
  NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")

# SessionImpl calls these private owners even when a query has no local types.
# Compile the real implementations into the white-box test, keeping the shared
# SDK's C++ implementation details outside its public ABI.
add_neverd_unittest(NeverDSessionLLVMTests
  SessionLLVMTests.cpp
  "${CMAKE_SOURCE_DIR}/lib/sdk/capi/AnalystStackObjects.cpp"
  "${CMAKE_SOURCE_DIR}/lib/sdk/capi/LocalTypesDebugContext.cpp"
  "${CMAKE_SOURCE_DIR}/lib/sdk/capi/NeverDCAPILocalTypes.cpp"
  "${CMAKE_SOURCE_DIR}/lib/sdk/capi/NeverDCAPISigs.cpp"
  "${CMAKE_SOURCE_DIR}/lib/sdk/capi/ProgramMain.cpp"
  "${CMAKE_SOURCE_DIR}/lib/sdk/capi/SessionMsvcSource.cpp"
  "${CMAKE_SOURCE_DIR}/lib/sdk/capi/SessionSidecar.cpp"
  LINK_COMPONENTS Pipeline Types
  LINK_LIBS neverd-plugin-runtime-test-support
)
target_include_directories(NeverDSessionLLVMTests PRIVATE
  "${CMAKE_SOURCE_DIR}/lib/sdk/capi")
target_compile_definitions(NeverDSessionLLVMTests PRIVATE NEVERD_EXPORTS)

# The focused local types context tests also stay private; the public Session
# tests continue to call the shared engine through its exported SDK boundary.
add_neverd_unittest(NeverDLocalTypesDebugContextTests
  LocalTypesDebugContextTests.cpp
  "${CMAKE_SOURCE_DIR}/lib/sdk/capi/LocalTypesDebugContext.cpp"
  "${CMAKE_SOURCE_DIR}/lib/ir/NdTypes.cpp"
  LINK_COMPONENTS IR Types Loader BackendC
)
target_include_directories(NeverDLocalTypesDebugContextTests PRIVATE
  "${CMAKE_SOURCE_DIR}/lib/sdk/capi")

if(TARGET neverd AND Python3_EXECUTABLE)
  add_test(NAME NeverDArm64LinuxTraceCalls
    COMMAND "${Python3_EXECUTABLE}" -B -m scripts.tests.test_arm64_linux_tracepoints
      --neverd $<TARGET_FILE:neverd> --btf
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
  set_tests_properties(NeverDArm64LinuxTraceCalls PROPERTIES
    TIMEOUT 120 LABELS "NeverDArm64LinuxAlternatives")
  if(NEVERD_ANDROID12_GKI_ABI)
    set(_neverd_gki_test_options)
    if(NEVERD_ANDROID12_GKI_BUILD)
      list(APPEND _neverd_gki_test_options --build "${NEVERD_ANDROID12_GKI_BUILD}")
    endif()
    add_test(NAME NeverDArm64LinuxGKI
      COMMAND "${Python3_EXECUTABLE}" -B -m scripts.tests.test_arm64_linux_gki
        --neverd $<TARGET_FILE:neverd> --abi "${NEVERD_ANDROID12_GKI_ABI}"
        ${_neverd_gki_test_options}
      WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(NeverDArm64LinuxGKI PROPERTIES
      TIMEOUT 120 SKIP_RETURN_CODE 77 LABELS "NeverDArm64LinuxAlternatives")
  endif()
  if(NEVERD_ANDROID12_GKI_BUILD)
    add_test(NAME NeverDArm64LinuxTracepoints
      COMMAND "${Python3_EXECUTABLE}" -B -m scripts.tests.test_arm64_linux_tracepoints
        --neverd $<TARGET_FILE:neverd> --build "${NEVERD_ANDROID12_GKI_BUILD}"
      WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    set_tests_properties(NeverDArm64LinuxTracepoints PROPERTIES
      TIMEOUT 180 SKIP_RETURN_CODE 77 LABELS "NeverDArm64LinuxAlternatives")
  endif()
  add_test(NAME NeverDArm64LinuxAddresses
    COMMAND "${Python3_EXECUTABLE}" -B
      "${CMAKE_SOURCE_DIR}/scripts/tests/test_arm64_linux_addresses.py"
      --neverd $<TARGET_FILE:neverd>)
  set_tests_properties(NeverDArm64LinuxAddresses PROPERTIES
    LABELS "NeverDArm64LinuxAddresses")
  foreach(group IN ITEMS Alternatives PatchTargets Calls CallState Idle Kallsyms KernelABIs)
    add_test(NAME NeverDArm64Linux${group}
      COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_SOURCE_DIR}/scripts/tests/test_arm64_linux_alternatives.py"
        --neverd $<TARGET_FILE:neverd> --group ${group})
    set_tests_properties(NeverDArm64Linux${group} PROPERTIES
      TIMEOUT 120 LABELS "NeverDArm64LinuxAlternatives")
  endforeach()
  function(neverd_arm64_linux_test group fixture)
    add_test(NAME NeverDArm64Linux${group}
      COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_SOURCE_DIR}/scripts/tests/test_arm64_linux_${fixture}.py"
        ${ARGN} $<TARGET_FILE:neverd>)
    set_tests_properties(NeverDArm64Linux${group} PROPERTIES
      TIMEOUT 120 LABELS "NeverDArm64LinuxAlternatives")
  endfunction()
  neverd_arm64_linux_test(Ranges ranges --neverd)
  neverd_arm64_linux_test(KVM kvm --neverd)
  neverd_arm64_linux_test(EL1Vectors el1_vectors)
  neverd_arm64_linux_test(HypInit hyp_init)
  neverd_arm64_linux_test(EFIHandoff efi)
  add_test(NAME NeverDAArch64ShadowCallStack
    COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_SOURCE_DIR}/scripts/tests/test_arm64_shadow_call_stack.py"
      --neverd $<TARGET_FILE:neverd>)
  set_tests_properties(NeverDAArch64ShadowCallStack PROPERTIES
    TIMEOUT 120 LABELS "NeverDAArch64ShadowCallStack")
  add_test(NAME NeverDAArch64SourceRegions
    COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_SOURCE_DIR}/scripts/tests/test_arm64_source_regions.py"
      --neverd $<TARGET_FILE:neverd>)
  set_tests_properties(NeverDAArch64SourceRegions PROPERTIES
    TIMEOUT 120 LABELS "NeverDAArch64SourceRegions")
  add_test(NAME NeverDFunctionListingCLI
    COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_SOURCE_DIR}/scripts/tests/test_function_listing_cli.py"
      --neverd $<TARGET_FILE:neverd>)
  set_tests_properties(NeverDFunctionListingCLI PROPERTIES
    TIMEOUT 120 LABELS "NeverDFunctionListingCLI")
  if(NEVERD_TEST_CLANG_EXECUTABLE)
    add_test(NAME NeverDDataPtrScanCLI
      COMMAND "${CMAKE_COMMAND}" -E env
        "NEVERD_TEST_CLI=$<TARGET_FILE:neverd>"
        "NEVERD_TEST_CLANG=${NEVERD_TEST_CLANG_EXECUTABLE}"
        "NEVERD_TEST_LIBNEVERD=$<TARGET_FILE:neverd_shared>"
        "${Python3_EXECUTABLE}" -m unittest scripts.tests.test_data_ptr_scan_cli -v)
    set_tests_properties(NeverDDataPtrScanCLI PROPERTIES
      TIMEOUT 120 LABELS "NeverDDataPtrScanCLI" WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    add_test(NAME NeverDDataPtrScanProfiles
      COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_SOURCE_DIR}/scripts/tests/test_data_ptr_scan_profiles.py"
        --neverd $<TARGET_FILE:neverd> --clang "${NEVERD_TEST_CLANG_EXECUTABLE}")
    set_tests_properties(NeverDDataPtrScanProfiles PROPERTIES
      TIMEOUT 180 LABELS "NeverDDataPtrScanProfiles")
  endif()
endif()

if(TARGET neverd_shared)
  if(Python3_EXECUTABLE)
    set(_neverd_project_input_worker_args)
    if(TARGET neverd-worker)
      list(APPEND _neverd_project_input_worker_args --worker $<TARGET_FILE:neverd-worker>)
    endif()
    add_test(NAME NeverDBinaryDiffProjectInputs
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/diff/project_inputs_test.py"
        --neverd $<TARGET_FILE:neverd> --library $<TARGET_FILE:neverd_shared>
        ${_neverd_project_input_worker_args})
    set_tests_properties(NeverDBinaryDiffProjectInputs PROPERTIES
      TIMEOUT 120 LABELS "NeverDBinaryDiff")
  endif()
  add_neverd_unittest(NeverDSourcePatchDynCodeTests
    SourcePatchDynCodeTests.cpp
    LINK_COMPONENTS CodeGen
  )
  set(NEVERD_SOURCE_PATCH_TEST_CLANG_EXECUTABLE
    "${NEVERD_TEST_CLANG_EXECUTABLE}" CACHE FILEPATH
    "Clang executable for the source-patch LLVM IR compatibility profile")
  add_neverd_unittest(NeverDSourcePatchTests
    SourcePatchCAPITests.cpp
    SourcePatchArm64eTests.cpp
    SourcePatchObjectTests.cpp
    SourcePatchExceptionTests.cpp
    SourcePatchPETests.cpp
    LINK_LIBS neverd_shared LLVMSupport LLVMObject
  )
  target_include_directories(NeverDSourcePatchTests PRIVATE
    ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})
  target_compile_definitions(NeverDSourcePatchTests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_SOURCE_PATCH_TEST_CLANG_EXECUTABLE}"
    NEVERD_TEST_CLI="$<TARGET_FILE:neverd>")
  add_dependencies(NeverDSourcePatchTests neverd)
  add_neverd_unittest(NeverDObjCRuntimeSourceTests
    ObjCRuntimeSourceTests.cpp
    LINK_LIBS neverd_shared LLVMSupport
  )
  target_include_directories(NeverDObjCRuntimeSourceTests PRIVATE
    ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})
  target_compile_definitions(NeverDObjCRuntimeSourceTests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}"
    NEVERD_MOBILE_FIXTURE_DIR="${CMAKE_SOURCE_DIR}/scripts/tests/fixtures/mobile")
  set_property(DIRECTORY APPEND PROPERTY TEST_INCLUDE_FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/ObjCRuntimeTestProperties.cmake")
  if(Python3_EXECUTABLE)
    add_test(NAME NeverDExportedDisasmCLI
      COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/exported_disasm_cli_test.py"
        --neverd $<TARGET_FILE:neverd>)
    set_tests_properties(NeverDExportedDisasmCLI PROPERTIES
      TIMEOUT 60 LABELS "NeverDExportedDisasmCLI")
  endif()
  if(Python3_EXECUTABLE AND NEVERD_TEST_CLANG_EXECUTABLE)
    add_test(NAME NeverDCalleeSourceCLI
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/callee_source_cli_test.py"
        --neverd $<TARGET_FILE:neverd>
        --compiler "${NEVERD_TEST_CLANG_EXECUTABLE}")
    set_tests_properties(NeverDCalleeSourceCLI PROPERTIES
      TIMEOUT 180 LABELS "NeverDCalleeSourceCLI")
    if(APPLE)
      set(_neverd_arm64e_call_fixture "${CMAKE_CURRENT_SOURCE_DIR}/Arm64eSourceCallFixtures.def")
      set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${_neverd_arm64e_call_fixture}")
      file(READ "${_neverd_arm64e_call_fixture}" _neverd_arm64e_calls)
      string(JSON _neverd_arm64e_call_count LENGTH "${_neverd_arm64e_calls}" cases)
      string(JSON _neverd_arm64e_call_prefix GET "${_neverd_arm64e_calls}" selection test_prefix)
      string(JSON _neverd_arm64e_call_option GET "${_neverd_arm64e_calls}" selection case_option)
      string(JSON _neverd_arm64e_call_timeout GET "${_neverd_arm64e_calls}" selection timeout_seconds)
      math(EXPR _neverd_arm64e_call_last "${_neverd_arm64e_call_count} - 1")
      foreach(_neverd_arm64e_call_index RANGE 0 ${_neverd_arm64e_call_last})
        string(JSON _neverd_arm64e_call_name GET "${_neverd_arm64e_calls}"
          cases ${_neverd_arm64e_call_index} name)
        set(_neverd_arm64e_call_test "${_neverd_arm64e_call_prefix}.${_neverd_arm64e_call_name}")
        add_test(NAME "${_neverd_arm64e_call_test}"
          COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/arm64e_source_calls_test.py"
            --library $<TARGET_FILE:neverd_shared>
            --compiler "${NEVERD_TEST_CLANG_EXECUTABLE}"
            "${_neverd_arm64e_call_option}" "${_neverd_arm64e_call_name}"
            --artifacts "${CMAKE_CURRENT_BINARY_DIR}/arm64e-source-call-sdk/${_neverd_arm64e_call_name}")
        set_tests_properties("${_neverd_arm64e_call_test}" PROPERTIES
          TIMEOUT "${_neverd_arm64e_call_timeout}"
          LABELS "NeverDSourceCallABI;${_neverd_arm64e_call_prefix}")
      endforeach()
    endif()
    add_test(NAME NeverDBinaryDiffCLI
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/diff/cli_test.py"
        --neverd $<TARGET_FILE:neverd> --library $<TARGET_FILE:neverd_shared>
        --compiler "${NEVERD_TEST_CLANG_EXECUTABLE}"
        --fixture "${CMAKE_CURRENT_SOURCE_DIR}/diff/patch_fixture.c")
    set_tests_properties(NeverDBinaryDiffCLI PROPERTIES
      TIMEOUT 120 LABELS "NeverDBinaryDiff")
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
      set(_neverd_diff_effect_worker)
      if(TARGET neverd-worker)
        list(APPEND _neverd_diff_effect_worker --worker $<TARGET_FILE:neverd-worker>)
      endif()
      add_test(NAME NeverDBinaryDiffCallEffects
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/diff/call_effects_test.py"
          --neverd $<TARGET_FILE:neverd> --library $<TARGET_FILE:neverd_shared>
          --compiler "${NEVERD_TEST_CLANG_EXECUTABLE}" ${_neverd_diff_effect_worker})
      set_tests_properties(NeverDBinaryDiffCallEffects PROPERTIES
        TIMEOUT 120 LABELS "NeverDBinaryDiff")
      add_test(NAME NeverDBinaryDiffScalarValidation
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/diff/scalar_validation_test.py"
          --neverd $<TARGET_FILE:neverd> --library $<TARGET_FILE:neverd_shared>
          --compiler "${NEVERD_TEST_CLANG_EXECUTABLE}" ${_neverd_diff_effect_worker})
      set_tests_properties(NeverDBinaryDiffScalarValidation PROPERTIES
        TIMEOUT 120 LABELS "NeverDBinaryDiff")
    endif()
    find_program(NEVERD_DIFF_TEST_GCC NAMES x86_64-linux-gnu-gcc gcc)
    set(NEVERD_DIFF_GCC_ARGS)
    if(NEVERD_DIFF_TEST_GCC)
      list(APPEND NEVERD_DIFF_GCC_ARGS --gcc "${NEVERD_DIFF_TEST_GCC}")
    endif()
    add_test(NAME NeverDBinaryDiffCompilerRegions
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/diff/compiler_regions_test.py"
        --neverd $<TARGET_FILE:neverd> --clang "${NEVERD_TEST_CLANG_EXECUTABLE}"
        ${NEVERD_DIFF_GCC_ARGS}
        --fixture "${CMAKE_CURRENT_SOURCE_DIR}/diff/compiler_regions_fixture.c"
        --artifacts "${CMAKE_CURRENT_BINARY_DIR}/bindiff-compiler-regions")
    set_tests_properties(NeverDBinaryDiffCompilerRegions PROPERTIES
      TIMEOUT 300 LABELS "NeverDBinaryDiff")
  endif()
  add_neverd_unittest(NeverDBinaryDiffSDKTests
    BinaryDiffSDKTests.cpp
    LINK_LIBS neverd_shared LLVMSupport
  )
  target_include_directories(NeverDBinaryDiffSDKTests PRIVATE
    "${CMAKE_SOURCE_DIR}/include" ${LLVM_INCLUDE_DIRS})
  add_neverd_unittest(NeverDBinaryDiffLineageSDKTests
    BinaryDiffLineageSDKTests.cpp
    LINK_LIBS neverd_shared LLVMSupport
  )
  target_include_directories(NeverDBinaryDiffLineageSDKTests PRIVATE
    "${CMAKE_SOURCE_DIR}/include" ${LLVM_INCLUDE_DIRS})
  add_neverd_unittest(NeverDDyldCacheCAPITests
    DyldCacheCAPITests.cpp
    LINK_LIBS neverd_shared LLVMSupport
  )
  target_include_directories(NeverDDyldCacheCAPITests PRIVATE
    "${CMAKE_SOURCE_DIR}/include" ${LLVM_INCLUDE_DIRS})
  add_neverd_unittest(NeverDSessionCAPITests
    SessionCAPITests.cpp
    SessionFastPrototypeTests.cpp
    SessionHybridTests.cpp
    TypeConversionCAPITests.cpp
    LINK_LIBS neverd_shared
  )
  target_compile_definitions(NeverDSessionCAPITests PRIVATE
    NEVERD_BINARY_CORPUS_ROOT="${NEVERD_BINARY_CORPUS_ROOT}")
  if(NEVERD_TEST_CLANG_EXECUTABLE)
    target_compile_definitions(NeverDSessionCAPITests PRIVATE
      NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
  endif()
  add_neverd_unittest(NeverDSessionEmbeddedObjectTests
    SessionEmbeddedObjectTests.cpp
    LINK_LIBS neverd_shared LLVMSupport
  )
  target_include_directories(NeverDSessionEmbeddedObjectTests PRIVATE
    "${CMAKE_SOURCE_DIR}/include" ${LLVM_INCLUDE_DIRS})
  # As for shared-backed tools, macOS must resolve LLVM from the SDK alone.
  # The Types archive brings a second LLVM transitively; dyld can then coalesce
  # pass-manager methods without their AnalysisKeys and crash SDK optimization.
  # Other platforms retain the archive for their different export boundaries.
  if(NOT APPLE)
    target_link_libraries(NeverDSessionCAPITests PRIVATE NeverDTypes)
  endif()
  add_neverd_unittest(NeverDSessionSignatureProfileTests
    SessionSignatureProfileTests.cpp
    LINK_LIBS neverd_shared LLVMSupport
  )
  target_include_directories(NeverDSessionSignatureProfileTests PRIVATE
    "${CMAKE_SOURCE_DIR}/include" ${LLVM_INCLUDE_DIRS})
  add_neverd_unittest(NeverDUnwindFrameCAPITests
    UnwindFrameCAPITests.cpp
    LINK_LIBS neverd_shared LLVMSupport
  )
  target_include_directories(NeverDUnwindFrameCAPITests PRIVATE
    "${CMAKE_SOURCE_DIR}/include" ${LLVM_INCLUDE_DIRS})
  if(TARGET neverd)
    add_neverd_unittest(NeverDUnwindFrameCLITests
      UnwindFrameCLITests.cpp
      LINK_LIBS neverd_shared LLVMSupport
    )
    target_include_directories(NeverDUnwindFrameCLITests PRIVATE
      "${CMAKE_SOURCE_DIR}/include" ${LLVM_INCLUDE_DIRS})
    target_compile_definitions(NeverDUnwindFrameCLITests PRIVATE
      NEVERD_TEST_CLI="$<TARGET_FILE:neverd>")
    add_dependencies(NeverDUnwindFrameCLITests neverd)
  endif()
  if(APPLE AND Python3_EXECUTABLE AND TARGET neverd AND TARGET neverd-worker)
    # This public-consumer check uses only already-built tools and shared C ABI.
    # Test budgets live beside its independent fixture expectations.
    set(_neverd_linked_query_def
      "${CMAKE_CURRENT_SOURCE_DIR}/lift/language/LinkedUnwindQueryFixtures.def")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
      "${_neverd_linked_query_def}")
    file(STRINGS "${_neverd_linked_query_def}" _neverd_linked_query_limits
      REGEX "^NEVERD_LINKED_QUERY_LIMIT\\(")
    foreach(_neverd_linked_query_limit IN LISTS _neverd_linked_query_limits)
      if(_neverd_linked_query_limit MATCHES
          "^NEVERD_LINKED_QUERY_LIMIT\\(([A-Za-z0-9_]+),[ \t]*([0-9]+)\\)$")
        set(_neverd_linked_query_${CMAKE_MATCH_1} "${CMAKE_MATCH_2}")
      endif()
    endforeach()
    add_test(NAME NeverDLinkedUnwindQuery
      COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/lift/language/linked_unwind_query_test.py"
        --source-root "${CMAKE_SOURCE_DIR}"
        --neverd $<TARGET_FILE:neverd> --library $<TARGET_FILE:neverd_shared>
        --worker $<TARGET_FILE:neverd-worker>
        --artifacts "${CMAKE_CURRENT_BINARY_DIR}/linked-unwind-query")
    set_tests_properties(NeverDLinkedUnwindQuery PROPERTIES
      SKIP_RETURN_CODE "${_neverd_linked_query_kSkipReturnCode}"
      TIMEOUT "${_neverd_linked_query_kCTestTimeout}")
  endif()
  add_neverd_unittest(NeverDFunctionDisasmCAPITests
    FunctionDisasmCAPITests.cpp
    LINK_LIBS neverd_shared LLVMSupport
  )
  target_include_directories(NeverDFunctionDisasmCAPITests PRIVATE
    ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})
  add_neverd_unittest(NeverDSearchCAPITests
    SearchCAPITests.cpp
    CallArgumentsCAPITests.cpp
    CxxClassesCAPITests.cpp
    IDADatabaseCAPITests.cpp
    InteropImportCAPITests.cpp
    LINK_LIBS neverd_shared LLVMSupport
  )
  target_include_directories(NeverDSearchCAPITests PRIVATE
    "${CMAKE_SOURCE_DIR}/include" ${LLVM_INCLUDE_DIRS})
  target_compile_definitions(NeverDSearchCAPITests PRIVATE
    NEVERD_TEST_CLANG="${NEVERD_TEST_CLANG_EXECUTABLE}")
  add_neverd_unittest(NeverDSessionFunctionDiscoveryTests
    SessionFunctionDiscoveryTests.cpp
    LINK_LIBS neverd_shared LLVMSupport
  )
  target_include_directories(NeverDSessionFunctionDiscoveryTests PRIVATE
    "${CMAKE_SOURCE_DIR}/include" "${CMAKE_SOURCE_DIR}/lib/sdk/capi"
    ${LLVM_INCLUDE_DIRS})
  target_compile_definitions(NeverDSessionFunctionDiscoveryTests PRIVATE
    NEVERD_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
  if(WIN32)
    target_link_libraries(NeverDSessionFunctionDiscoveryTests PRIVATE
      NeverDImageFunctions NeverDIR)
  endif()
  target_include_directories(NeverDSessionCAPITests PRIVATE
    "${CMAKE_SOURCE_DIR}/include"
    "${CMAKE_SOURCE_DIR}/lib/sdk/capi"
    ${LLVM_INCLUDE_DIRS})
  add_dependencies(NeverDSessionCAPITests neverd-library-feature-fixtures)
  target_compile_definitions(NeverDSessionCAPITests PRIVATE
    NEVERD_LIBRARY_FEATURE_DIR="${CMAKE_SOURCE_DIR}/signatures/features/rules"
    NEVERD_LIBRARY_FIXTURE_DIR="${CMAKE_BINARY_DIR}/unittests/lift/library-features/libcxx"
    NEVERD_RUNTIME_FIXTURE_COMPILER="${NEVERD_HOST_RUNTIME_FIXTURE_COMPILER_EXECUTABLE}")
  if(WIN32)
    # The shared engine supplies SDK queries and the private mobile seam.
    # Private Fast view owners also need FastViewReader's C++ destructor,
    # which isn't exported by the Windows SDK DLL.
    target_link_libraries(NeverDSessionCAPITests PRIVATE
      LLVMSupport LLVMCore NeverDPipeline NeverDFast)
    # The private SessionImpl seam constructs NdType owners in this executable.
    # Its C++ destructor is deliberately outside the SDK's exported C ABI.
    target_sources(NeverDSessionCAPITests PRIVATE "${CMAKE_SOURCE_DIR}/lib/ir/NdTypes.cpp")
  endif()
endif()

# Capability evidence is bound to CTest registrations, not to workflow text.
# These runners therefore remain discoverable in the configured test graph on
# every platform and cannot be made to disappear behind a disabled CI step.
add_test(
  NAME NeverDPythonSDKUnitTests
  COMMAND "${CMAKE_COMMAND}" -E env
          "PYTHONPATH=${CMAKE_SOURCE_DIR}/pluginsdk/python"
          "${Python3_EXECUTABLE}" -m unittest discover
          -s "${CMAKE_SOURCE_DIR}/pluginsdk/python/tests"
          -p "test*.py" -v
)
set_tests_properties(NeverDPythonSDKUnitTests PROPERTIES
  LABELS NeverDPythonSDKUnitTests
  TIMEOUT 120
  WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)

if(TARGET neverd_shared AND TARGET neverd)
  add_test(
    NAME NeverDBytePatchPythonIntegration
    COMMAND "${CMAKE_COMMAND}" -E env
            "PYTHONPATH=${CMAKE_SOURCE_DIR}/pluginsdk/python"
            "NEVERD_TEST_LIBNEVERD=$<TARGET_FILE:neverd_shared>"
            "NEVERD_TEST_CLI=$<TARGET_FILE:neverd>"
            "${Python3_EXECUTABLE}" -m unittest discover
            -s "${CMAKE_SOURCE_DIR}/pluginsdk/python/tests"
            -p "test_byte_patch_integration.py" -v
  )
  set_tests_properties(NeverDBytePatchPythonIntegration PROPERTIES
    LABELS NeverDBytePatchPythonIntegration
    TIMEOUT 120
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
  )
endif()

add_test(
  NAME NeverDSimplifySurfaceAgreement
  COMMAND "${CMAKE_COMMAND}" -E env
          "NEVERD_BUILD_DIR=${CMAKE_BINARY_DIR}"
          "PYTHONPATH=${CMAKE_SOURCE_DIR}/pluginsdk/python"
          "${Python3_EXECUTABLE}" -m unittest
          scripts.tests.test_simplify_surfaces -v
)
set_tests_properties(NeverDSimplifySurfaceAgreement PROPERTIES
  LABELS NeverDSimplifySurfaceAgreement
  TIMEOUT 120
  WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)

# The built-in instruction reference's data: every text in every language,
# complete EVM and SBF tables, and the examples the evaluators reproduce.
add_test(
  NAME NeverDInstructionReferenceData
  COMMAND "${Python3_EXECUTABLE}" -m unittest
          scripts.tests.test_isa_help -v
)
set_tests_properties(NeverDInstructionReferenceData PROPERTIES
  LABELS NeverDInstructionReferenceData
  TIMEOUT 300
  WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)

add_test(
  NAME NeverDCliPackageScripts
  COMMAND "${Python3_EXECUTABLE}" -m unittest
          scripts.tests.test_package_cli
          scripts.tests.test_package_cli_windows
          scripts.tests.test_package_cli_tui
          scripts.tests.test_generate_update_manifest
          scripts.tests.test_install_sh -v
)
set_tests_properties(NeverDCliPackageScripts PROPERTIES
  LABELS NeverDCliPackageScripts
  TIMEOUT 120
  WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)

# The built-in IR reference's data: what every LowIR and MedIR operation does
# in every language, and the examples its evaluator reproduces.
add_test(
  NAME NeverDIRReferenceData
  COMMAND "${Python3_EXECUTABLE}" -m unittest
          scripts.tests.test_ir_help -v
)
set_tests_properties(NeverDIRReferenceData PROPERTIES
  LABELS NeverDIRReferenceData
  TIMEOUT 300
  WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)

add_subdirectory(symbolic)
add_subdirectory(devirtualization)

add_subdirectory(dalvik)
add_subdirectory(mobile)
add_custom_target(check-neverd-mobile
  COMMAND ${CMAKE_CTEST_COMMAND} --test-dir ${CMAKE_BINARY_DIR}
          -L ^NeverDMobileTests$ --output-on-failure -C $<CONFIG>
  DEPENDS neverd NeverDMobileTests
  USES_TERMINAL
)
if(APPLE)
  add_test(
    NAME NeverDMobileIOSBackend
    COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/scripts/test_mobile_ios_backend.py"
            --neverd $<TARGET_FILE:neverd>
  )
  set_tests_properties(NeverDMobileIOSBackend PROPERTIES
    LABELS "NeverDMobileIOSBackend;NeverDMobileIOSRecovery"
    TIMEOUT 360
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
  )
  add_test(
    NAME NeverDMobileIOSCallsBackend
    COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/scripts/test_mobile_ios_calls_backend.py"
            --neverd $<TARGET_FILE:neverd>
  )
  add_test(
    NAME NeverDMobileSwiftBackend
    COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/scripts/test_mobile_swift_backend.py"
            --neverd $<TARGET_FILE:neverd>
  )
  set_tests_properties(NeverDMobileIOSCallsBackend NeverDMobileSwiftBackend PROPERTIES
    LABELS "NeverDMobileIOSBackend;NeverDMobileIOSRecovery"
    TIMEOUT 1800
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
  )
  add_custom_target(check-neverd-mobile-ios
    COMMAND ${CMAKE_CTEST_COMMAND} --test-dir ${CMAKE_BINARY_DIR}
            -L ^NeverDMobileIOSRecovery$ --output-on-failure -C $<CONFIG>
    DEPENDS neverd
    USES_TERMINAL
  )
endif()
add_subdirectory(solver)
add_subdirectory(concolic)
add_subdirectory(safety)
add_subdirectory(sigs)
add_subdirectory(debug)
add_subdirectory(types)
add_subdirectory(modules)
add_subdirectory(libc)
add_subdirectory(lift)
add_subdirectory(translate)
if(NEVERD_ENABLE_SEMANTIC_TESTS)
  add_subdirectory(semantic)
  add_neverd_unittest(NeverDSourcePatchCallbackTests
    SourcePatchCallbackTests.cpp
    LINK_COMPONENTS CodeGen
    LINK_LIBS unicorn
  )
  if(TARGET neverd_shared)
    add_neverd_tool(NeverDSourcePatchLegacyFixture
      SourcePatchLegacyMachOFixture.cpp
      LINK_COMPONENTS CodeGen
      LINK_LIBS LLVMIRReader)
    add_neverd_unittest(NeverDSourcePatchMatrixTests
      SourcePatchMatrixTests.cpp
      LINK_COMPONENTS Loader
      LINK_LIBS neverd_shared unicorn LLVMSupport
    )
    if(WIN32)
      # Target selection is a private C++ codegen API, not a DLL export.
      target_link_libraries(NeverDSourcePatchMatrixTests PRIVATE NeverDCodeGen)
    endif()
    target_include_directories(NeverDSourcePatchMatrixTests PRIVATE
      ${CMAKE_SOURCE_DIR}/include ${LLVM_INCLUDE_DIRS})
    target_compile_definitions(NeverDSourcePatchMatrixTests PRIVATE
      NEVERD_TEST_CLANG="${NEVERD_SOURCE_PATCH_TEST_CLANG_EXECUTABLE}"
      NEVERD_TEST_LEGACY_FIXTURE="$<TARGET_FILE:NeverDSourcePatchLegacyFixture>")
    add_dependencies(NeverDSourcePatchMatrixTests NeverDSourcePatchLegacyFixture)
  endif()
endif()
if(NEVERD_ENABLE_CPU_EMULATION OR NEVERD_ENABLE_DRIVER_EMULATION)
  add_subdirectory(emulation)
endif()
add_subdirectory(unpack)
add_subdirectory(evm)
add_subdirectory(loader)
add_subdirectory(object)
add_subdirectory(sbf)
if(NEVERD_ENABLE_WEB_ANALYSIS)
  add_subdirectory(web)
endif()
if(TARGET neverd_shared)
  add_subdirectory(web-api)
endif()
add_subdirectory(plugin)

# One-shot test runners (like NeverC's check-neverc): build deps, then invoke
# CTest.  Pure CMake/CTest — no shell scripts, so it works the same on
# Windows / Linux / macOS.  CTest prints native "N/total" progress and Ctrl+C
# stops the run cleanly.
include(ProcessorCount)
ProcessorCount(_neverd_ncpu)
if(_neverd_ncpu LESS 1)
  set(_neverd_ncpu 1)
endif()

set(_neverd_run_deps "")
if(TARGET neverd)
  list(APPEND _neverd_run_deps neverd)
endif()
if(TARGET neverd_shared)
  list(APPEND _neverd_run_deps neverd_shared)
endif()

# All tests (lift / libc / semantic).
add_custom_target(check-neverd
  COMMAND ${CMAKE_CTEST_COMMAND} --test-dir ${CMAKE_BINARY_DIR}
          --output-on-failure --progress -j ${_neverd_ncpu} -C $<CONFIG>
  DEPENDS NeverDUnitTests ${_neverd_run_deps}
  USES_TERMINAL
  COMMENT "Running all NeverD tests via CTest")

# Semantic roundtrip + rewrite only (ctest -L selects this binary's cases).
if(TARGET NeverDSemanticTests)
  add_custom_target(check-neverd-semantic
    COMMAND ${CMAKE_CTEST_COMMAND} --test-dir ${CMAKE_BINARY_DIR}
            -L NeverDSemanticTests
            --output-on-failure --progress -j ${_neverd_ncpu} -C $<CONFIG>
    DEPENDS NeverDSemanticTests ${_neverd_run_deps}
    USES_TERMINAL
    COMMENT "Running NeverDSemanticTests via CTest")
endif()

# Solana SBF loader, ISA, analysis, LLVM, C/Rust, and public API coverage.
get_property(_neverd_sbf_test_targets GLOBAL PROPERTY NEVERD_SBF_TEST_TARGETS)
if(NOT _neverd_sbf_test_targets)
  message(FATAL_ERROR "No NeverDSBF test targets were registered")
endif()
add_custom_target(check-neverd-sbf
  COMMAND ${CMAKE_CTEST_COMMAND} --test-dir ${CMAKE_BINARY_DIR}
          -L ^NeverDSBF
          --output-on-failure --progress -j ${_neverd_ncpu} -C $<CONFIG>
  DEPENDS ${_neverd_sbf_test_targets} ${_neverd_run_deps}
  USES_TERMINAL
  COMMENT "Running Solana SBF tests via CTest")

# Instruction-substitution (patch) equivalence only: verifies the --subst /
# neverd_patch_full transform preserves semantics across 4 ISAs x 3 formats.
if(TARGET NeverDPatchFullTests)
  add_custom_target(check-neverd-patch-full
    COMMAND ${CMAKE_CTEST_COMMAND} --test-dir ${CMAKE_BINARY_DIR}
            -L NeverDPatchFullTests
            --output-on-failure --progress -j ${_neverd_ncpu} -C $<CONFIG>
    DEPENDS NeverDPatchFullTests ${_neverd_run_deps}
    USES_TERMINAL
    COMMENT "Running NeverDPatchFullTests via CTest")
endif()

if(TARGET NeverDWindowsEHCorpusTests)
  add_custom_target(check-neverd-windows-eh-corpus
    COMMAND ${CMAKE_CTEST_COMMAND} --test-dir ${CMAKE_BINARY_DIR}
            -L ^NeverDWindowsEHCorpusTests$
            --output-on-failure --progress -j ${_neverd_ncpu} -C $<CONFIG>
    DEPENDS NeverDWindowsEHCorpusTests
    USES_TERMINAL
    COMMENT "Running the pinned Windows multi-toolchain exception corpus")
endif()

if(TARGET NeverDRustEHCorpusTests)
  add_custom_target(check-neverd-rust-eh-corpus
    COMMAND ${CMAKE_CTEST_COMMAND} --test-dir ${CMAKE_BINARY_DIR}
            -L ^NeverDRustEHCorpusTests$
            --output-on-failure --progress -j ${_neverd_ncpu} -C $<CONFIG>
    DEPENDS NeverDRustEHCorpusTests
    USES_TERMINAL
    COMMENT "Running the pinned Rust unwinding and panic corpus")
endif()

if(TARGET NeverDGoEHCorpusTests)
  add_custom_target(check-neverd-go-eh-corpus
    COMMAND ${CMAKE_CTEST_COMMAND} --test-dir ${CMAKE_BINARY_DIR}
            -L ^NeverDGoEHCorpusTests$
            --output-on-failure --progress -j ${_neverd_ncpu} -C $<CONFIG>
    DEPENDS NeverDGoEHCorpusTests
    USES_TERMINAL
    COMMENT "Running the pinned Go runtime-metadata corpus")
endif()

if(TARGET NeverDCxxItaniumEHCorpusTests)
  add_custom_target(check-neverd-cxx-itanium-eh-corpus
    COMMAND ${CMAKE_CTEST_COMMAND} --test-dir ${CMAKE_BINARY_DIR}
            -L ^NeverDCxxItaniumEHCorpusTests$
            --output-on-failure --progress -j ${_neverd_ncpu} -C $<CONFIG>
    DEPENDS NeverDCxxItaniumEHCorpusTests
    USES_TERMINAL
    COMMENT "Running the pinned C++ Itanium and ARM EHABI corpus")
endif()

if(TARGET NeverDAdaDEHCorpusTests)
  add_custom_target(check-neverd-ada-d-eh-corpus
    COMMAND ${CMAKE_CTEST_COMMAND} --test-dir ${CMAKE_BINARY_DIR}
            -L ^NeverDAdaDEHCorpusTests$
            --output-on-failure --progress -j ${_neverd_ncpu} -C $<CONFIG>
    DEPENDS NeverDAdaDEHCorpusTests
    USES_TERMINAL
    COMMENT "Running the pinned Ada and D Itanium exception corpus")
endif()

if(TARGET NeverDObjCEHCorpusTests)
  add_custom_target(check-neverd-objc-eh-corpus
    COMMAND ${CMAKE_CTEST_COMMAND} --test-dir ${CMAKE_BINARY_DIR}
            -L ^NeverDObjCEHCorpusTests$
            --output-on-failure --progress -j ${_neverd_ncpu} -C $<CONFIG>
    DEPENDS NeverDObjCEHCorpusTests
    USES_TERMINAL
    COMMENT "Running the pinned Objective-C runtime exception corpus")
endif()

# One target for every line at once, because what the corpus is for is the
# claim that no line regressed while another was being worked on.
set(_neverd_corpus_targets)
foreach(_line windows-eh rust-eh go-eh cxx-itanium-eh objc-eh ada-d-eh)
  if(TARGET check-neverd-${_line}-corpus)
    list(APPEND _neverd_corpus_targets check-neverd-${_line}-corpus)
  endif()
endforeach()
if(_neverd_corpus_targets)
  add_custom_target(check-neverd-corpus DEPENDS ${_neverd_corpus_targets})
endif()

# Switch / jump-table transformation probing only: a small standalone binary so
# transformation + backend bugs can be hunted incrementally (ctest -L selects it).
if(TARGET NeverDSwitchXformTests)
  add_custom_target(check-neverd-switch-xform
    COMMAND ${CMAKE_CTEST_COMMAND} --test-dir ${CMAKE_BINARY_DIR}
            -L NeverDSwitchXformTests
            --output-on-failure --progress -j ${_neverd_ncpu} -C $<CONFIG>
    DEPENDS NeverDSwitchXformTests ${_neverd_run_deps}
    USES_TERMINAL
    COMMENT "Running NeverDSwitchXformTests via CTest")
endif()

# CFG / loop structuring transformation probing only: standalone binary hunting
# lift->Med->High control-flow reconstruction + backend re-lowering bugs
# incrementally (ctest -L selects this binary's cases).
if(TARGET NeverDCFGLoopXformTests)
  add_custom_target(check-neverd-cfgloop-xform
    COMMAND ${CMAKE_CTEST_COMMAND} --test-dir ${CMAKE_BINARY_DIR}
            -L NeverDCFGLoopXformTests
            --output-on-failure --progress -j ${_neverd_ncpu} -C $<CONFIG>
    DEPENDS NeverDCFGLoopXformTests ${_neverd_run_deps}
    USES_TERMINAL
    COMMENT "Running NeverDCFGLoopXformTests via CTest")
endif()

# Adjacent PIC jump-table probing only: standalone binary hunting the
# resolver's adjacent-unguarded-table run over-read incrementally.
if(TARGET NeverDTwoTableXformTests)
  add_custom_target(check-neverd-twotable-xform
    COMMAND ${CMAKE_CTEST_COMMAND} --test-dir ${CMAKE_BINARY_DIR}
            -L NeverDTwoTableXformTests
            --output-on-failure --progress -j ${_neverd_ncpu} -C $<CONFIG>
    DEPENDS NeverDTwoTableXformTests ${_neverd_run_deps}
    USES_TERMINAL
    COMMENT "Running NeverDTwoTableXformTests via CTest")
endif()
