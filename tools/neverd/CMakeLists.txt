if(NOT TARGET LLVMSwiftDemangle)
  message(FATAL_ERROR
    "LLVMSwiftDemangle is missing. Update the third_party/llvm-project submodule.")
endif()

include(${CMAKE_SOURCE_DIR}/cmake/NeverDZlib.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/NeverDJson.cmake)
add_library(NeverDMobile STATIC
  mobile/MobileCommon.cpp
  mobile/MobileArchive.cpp
  mobile/MobileProcess.cpp
  mobile/MobileRecovery.cpp
  mobile/MobileAndroid.cpp
  mobile/MobileAndroidInventory.cpp
  mobile/MobileAndroidReferences.cpp
  mobile/MobileDalvikJava.cpp
  mobile/MobileIOS.cpp
  mobile/MobileIOSMetadata.cpp
  mobile/MobileIOSPlist.cpp
  mobile/MobileIOSObjC.cpp
  mobile/MobileIOSSwiftSignatures.cpp
  mobile/MobileIOSSwift.cpp
)
target_compile_features(NeverDMobile PUBLIC cxx_std_20)
target_include_directories(NeverDMobile PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/mobile
  ${CMAKE_SOURCE_DIR}/include
  ${LLVM_INCLUDE_DIRS})
target_include_directories(NeverDMobile PRIVATE
  ${CMAKE_SOURCE_DIR}/lib/sdk)
target_link_libraries(NeverDMobile PUBLIC ZLIB::ZLIB neverd_shared)
if(APPLE)
  # Resolve LLVM Support through libneverd's existing registry. Linking the
  # component's archive directly avoids pulling a second static Support into
  # the CLI through the LLVM component's transitive link requirements.
  target_link_libraries(NeverDMobile PRIVATE "$<TARGET_FILE:LLVMSwiftDemangle>"
    "$<TARGET_FILE:NeverDDalvik>")
  add_dependencies(NeverDMobile NeverDDalvik)
  add_dependencies(NeverDMobile LLVMSwiftDemangle)
else()
  target_link_libraries(NeverDMobile PRIVATE LLVMSwiftDemangle NeverDDalvik)
endif()
if(NOT APPLE)
  # Internal loader symbols are not exported by the Windows C ABI DLL.
  # macOS resolves these through libneverd, preserving one LLVM registry.
  target_link_libraries(NeverDMobile PUBLIC NeverDLoader NeverDSupport)
endif()

# Where programs are ELF files, `neverd` is a light entry: it reads a plain
# input for `fast-decompile` and plain native `objdump` queries by itself.
# It becomes `neverd-cli` for other requests (entry/NeverDEntry.cpp).
# Elsewhere `neverd` is the whole command line.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(_neverd_cli neverd-cli)
else()
  set(_neverd_cli neverd)
endif()

add_neverd_tool(${_neverd_cli}
  neverd.cpp
  NeverDCLIOptions.cpp
  NeverDCLIOutput.cpp
  NeverDCLIFunctions.cpp
  NeverDSymbolDownload.cpp
  NeverDSignatureFetch.cpp
  NeverDUpdateCLI.cpp
  NeverDRunText.cpp
  NeverDObjectOutput.cpp
  NeverDSkillHint.cpp
  # The macOS CLI resolves C++ helpers through libneverd, which does not
  # export NeverDSigs internals. Compile the installer into the tool as well.
  ${CMAKE_SOURCE_DIR}/lib/sigs/SignatureInstall.cpp
  NeverDTranslateOutput.cpp
  ExportTable.cpp
  cmd/NeverDCmdBench.cpp
  cmd/NeverDCmdBytecode.cpp
  cmd/NeverDCmdBytecodeObserve.cpp
  cmd/NeverDCmdModuleRecovery.cpp
  cmd/NeverDCmdSigmaker.cpp
  cmd/NeverDCmdJavaRecovery.cpp
  cmd/NeverDCmdScriptRecovery.cpp
  cmd/NeverDCmdInfo.cpp
  cmd/NeverDCmdNE.cpp
  cmd/NeverDCmdObjectInspector.cpp
  cmd/NeverDCmdTables.cpp
  cmd/NeverDCmdAnalysisSections.cpp
  cmd/NeverDCmdArchitecture.cpp
  cmd/NeverDCmdTypes.cpp
  cmd/NeverDCmdTypeFit.cpp
  cmd/NeverDCmdStrings.cpp
  cmd/NeverDCmdPaths.cpp
  cmd/NeverDCmdXrefs.cpp
  cmd/NeverDCmdDisasm.cpp
  cmd/NeverDCmdBytePatch.cpp
  cmd/NeverDCmdMarkup.cpp
  cmd/NeverDCmdSearch.cpp
  cmd/NeverDCmdDebug.cpp
  # The debug command's GDB remote client, built with the CLI: a library of
  # its own on the CLI's link line would order libneverd after LLVM's
  # archives, and the CLI would hold a second copy of LLVM's options.
  ${CMAKE_SOURCE_DIR}/lib/remote/GdbRemote.cpp
  cmd/NeverDCmdExport.cpp
  cmd/NeverDCmdFast.cpp
  cmd/NeverDCmdDiff.cpp
  cmd/NeverDCmdLineage.cpp
  cmd/NeverDCmdPipeline.cpp
  cmd/NeverDCmdRelink.cpp
  cmd/NeverDCmdContinuation.cpp
  cmd/NeverDCmdSimplify.cpp
  cmd/NeverDCmdProject.cpp
  cmd/NeverDCmdOptimizeIR.cpp
  cmd/NeverDCmdTranslate.cpp
  cmd/NeverDCmdEmulation.cpp
  cmd/NeverDCmdCPU.cpp
  cmd/NeverDCmdIsa.cpp
  cmd/NeverDCmdIr.cpp
  cmd/NeverDCmdModules.cpp
  cmd/NeverDCmdExecution.cpp
  cmd/NeverDCmdProcess.cpp
  cmd/NeverDCmdUnpack.cpp
  cmd/NeverDCmdSafety.cpp
  cmd/NeverDCmdModel.cpp
  cmd/NeverDCmdConcolic.cpp
  cmd/NeverDCmdMobile.cpp
  cmd/NeverDCmdWeb.cpp
  cmd/NeverDCmdWebRewrite.cpp
  cmd/NeverDCmdWebBehavior.cpp
  cmd/NeverDCmdWebBehaviorDiff.cpp
  cmd/NeverDCmdWebPackages.cpp
  cmd/NeverDCmdWebArchive.cpp
  cmd/NeverDCmdWebDesktop.cpp
  cmd/NeverDCmdWebIntegrity.cpp
  cmd/NeverDCmdWebAdvisories.cpp
  cmd/NeverDCmdWebAttestation.cpp
  cmd/NeverDCmdWebAssessment.cpp
  cmd/NeverDCmdWebInterfaces.cpp
  cmd/NeverDCmdWebStreams.cpp
  cmd/NeverDCmdWebSEA.cpp
  cmd/NeverDCmdWebNexe.cpp
  cmd/NeverDCmdWebPkg.cpp
  cmd/NeverDCmdWebDataPack.cpp
  cmd/NeverDCmdWebWails.cpp
  cmd/NeverDCmdWebTauri.cpp
  cmd/NeverDCmdWebReadableExport.cpp

  LINK_LIBS
  neverd_shared
  NeverDMobile
  neverd_tool_json
  neverd_source_reading
  NeverDChecksum
  NeverDUpdate
  nlohmann_json::nlohmann_json
)
neverd_stage_json_notice(${_neverd_cli})

if(APPLE)
  target_link_libraries(${_neverd_cli} PRIVATE "-framework Security" "-framework CoreFoundation")
  # Extract only the archive members missing from the SDK (e.g. NE code
  # listings and signature generation). Transitive LLVM libraries would
  # register a second copy of the command-line options.
  foreach(_component IN ITEMS NeverDPipeline NeverDLift NeverDLoader NeverDSigs NeverDBytecodeAnalysis NeverDSymbolic NeverDSolver)
    target_link_libraries(${_neverd_cli} PRIVATE "$<TARGET_FILE:${_component}>")
    add_dependencies(${_neverd_cli} ${_component})
  endforeach()
  # Direct archive references also omit the loader's dispatch runtime.
  # Keep Highway local to the link, without importing its compile flags.
  if(NEVERD_ENABLE_HIGHWAY)
    target_link_libraries(${_neverd_cli} PRIVATE "$<TARGET_FILE:hwy>")
    add_dependencies(${_neverd_cli} hwy)
  endif()
else()
  target_link_libraries(${_neverd_cli} PRIVATE NeverDPipeline NeverDSigs
    NeverDBytecodeAnalysis NeverDSymbolic NeverDSolver)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  # The CLI and SDK ship together in bin. A relocated CLI should load its
  # sibling before searching CMake's original build directories.
  set_property(TARGET ${_neverd_cli} APPEND PROPERTY BUILD_RPATH "@loader_path")
  set_property(TARGET ${_neverd_cli} APPEND PROPERTY INSTALL_RPATH "@loader_path")
  set_property(TARGET ${_neverd_cli} PROPERTY BUILD_WITH_INSTALL_RPATH TRUE)
endif()

# Symbol downloads go through the system's HTTP client: WinHTTP on Windows,
# and elsewhere libcurl, loaded only when a download is asked for.
if(WIN32)
  target_sources(${_neverd_cli} PRIVATE NeverDSymbolTransportWinHTTP.cpp)
  target_link_libraries(${_neverd_cli} PRIVATE winhttp)
else()
  target_sources(${_neverd_cli} PRIVATE NeverDSymbolTransportCurl.cpp)
  target_link_libraries(${_neverd_cli} PRIVATE ${CMAKE_DL_LIBS})
endif()

# Keep the fork's LLVM and Swift notices with redistributable binaries.
set(_neverd_swift_source "${CMAKE_SOURCE_DIR}/third_party/llvm-project/llvm/lib/SwiftDemangle")
set(_neverd_llvm_license "${CMAKE_SOURCE_DIR}/third_party/llvm-project/llvm/LICENSE.TXT")
set(_neverd_swift_license_files
  "${_neverd_swift_source}/vendor/swift/LICENSE.txt"
  "${_neverd_swift_source}/vendor/swift/CONTRIBUTORS.txt"
  "${_neverd_swift_source}/UPSTREAM.md")
foreach(_notice IN LISTS _neverd_swift_license_files _neverd_llvm_license)
  if(NOT EXISTS "${_notice}")
    message(FATAL_ERROR "The selected LLVM is missing a required notice: ${_notice}")
  endif()
endforeach()
add_custom_command(TARGET ${_neverd_cli} POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory
    "$<TARGET_FILE_DIR:${_neverd_cli}>/licenses/swift-demangling"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    ${_neverd_swift_license_files}
    "$<TARGET_FILE_DIR:${_neverd_cli}>/licenses/swift-demangling"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${_neverd_llvm_license}" "$<TARGET_FILE_DIR:${_neverd_cli}>/licenses/LLVM-LICENSE.TXT"
  VERBATIM)

# The CLI uses internal support helpers that are not part of libneverd's C ABI.
# ELF shared-library links only retain archive objects needed by the library
# itself, and Windows does not auto-export them.  Link the implementation into
# the CLI on both platforms.  macOS instead resolves support helpers through
# the dylib to preserve its single LLVM command-line registry.
if(NOT APPLE)
  target_link_libraries(${_neverd_cli} PRIVATE NeverDSupport)
endif()
if(WIN32)
  target_link_libraries(${_neverd_cli} PRIVATE ws2_32)
endif()

if(COMMAND neverd_sign_hypervisor)
  neverd_sign_hypervisor(${_neverd_cli})
endif()

if(NOT _neverd_cli STREQUAL "neverd")
  # The linker places the components in this order, those a plain input runs
  # first. Where the program is not in memory yet, it waits for a disk at every
  # large page that something it runs lies in.
  add_neverd_tool(neverd
    entry/NeverDEntry.cpp
    entry/PlainFast.cpp
    entry/PlainObject.cpp
    NeverDObjectOutput.cpp
    NeverDRunText.cpp
    NeverDSkillHint.cpp

    LINK_COMPONENTS ImageFunctions Fast DebugInfo Loader Decode ObjectInspector
      Lift LibC TargetRegisters IRLowValidation IRIntrinsics X64UnwindFrame IR
      Support Compression
    LINK_LIBS NeverDUpdate)
  target_compile_definitions(neverd PRIVATE
    NEVERD_WHOLE_CLI="$<TARGET_FILE_NAME:${_neverd_cli}>")
  target_compile_definitions(${_neverd_cli} PRIVATE
    NEVERD_CLI_ENTRY="$<TARGET_FILE_NAME:neverd>")
  add_dependencies(neverd ${_neverd_cli})
  # The component archives refer to each other, as in libneverd. The one that
  # takes its cryptography from a shared library is not among those the entry
  # runs, which can then be linked without any.
  include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDStaticEntry.cmake")
  get_property(_neverd_component_libs GLOBAL PROPERTY NEVERD_COMPONENT_LIBS)
  neverd_components_without_shared_libraries(_neverd_component_libs
    ${_neverd_component_libs})
  target_link_libraries(neverd PRIVATE
    "-Wl,--start-group" ${_neverd_component_libs} "-Wl,--end-group")
  # Of those archives the entry keeps what it runs.
  target_link_options(neverd PRIVATE "LINKER:--gc-sections")
  neverd_link_static_entry(neverd _neverd_static_entry)
  # A dynamic one has the C++ runtime inside it all the same, so that the
  # dynamic linker looks up no name but the C library's.
  if(NOT _neverd_static_entry AND NOT CMAKE_CXX_FLAGS MATCHES "-fsanitize")
    include(CheckCXXSourceCompiles)
    set(CMAKE_REQUIRED_LINK_OPTIONS -static-libstdc++ -static-libgcc)
    check_cxx_source_compiles("
        #include <stdexcept>
        int main(int argc, char **) {
          try { if (argc) throw std::runtime_error(\"\"); }
          catch (const std::exception &) {}
          return 0;
        }"
      NEVERD_LINKS_CXX_RUNTIME_STATICALLY)
    unset(CMAKE_REQUIRED_LINK_OPTIONS)
    if(NEVERD_LINKS_CXX_RUNTIME_STATICALLY)
      target_link_options(neverd PRIVATE -static-libstdc++ -static-libgcc)
    endif()
  endif()
endif()

include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDCliSkill.cmake")
neverd_stage_cli_skill(neverd "$<TARGET_FILE_DIR:neverd>")
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDCommandAliases.cmake")
neverd_build_alias(neverd nd)

if(BUILD_TESTING OR NEVERD_BUILD_TESTS)
  find_package(Python3 COMPONENTS Interpreter QUIET)
  if(Python3_Interpreter_FOUND)
    add_test(NAME NeverDUnifiedCLI
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/unified_cli_test.py"
              "$<TARGET_FILE:neverd>")
    set_tests_properties(NeverDUnifiedCLI PROPERTIES TIMEOUT 180 LABELS "CLI;NeverDUnifiedCLI")
    if(NOT _neverd_cli STREQUAL "neverd")
      add_test(NAME NeverDLightEntryCLI
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/light_entry_test.py"
                "$<TARGET_FILE:neverd>")
      set_tests_properties(NeverDLightEntryCLI PROPERTIES TIMEOUT 180 LABELS "CLI;FastDecompile")
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND NOT CMAKE_SKIP_RPATH AND NOT CMAKE_SKIP_BUILD_RPATH)
      add_test(NAME NeverDRelocatedScanCLI
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/macos_relocated_scan.py"
                "$<TARGET_FILE:neverd>" "$<TARGET_FILE:neverd_shared>"
                "${PROJECT_SOURCE_DIR}/unittests/safety/fixtures/elf-profiles/binaries/ownership/mips64n32-free-null")
      set_tests_properties(NeverDRelocatedScanCLI PROPERTIES TIMEOUT 120 LABELS "CLI;Safety")
    endif()
    set(_neverd_sections_worker)
    if(TARGET neverd-worker OR NEVERD_BUILD_WORKER OR NEVERD_BUILD_GUI)
      set(_neverd_sections_worker "$<TARGET_FILE:neverd-worker>")
    endif()
    add_test(NAME NeverDObjectInspectorCLI
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/object_inspector_test.py"
              "$<TARGET_FILE:neverd>" "$<TARGET_FILE:neverd_shared>" ${_neverd_sections_worker})
    set_tests_properties(NeverDObjectInspectorCLI PROPERTIES TIMEOUT 90 LABELS "CLI;ObjectInspector")
    add_test(NAME NeverDDebugRemoteCLI
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/debug_remote_test.py"
              "$<TARGET_FILE:neverd>" "$<TARGET_FILE:neverd_shared>")
    set_tests_properties(NeverDDebugRemoteCLI PROPERTIES TIMEOUT 180 LABELS "CLI;Debug")
    add_test(NAME NeverDModelScanCLI
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/model_scan_test.py"
              "$<TARGET_FILE:neverd>" "${_neverd_sections_worker}" "$<TARGET_FILE:neverd_shared>")
    set_tests_properties(NeverDModelScanCLI PROPERTIES TIMEOUT 120 LABELS "CLI;Model")
    add_test(NAME NeverDSignatureFetchCLI
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/signature_fetch_test.py"
              "$<TARGET_FILE:neverd>")
    set_tests_properties(NeverDSignatureFetchCLI PROPERTIES TIMEOUT 60 LABELS "CLI;Signatures")
    add_test(NAME NeverDUpdateCLI
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/update_cli_test.py"
              "$<TARGET_FILE:neverd>")
    set_tests_properties(NeverDUpdateCLI PROPERTIES TIMEOUT 60 LABELS "CLI;Update")
    add_test(NAME NeverDAnalysisSectionsCLI
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/analysis_sections_test.py"
              "$<TARGET_FILE:neverd>" ${_neverd_sections_worker})
    set_tests_properties(NeverDAnalysisSectionsCLI PROPERTIES TIMEOUT 90 LABELS "CLI;AnalysisSections")
  endif()
endif()
