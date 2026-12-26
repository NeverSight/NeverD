cmake_minimum_required(VERSION 3.20)
project(NeverD VERSION 3389.0.1 LANGUAGES C CXX)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/NeverDReleaseIdentity.cmake)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Unified output directory — CLI, GUI, libneverd all go to build/bin/
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# Optional profile-guided optimization, before any target exists.
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/NeverDProfileGuided.cmake)

# Select compression before LLVM discovers its dependencies. This provider is
# built for the same target, so LLVM's configure-time probe of an installed
# archive is unnecessary (our archive is produced during the build).
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/NeverDZlib.cmake)
set(HAVE_ZLIB 1)

# --- LLVM ---
# LLVMCodegenTargets.def selects the backends for both LLVM build paths.
# Two ways to get LLVM (both expose the same LLVM_LIBS to the rest of the build):
#   default                : build our LLVM fork locally from the
#                            third_party/llvm-project submodule (integrated build;
#                            first compile is slow, later builds are incremental).
#   NEVERD_LLVM_PREBUILT=ON : download the CI/CD-built NeverD LLVM release package
#                            and use it via find_package (no local LLVM compile).
#                            Switch to this once the fork is stable.
option(NEVERD_LLVM_PREBUILT "Use the CI/CD prebuilt NeverD LLVM release instead of building the fork locally" OFF)
if(NEVERD_LLVM_PREBUILT)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/NeverDLLVMPrebuilt.cmake)
    neverd_fetch_prebuilt_llvm()
    find_package(LLVM REQUIRED CONFIG)
endif()
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/NeverDLLVMTargets.cmake)

if(NEVERD_LLVM_PREBUILT)
    message(STATUS "Using prebuilt NeverD LLVM ${LLVM_PACKAGE_VERSION} (${LLVM_DIR})")
    llvm_map_components_to_libnames(LLVM_LIBS
        core support demangle irreader bitwriter bitreader linker
        analysis passes target
        ${NEVERD_LLVM_TARGET_COMPONENTS}
        debuginfodwarf debuginfopdb debuginfocodeview object
    )
    separate_arguments(LLVM_DEFINITIONS_LIST NATIVE_COMMAND ${LLVM_DEFINITIONS})
    add_definitions(${LLVM_DEFINITIONS_LIST})
else()
    message(STATUS "Building LLVM fork locally from third_party/llvm-project (integrated build)")
    # X86 = i386 + x86_64; ARM = 32-bit ARM (separate from AArch64 arm64)
    set(LLVM_TARGETS_TO_BUILD "${NEVERD_LLVM_CODEGEN_TARGETS}" CACHE STRING "" FORCE)
    set(LLVM_ENABLE_PROJECTS  ""            CACHE STRING "" FORCE)
    set(LLVM_BUILD_TOOLS       OFF CACHE BOOL "" FORCE)
    set(LLVM_BUILD_UTILS       OFF CACHE BOOL "" FORCE)
    set(LLVM_BUILD_TESTS       OFF CACHE BOOL "" FORCE)
    set(LLVM_BUILD_EXAMPLES    OFF CACHE BOOL "" FORCE)
    set(LLVM_BUILD_DOCS        OFF CACHE BOOL "" FORCE)
    set(LLVM_BUILD_BENCHMARKS  OFF CACHE BOOL "" FORCE)
    set(LLVM_ENABLE_BINDINGS   OFF CACHE BOOL "" FORCE)
    set(LLVM_INCLUDE_TESTS     OFF CACHE BOOL "" FORCE)
    set(LLVM_INCLUDE_BENCHMARKS OFF CACHE BOOL "" FORCE)
    set(LLVM_INCLUDE_EXAMPLES  OFF CACHE BOOL "" FORCE)
    set(LLVM_INCLUDE_DOCS      OFF CACHE BOOL "" FORCE)
    set(LLVM_INCLUDE_TOOLS     OFF CACHE BOOL "" FORCE)
    set(LLVM_INCLUDE_UTILS     OFF CACHE BOOL "" FORCE)
    set(LLVM_ENABLE_RTTI        ON  CACHE BOOL "" FORCE)
    set(LLVM_BUILD_LLVM_DYLIB  OFF CACHE BOOL "" FORCE)
    set(LLVM_LINK_LLVM_DYLIB   OFF CACHE BOOL "" FORCE)
    set(BUILD_SHARED_LIBS       OFF CACHE BOOL "" FORCE)
    add_subdirectory(third_party/llvm-project/llvm EXCLUDE_FROM_ALL)

    # DXContainerInfo.cpp consumes the generated revision header.  Keep this
    # ordering edge in the integrating project so a clean Ninja build cannot
    # compile LLVMMC before the header exists.
    add_dependencies(LLVMMC llvm_vcsrevision_h)

    set(LLVM_LIBS
        LLVMCore LLVMSupport LLVMDemangle LLVMIRReader LLVMBitWriter
        LLVMBitReader LLVMLinker
        LLVMAnalysis LLVMPasses LLVMTarget
        ${NEVERD_LLVM_TARGET_LIBRARIES}
        LLVMDebugInfoDWARF LLVMDebugInfoPDB LLVMDebugInfoCodeView LLVMObject
    )
    set(LLVM_INCLUDE_DIRS
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/llvm-project/llvm/include
        ${CMAKE_CURRENT_BINARY_DIR}/third_party/llvm-project/llvm/include
    )
endif()

# ORC is opt-in for differential JIT tests; JITLink is opt-in for the
# translation graph verifier.  Keep both out of NEVERD_COMMON_LIBS so an
# unrelated production component does not inherit either dependency.
if(NEVERD_LLVM_PREBUILT)
    llvm_map_components_to_libnames(NEVERD_LLVM_JIT_LIBS orcjit)
    llvm_map_components_to_libnames(NEVERD_LLVM_LINKGRAPH_LIBS jitlink)
else()
    set(NEVERD_LLVM_JIT_LIBS LLVMOrcJIT)
    set(NEVERD_LLVM_LINKGRAPH_LIBS LLVMJITLink)
endif()

# --- Capstone (our fork, built from submodule) ---
set(CAPSTONE_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(CAPSTONE_BUILD_STATIC_LIBS ON  CACHE BOOL "" FORCE)
set(CAPSTONE_BUILD_CSTOOL      OFF CACHE BOOL "" FORCE)
set(CAPSTONE_BUILD_LEGACY_TESTS OFF CACHE BOOL "" FORCE)
set(CAPSTONE_BUILD_CSTEST      OFF CACHE BOOL "" FORCE)
set(CAPSTONE_ARCHITECTURE_DEFAULT OFF CACHE BOOL "" FORCE)
set(CAPSTONE_X86_SUPPORT       ON  CACHE BOOL "" FORCE)
set(CAPSTONE_ARM_SUPPORT        ON  CACHE BOOL "" FORCE)
set(CAPSTONE_AARCH64_SUPPORT    ON  CACHE BOOL "" FORCE)
set(CAPSTONE_RISCV_SUPPORT ON CACHE BOOL "" FORCE)
set(CAPSTONE_PPC_SUPPORT ON CACHE BOOL "" FORCE)
set(CAPSTONE_SPARC_SUPPORT ON CACHE BOOL "" FORCE)
set(CAPSTONE_XTENSA_SUPPORT ON CACHE BOOL "" FORCE)
set(CAPSTONE_MIPS_SUPPORT       ON  CACHE BOOL "" FORCE)
# The fork checks the host, backend set, callbacks and output mode before
# selecting the native operand and Intel record paths.
set(CAPSTONE_MIXED_NATIVE_OPERANDS ON CACHE BOOL "" FORCE)
set(CAPSTONE_X86_WORD_TEMPLATES ON CACHE BOOL "" FORCE)
# Select the output paths measured with the static Linux Clang decoder.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_C_COMPILER_ID STREQUAL "Clang"
   AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    set(CAPSTONE_MIPS_PRECHECK_PRINTED_ALIAS ON)
    set(CAPSTONE_MIPS_FINAL_OUTPUT_TRIM ON)
    set(CAPSTONE_X86_NEAR_INDIRECT_OUTPUT ON)
endif()
add_subdirectory(third_party/capstone)
# Capstone's Release x86 printer-access archive wraps symbols that
# libcapstone.a defines. An executable that also links libneverd.so reaches
# it only through the forced x86 iterator symbols, after libcapstone.a was
# scanned. The cycle makes CMake name libcapstone.a again after it.
if(TARGET capstone_x86_printer_access)
    target_link_libraries(capstone_x86_printer_access INTERFACE capstone_static)
endif()

# The object target used by the dependency's standalone tool omits the
# split x86 readers in the mixed Linux build. Pull missing definitions from
# the same static library as the other decoder clients.
if(TARGET fuzz_disasm AND TARGET capstone_x86_iter32)
    target_link_libraries(fuzz_disasm PRIVATE capstone_static)
endif()

# Capstone's decode DFA is the single hottest dependency in the front end, so
# keep it explicitly optimized in non-Debug configurations.  This preserves
# representative decode throughput in Release and RelWithDebInfo builds while
# allowing Debug to honor its source-level debugging contract: no forced
# optimization and Capstone's internal assertions enabled.  In particular,
# MSVC's Debug runtime checks are incompatible with /O2. Apply the same flags
# to the ordinary decoder and both static x86 iterators.
include(${CMAKE_SOURCE_DIR}/cmake/NeverDCapstoneCompilerOptions.inc)
foreach(capstone_object IN ITEMS capstone capstone_x86_iter32 capstone_x86_iter64)
    if(MSVC)
        target_compile_options(${capstone_object} PRIVATE
            "$<$<NOT:$<CONFIG:Debug>>:/O2>")
    else()
        target_compile_options(${capstone_object} PRIVATE
            "$<$<NOT:$<CONFIG:Debug>>:-O3;-fomit-frame-pointer>"
            # glibc/clang 21 treat strchr(const char*) as returning const char*.
            "$<$<COMPILE_LANG_AND_ID:C,Clang,AppleClang>:${NEVERD_CAPSTONE_CLANG_QUALIFIERS}>")
    endif()
    target_compile_definitions(${capstone_object} PRIVATE
        "$<$<NOT:$<CONFIG:Debug>>:NDEBUG>")
endforeach()

# --- NeverD CMake helpers (mirrors LLVM's AddLLVM.cmake) ---
# Source files and literal test data are UTF-8 on every host. MSVC otherwise
# decodes non-ASCII source using the runner's active Windows code page, even
# for u8/U literals, changing the bytes/code points under test.
if(MSVC)
    add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>")
endif()
include(${CMAKE_SOURCE_DIR}/cmake/AddNeverD.cmake)

# Capability claims are executable source policy, independent of whether the
# embedded Python plugin host is enabled.  Find only the interpreter here; the
# host's development library remains conditional below.
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
add_custom_target(check-neverd-capabilities
    COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_SOURCE_DIR}/scripts/check_capabilities.py
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    COMMENT "Validating NeverD capability claims"
    VERBATIM
)

# --- NeverD component libraries ---
option(NEVERD_ENABLE_WEB_ANALYSIS "Build offline web artifact analysis" ON)
option(NEVERD_ENABLE_CPU_EMULATION
       "Enable OS-independent x64 and ARM64 CPU execution" OFF)
option(NEVERD_ENABLE_DRIVER_EMULATION
       "Enable bounded x64 Windows driver execution" OFF)
option(NEVERD_EMULATION_BACKEND_UNICORN "Build the portable Unicorn adapter" ON)
option(NEVERD_EMULATION_BACKEND_KVM "Build the Linux x64 and ARM64 KVM adapters" ON)
option(NEVERD_EMULATION_BACKEND_WHP "Build the Windows x64 and ARM64 WHP adapters" ON)
option(NEVERD_EMULATION_BACKEND_HVF "Build the macOS x64 and ARM64 HVF adapters" ON)
include(${CMAKE_SOURCE_DIR}/cmake/NeverDHypervisor.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/NeverDUnicorn.cmake)
if((NEVERD_ENABLE_CPU_EMULATION OR NEVERD_ENABLE_DRIVER_EMULATION)
   AND NEVERD_EMULATION_BACKEND_UNICORN)
    neverd_require_unicorn()
endif()
add_subdirectory(lib)

# --- libneverd shared library (core engine, C API) ---
# CLI and the headless worker link this shared library; GUI communicates by IPC.
option(NEVERD_BUILD_SHARED "Build libneverd shared library" ON)
option(NEVERD_BUILD_GUI "Build the Qt Quick desktop workbench and analysis worker" OFF)
option(NEVERD_BUILD_WORKER "Build the headless analysis worker" OFF)
include(cmake/NeverDHarness.cmake)
option(NEVERD_BUILD_WEB_MCP "Build the offline C++ web MCP server" OFF)
option(NEVERD_ENABLE_PYTHON_PLUGINS
       "Enable embedded CPython support for NeverD plugins" ON)

set(NEVERD_PYTHON_PLUGIN_HOST_ENABLED OFF)
if(NEVERD_ENABLE_PYTHON_PLUGINS AND NEVERD_BUILD_SHARED)
    find_package(Python3 3.10 REQUIRED COMPONENTS Development.Embed)
    set(NEVERD_PYTHON_PLUGIN_HOST_ENABLED ON)
elseif(NEVERD_ENABLE_PYTHON_PLUGINS)
    message(STATUS
        "Python plugin host omitted because NEVERD_BUILD_SHARED is OFF")
endif()

if(NEVERD_BUILD_SHARED)
    add_subdirectory(lib/sdk)
endif()

# --- Tools ---
if(BUILD_TESTING)
    # Tool directories register their own tests, including the web worker.
    enable_testing()
endif()
add_subdirectory(tools)


# --- Example plugins ---
option(NEVERD_BUILD_PLUGINS "Build NeverD example plugins" OFF)
include("${CMAKE_SOURCE_DIR}/cmake/NeverDWebProduct.cmake")
if(NEVERD_BUILD_PLUGINS)
  add_subdirectory(plugins/example)
endif()

include(cmake/NeverDBuildSignatures.cmake)

# --- Unit tests ---
option(NEVERD_ENABLE_SEMANTIC_TESTS
       "Enable the Unicorn-dependent semantic test group" ON)
option(NEVERD_ENABLE_BINARY_CORPUS_TESTS
       "Enable integration tests backed by the pinned testbins corpus" OFF)
set(NEVERD_BINARY_CORPUS_ROOT
    "${CMAKE_SOURCE_DIR}/unittests/corpus"
    CACHE PATH "Root of the NeverD binary test corpus")
# Each corpus line is produced by its own CI workflow and lands in the
# submodule independently, so a checkout that predates one line's first
# publication is a normal state rather than a broken one.  Probing the lines
# separately keeps the ones that have shipped under test instead of failing the
# configure for the ones that have not; only a checkout carrying no manifest at
# all is an error, because that is an uninitialized submodule.
set(NEVERD_HAVE_WINDOWS_EH_CORPUS OFF)
set(NEVERD_HAVE_RUST_EH_CORPUS OFF)
set(NEVERD_HAVE_GO_EH_CORPUS OFF)
set(NEVERD_HAVE_CXX_ITANIUM_EH_CORPUS OFF)
set(NEVERD_HAVE_OBJC_EH_CORPUS OFF)
set(NEVERD_HAVE_ADA_D_EH_CORPUS OFF)
if(NEVERD_ENABLE_BINARY_CORPUS_TESTS)
    get_filename_component(NEVERD_BINARY_CORPUS_ROOT
        "${NEVERD_BINARY_CORPUS_ROOT}" ABSOLUTE)
    foreach(_corpus_line windows-eh rust-eh go-eh cxx-itanium-eh objc-eh ada-d-eh)
        string(REPLACE "-" "_" _corpus_slug "${_corpus_line}")
        string(TOUPPER "${_corpus_slug}" _corpus_slug)
        set(_corpus_manifest
            "${NEVERD_BINARY_CORPUS_ROOT}/manifests/${_corpus_line}.json")
        if(EXISTS "${_corpus_manifest}")
            set(NEVERD_HAVE_${_corpus_slug}_CORPUS ON)
        else()
            message(STATUS
                "Omitting the ${_corpus_line} corpus tests: this checkout of "
                "${NEVERD_BINARY_CORPUS_ROOT} carries no "
                "manifests/${_corpus_line}.json")
        endif()
    endforeach()
    if(NOT NEVERD_HAVE_WINDOWS_EH_CORPUS AND
       NOT NEVERD_HAVE_RUST_EH_CORPUS AND
       NOT NEVERD_HAVE_GO_EH_CORPUS AND
       NOT NEVERD_HAVE_CXX_ITANIUM_EH_CORPUS AND
       NOT NEVERD_HAVE_OBJC_EH_CORPUS AND
       NOT NEVERD_HAVE_ADA_D_EH_CORPUS)
        message(FATAL_ERROR
            "NEVERD_ENABLE_BINARY_CORPUS_TESTS requires at least one manifest "
            "under ${NEVERD_BINARY_CORPUS_ROOT}/manifests; "
            "initialize the unittests/corpus submodule at a generated-corpus revision")
    endif()
endif()

if(BUILD_TESTING)
    add_subdirectory(unittests)
endif()

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/NeverDCliPackaging.cmake")
