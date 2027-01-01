# libneverd shared library — core engine for CLI, GUI, and plugins.
# All NeverD frontends link this single shared library.
set(NEVERD_SDK_SOURCES
    SourcePatchCompiler.cpp
    capi/NeverDCAPIWeb.cpp
    capi/NeverDCAPIScriptRecovery.cpp
    capi/NeverDCAPIBytecode.cpp
    capi/NeverDCAPI.cpp
    capi/NeverDCAPISections.cpp
    capi/NeverDCAPIObjectInspector.cpp
    capi/ArtifactInspection.cpp
    capi/NeverDCAPIBytePatch.cpp
    capi/NeverDCAPIBytePatchSource.cpp
    capi/NeverDCAPICPU.cpp
    capi/NeverDCAPIX87.cpp
    capi/NeverDCAPIInstructionHelp.cpp
    capi/InstructionHelp.cpp
    capi/NeverDCAPICSupport.cpp
    capi/NeverDCAPIIRHelp.cpp
    capi/IRHelp.cpp
    capi/NeverDCAPIContinuation.cpp
    capi/NeverDCAPIProcess.cpp
    capi/NeverDCAPIBench.cpp
    capi/NeverDCAPIBenchDecode.cpp
    capi/NeverDCAPIConcolic.cpp
    capi/NeverDCAPIDebugFiles.cpp
    capi/NeverDCAPIDecompile.cpp
    capi/X86/InlineAssemblyView.cpp
    capi/PartialSource.cpp
    capi/FunctionAssembly.cpp
    capi/NeverDCAPIDevirtualize.cpp
    capi/NeverDCAPIEmulation.cpp
    capi/NeverDCAPIModules.cpp
    capi/NeverDCAPIExecution.cpp
    capi/FastPrototypes.cpp
    capi/NeverDCAPIFast.cpp
    capi/ResourceHandles.cpp
    capi/NeverDCAPICxxClasses.cpp
    capi/NeverDCAPIIDADatabase.cpp
    capi/NeverDCAPIInterop.cpp
    capi/ImportedNames.cpp
    capi/NeverDCAPIObjC.cpp
    capi/NeverDCAPISwift.cpp
    capi/BytecodeOperands.cpp
    capi/NeverDCAPIDisasm.cpp
    capi/ProcessorImage.cpp
    capi/NeverDCAPIEmbeddedObjects.cpp
    capi/InstructionFlow.cpp
    capi/BinaryComparison.cpp
    capi/ComparisonInitializers.cpp
    capi/X86/ComparisonStackRoles.cpp
    capi/ComparisonDataFlow.cpp
    capi/ComparisonScalarValidation.cpp
    capi/ComparisonSource.cpp
    capi/NeverDCAPIDiff.cpp
    capi/NeverDCAPILineage.cpp
    capi/ImageStrings.cpp
    capi/LLVMFunctionView.cpp
    capi/NeverDCAPICallPaths.cpp
    capi/NeverDCAPIGraph.cpp
    capi/NeverDCAPIHexDump.cpp
    capi/NeverDCAPIInfo.cpp
    capi/NeverDCAPIDyldCache.cpp
    capi/NeverDCAPILocalTypes.cpp
    capi/NeverDCAPITypeFit.cpp
    capi/LocalTypesDebugContext.cpp
    capi/SessionMsvcSource.cpp
    capi/SessionSidecar.cpp
    capi/StaticLibraryChoice.cpp
    capi/ProjectInput.cpp
    capi/NeverDCAPIOptimize.cpp
    capi/NeverDCAPIPatch.cpp
    capi/NeverDCAPISourcePatch.cpp
    capi/NeverDCAPIPersist.cpp
    capi/NeverDCAPIFunctionType.cpp
    capi/NeverDCAPISourceEdits.cpp
    capi/NeverDCAPICallTypes.cpp
    capi/NeverDCAPIStackFrame.cpp
    capi/NeverDCAPIRegisterFlow.cpp
    capi/NeverDCAPIImmediates.cpp
    capi/NeverDCAPIInstructionSearch.cpp
    capi/AnalystStackObjects.cpp
    capi/NeverDCAPIEnumValue.cpp
    capi/NeverDCAPIRoundtrip.cpp
    capi/NeverDCAPISafety.cpp
    capi/NeverDCAPISanitize.cpp
    capi/NeverDCAPISearch.cpp
    capi/NeverDCAPISigs.cpp
    capi/NeverDCAPIStringRefs.cpp
    capi/NeverDCAPISwitches.cpp
    capi/NeverDCAPISimplify.cpp
    capi/NeverDCAPISynth.cpp
    capi/NeverDCAPISymbolic.cpp
    capi/NeverDCAPIConcolic.cpp
    capi/NeverDCAPITargetConfig.cpp
    capi/NeverDCAPITranslate.cpp
    capi/NeverDCAPIUnpack.cpp
    plugin/PluginManager.cpp)

# The Python host translation units include <Python.h> unconditionally, so they
# only compile when the CPython development headers are available.  PluginManager
# guards its Python usage with NEVERD_ENABLE_PYTHON_PLUGINS and stays in the base
# set so the manager builds without a Python toolchain.
if(NEVERD_PYTHON_PLUGIN_HOST_ENABLED)
    list(APPEND NEVERD_SDK_SOURCES
        plugin/PythonPluginBridge.cpp
        plugin/PythonPluginError.cpp
        plugin/PythonPluginInterpreter.cpp
        plugin/PythonPluginMarshal.cpp
        plugin/PythonPluginRuntime.cpp)
endif()

# The instruction reference (resources/isa), embedded so a lookup reads no file
# at run time. common.json holds the labels, categories and spelling notes
# every reply uses; each other document is one instruction-set family.
set(NEVERD_ISA_HELP_DOCUMENTS common x86 arm64 arm mips riscv ppc evm sbf
    jvm dex python lua luajit luau luastack wasm cil avr m68k sparc xtensa spu)
set(NEVERD_ISA_HELP_DIR "${CMAKE_CURRENT_BINARY_DIR}/isa")
set(NEVERD_ISA_HELP_INCLUDES)
foreach(_document IN LISTS NEVERD_ISA_HELP_DOCUMENTS)
    set(_input "${PROJECT_SOURCE_DIR}/resources/isa/${_document}.json")
    set(_output "${NEVERD_ISA_HELP_DIR}/${_document}.json.inc")
    add_custom_command(
        OUTPUT "${_output}"
        COMMAND "${CMAKE_COMMAND}" "-DINPUT=${_input}" "-DOUTPUT=${_output}"
                -P "${PROJECT_SOURCE_DIR}/cmake/NeverDEmbedBytes.cmake"
        DEPENDS "${_input}" "${PROJECT_SOURCE_DIR}/cmake/NeverDEmbedBytes.cmake"
        COMMENT "Embedding the ${_document} instruction reference"
        VERBATIM)
    list(APPEND NEVERD_ISA_HELP_INCLUDES "${_output}")
endforeach()
list(APPEND NEVERD_SDK_SOURCES ${NEVERD_ISA_HELP_INCLUDES})
set_source_files_properties(capi/InstructionHelp.cpp PROPERTIES
    OBJECT_DEPENDS "${NEVERD_ISA_HELP_INCLUDES}")
set_property(SOURCE capi/InstructionHelp.cpp APPEND PROPERTY
    INCLUDE_DIRECTORIES "${NEVERD_ISA_HELP_DIR}")

# The IR reference (resources/ir), embedded the same way: ops.json holds the
# operations LowIR and MedIR share, common.json the labels, the operand
# vocabulary, the notes several operations repeat and the topics that explain
# the notation.
set(NEVERD_IR_HELP_DOCUMENTS common ops)
set(NEVERD_IR_HELP_DIR "${CMAKE_CURRENT_BINARY_DIR}/ir_help")
set(NEVERD_IR_HELP_INCLUDES)
foreach(_document IN LISTS NEVERD_IR_HELP_DOCUMENTS)
    set(_input "${PROJECT_SOURCE_DIR}/resources/ir/${_document}.json")
    set(_output "${NEVERD_IR_HELP_DIR}/ir_${_document}.json.inc")
    add_custom_command(
        OUTPUT "${_output}"
        COMMAND "${CMAKE_COMMAND}" "-DINPUT=${_input}" "-DOUTPUT=${_output}"
                -P "${PROJECT_SOURCE_DIR}/cmake/NeverDEmbedBytes.cmake"
        DEPENDS "${_input}" "${PROJECT_SOURCE_DIR}/cmake/NeverDEmbedBytes.cmake"
        COMMENT "Embedding the ${_document} IR reference"
        VERBATIM)
    list(APPEND NEVERD_IR_HELP_INCLUDES "${_output}")
endforeach()
list(APPEND NEVERD_SDK_SOURCES ${NEVERD_IR_HELP_INCLUDES})
set_source_files_properties(capi/IRHelp.cpp PROPERTIES
    OBJECT_DEPENDS "${NEVERD_IR_HELP_INCLUDES}")
set_property(SOURCE capi/IRHelp.cpp APPEND PROPERTY
    INCLUDE_DIRECTORIES "${NEVERD_IR_HELP_DIR}")

# NeverD's C support library (resources/c-support), embedded the same way:
# neverd_c_support_file() hands a caller that has only libneverd the files
# translated C links with where its `neverd.support` note names them.
set(NEVERD_C_SUPPORT_FILES
    neverd_eh.h neverd_eh_itanium.cpp neverd_eh_x86_64.S neverd_eh_aarch64.S
    neverd_eh_i386.S neverd_eh_arm.S neverd_eh_mingw_x86_64.S neverd_eh_msvc.h neverd_eh_msvc.c neverd_eh_msvc_x86_64.S
    neverd_eh_msvc_aarch64.S neverd_eh_msvc_arm.S
    neverd_go.h neverd_go.c neverd_abi.h neverd_abi_aarch64.S)
set(NEVERD_C_SUPPORT_EMBED_DIR "${CMAKE_CURRENT_BINARY_DIR}/c_support")
set(NEVERD_C_SUPPORT_INCLUDES)
foreach(_file IN LISTS NEVERD_C_SUPPORT_FILES)
    set(_input "${PROJECT_SOURCE_DIR}/resources/c-support/${_file}")
    set(_output "${NEVERD_C_SUPPORT_EMBED_DIR}/${_file}.inc")
    add_custom_command(
        OUTPUT "${_output}"
        COMMAND "${CMAKE_COMMAND}" "-DINPUT=${_input}" "-DOUTPUT=${_output}"
                -P "${PROJECT_SOURCE_DIR}/cmake/NeverDEmbedBytes.cmake"
        DEPENDS "${_input}" "${PROJECT_SOURCE_DIR}/cmake/NeverDEmbedBytes.cmake"
        COMMENT "Embedding ${_file} of the C support library"
        VERBATIM)
    list(APPEND NEVERD_C_SUPPORT_INCLUDES "${_output}")
endforeach()
list(APPEND NEVERD_SDK_SOURCES ${NEVERD_C_SUPPORT_INCLUDES})
set_source_files_properties(capi/NeverDCAPICSupport.cpp PROPERTIES
    OBJECT_DEPENDS "${NEVERD_C_SUPPORT_INCLUDES}")
set_property(SOURCE capi/NeverDCAPICSupport.cpp APPEND PROPERTY
    INCLUDE_DIRECTORIES "${NEVERD_C_SUPPORT_EMBED_DIR}")

include(${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDProjectDatabase.cmake)
neverd_add_project_database()
# What a session and the command line's light entry, which has none, both
# read of an image: its list of functions and what its debug information
# declares of them.
add_neverd_component_library(NeverDImageFunctions
    capi/DebugPrototypes.cpp
    capi/ImageFunctions.cpp
    capi/ProgramMain.cpp

    LINK_COMPONENTS
    DebugInfo
    Decode
    Fast
    IRLow
    LibC
    Loader)
add_library(neverd_shared SHARED ${NEVERD_SDK_SOURCES})
neverd_stage_notices(neverd_shared nlohmann-json "${CMAKE_SOURCE_DIR}/LICENSES/nlohmann-json/LICENSE.MIT")
if(BUILD_TESTING)
    target_sources(neverd_shared PRIVATE capi/SessionTestAccess.cpp)
endif()
# The fast route's libraries come first. A template instance that many
# objects define stays where the linker first loads it, so the instances
# the fast route runs sit beside its own code, and a run maps fewer of the
# 64 KiB windows of code the kernel maps around each page it touches.
target_link_libraries(neverd_shared PRIVATE
    NeverDFast
    NeverDLoader
    capstone_static
    NeverDDecode
    NeverDLift
    NeverDIRLow
    NeverDIR
    NeverDSigs
    NeverDLibC
    NeverDSupport
    NeverDDebugInfo
    NeverDImageFunctions
    NeverDPipeline)
if(NEVERD_ENABLE_WEB_ANALYSIS)
    target_sources(neverd_shared PRIVATE capi/TauriInitializer.cpp)
    target_link_libraries(neverd_shared PRIVATE NeverDWeb)
    set_source_files_properties(capi/NeverDCAPIWeb.cpp capi/ArtifactInspection.cpp PROPERTIES
        COMPILE_DEFINITIONS NEVERD_ENABLE_WEB_ANALYSIS=1)
endif()

# The Objective-C source proof includes many bounded replay templates. Its
# Release MSVC object can exceed standard COFF's section-count limit (C1128).
if(MSVC)
    set_source_files_properties(capi/NeverDCAPIObjC.cpp PROPERTIES
        COMPILE_OPTIONS /bigobj)
endif()

target_include_directories(neverd_shared
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
            "$<TARGET_PROPERTY:capstone_static,SOURCE_DIR>/arch/X86"
    PUBLIC  ${CMAKE_SOURCE_DIR}/include
            ${LLVM_INCLUDE_DIRS}
            $<TARGET_PROPERTY:capstone_static,INTERFACE_INCLUDE_DIRECTORIES>)

target_compile_features(neverd_shared PUBLIC cxx_std_20)

# PRIVATE: all component libraries and LLVM are linked into the dylib but
# NOT propagated to consumers.  This prevents LLVM PassManager templates
# from being instantiated in consumer executables, which on macOS causes
# dyld weak_def coalescing to split AnalysisKey identity and crash the
# pass pipeline.
#
# Tools that need LLVM command-line infra (InitLLVM, cl::opt, WithColor)
# resolve those symbols from libneverd.dylib at link time.
target_link_libraries(neverd_shared PRIVATE
    NeverDProjectDatabase
    NeverDPatch
    NeverDBackendC
    NeverDBackendSwift
    NeverDBackendLLVM
    NeverDCodeGen
    NeverDAArch64UnwindRecovery
    NeverDObjectInspector
    NeverDJVMRecovery
    NeverDModel
    NeverDPythonRecovery
    NeverDDalvik
    NeverDLuaRecovery
    NeverDPassIR
    NeverDPassMIR
    NeverDModules
    NeverDSolver
    NeverDSymbolic
    NeverDConcolic
    NeverDSafety
    NeverDTranslate
    NeverDDiff
    NeverDSBF
    NeverDTypes
    NeverDUnpack
    ${CMAKE_DL_LIBS}
    ${NEVERD_COMMON_LIBS})

if(NEVERD_ENABLE_CPU_EMULATION OR NEVERD_ENABLE_DRIVER_EMULATION)
    target_link_libraries(neverd_shared PRIVATE NeverDEmulationCPU NeverDEmulationProcess
        NeverDEmulationWorkload NeverDEmulationLinuxSupervisor)
    target_compile_definitions(neverd_shared PRIVATE
        NEVERD_ENABLE_CPU_EMULATION=1)
endif()

if(NEVERD_ENABLE_DRIVER_EMULATION)
    target_link_libraries(neverd_shared PRIVATE NeverDEmulation)
    target_compile_definitions(neverd_shared PRIVATE
        NEVERD_ENABLE_DRIVER_EMULATION=1)
endif()

if(NEVERD_PYTHON_PLUGIN_HOST_ENABLED)
    set(_neverd_python_host Python3::Python)
    get_target_property(_neverd_python_type Python3::Python TYPE)
    if(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND CMAKE_VERSION VERSION_GREATER_EQUAL 3.24
       AND _neverd_python_type STREQUAL "SHARED_LIBRARY"
       AND (NOT CMAKE_OSX_DEPLOYMENT_TARGET OR CMAKE_OSX_DEPLOYMENT_TARGET VERSION_GREATER_EQUAL 15))
        # Plain decompilation never calls CPython. Let dyld initialize the
        # embedded runtime on first use by the Python plugin host.
        include(CheckCXXSourceCompiles)
        include(CMakePushCheckState)
        cmake_push_check_state(RESET)
        # The linker only warns when the implicit deployment target is too old.
        set(CMAKE_REQUIRED_LINK_OPTIONS "LINKER:-fatal_warnings,-delay-lm")
        check_cxx_source_compiles("int main() { return 0; }" NEVERD_LINKER_HAS_DELAY_INIT)
        cmake_pop_check_state()
        # ld also writes the install name into the delay helper. Unlike
        # LC_LOAD_DYLIB this copy cannot be relocated by install_name_tool.
        get_target_property(_neverd_python_library Python3::Python IMPORTED_LOCATION)
        if(_neverd_python_library)
            execute_process(COMMAND otool -D "${_neverd_python_library}"
                OUTPUT_VARIABLE _neverd_python_id)
        endif()
        if(NEVERD_LINKER_HAS_DELAY_INIT AND _neverd_python_id MATCHES "\n@rpath/")
            set(CMAKE_CXX_LINK_LIBRARY_USING_neverd_delay_init_SUPPORTED TRUE)
            set(CMAKE_CXX_LINK_LIBRARY_USING_neverd_delay_init "LINKER:-delay_library,<LIBRARY>")
            set(_neverd_python_host "$<LINK_LIBRARY:neverd_delay_init,Python3::Python>")
        endif()
    endif()
    if(WIN32 AND _neverd_python_type STREQUAL "SHARED_LIBRARY")
        # The Python found by CMake can be the host x64 runtime when the ARM64
        # engine is cross-compiled. Stage a DLL whose PE machine matches the
        # target, falling back to the matching embeddable runtime.
        set(_neverd_python_dll_dirs)
        foreach(_neverd_python_dir IN LISTS NEVERD_WINDOWS_PYTHON_RUNTIME_DIRS)
            list(APPEND _neverd_python_dll_dirs --search-dir "${_neverd_python_dir}")
        endforeach()
        if(NEVERD_DESKTOP_PYTHON_RUNTIME)
            list(APPEND _neverd_python_dll_dirs --search-dir "${NEVERD_DESKTOP_PYTHON_RUNTIME}")
        endif()
        set(_neverd_python_target "${CMAKE_SYSTEM_PROCESSOR}")
        # The compiler identifies the Windows target when cross-compiling.
        if(CMAKE_CXX_COMPILER_ARCHITECTURE_ID)
            set(_neverd_python_target "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}")
        endif()
        add_custom_command(TARGET neverd_shared POST_BUILD
            COMMAND "${Python3_EXECUTABLE}" -I
                "${CMAKE_CURRENT_SOURCE_DIR}/../../scripts/stage_windows_python_dll.py"
                --target "${_neverd_python_target}"
                --source "$<TARGET_FILE:Python3::Python>"
                --destination "$<TARGET_FILE_DIR:neverd_shared>"
                ${_neverd_python_dll_dirs}
            COMMENT "Staging the embedded CPython runtime DLL next to NeverD"
            VERBATIM)
    endif()
    target_link_libraries(neverd_shared PRIVATE ${_neverd_python_host})
    target_compile_definitions(neverd_shared PRIVATE
        NEVERD_ENABLE_PYTHON_PLUGINS=1
        NEVERD_PYTHON_SDK_VERSION="${PROJECT_VERSION}")
endif()

# The aggregate IR archive and its subcomponent archives reference each other.
# GNU-style linkers scan a static archive only once unless the archives are in
# a rescan group, which otherwise leaves symbols such as NdType::str unresolved
# in libneverd.so.
if(UNIX AND NOT APPLE)
    get_property(_neverd_component_libs GLOBAL PROPERTY NEVERD_COMPONENT_LIBS)
    target_link_libraries(neverd_shared PRIVATE
        "-Wl,--start-group"
        ${_neverd_component_libs}
        "-Wl,--end-group")
endif()

# Calls inside libneverd reach its own functions directly rather than through
# the PLT, as they do on macOS and Windows; the indirection cost an ELF build
# up to a tenth of its decompile time.  What LLVM's support library defines
# stays preemptible: a program that links it statically next to libneverd, as
# the neverd CLI does, exports its own copies and keeps the one instance of
# LLVM's process-wide state: the command-line option registry, the fatal
# error handler, the standard streams and the timers.  The library is shared
# as a whole, functions and data alike, for the two sides would otherwise each
# keep a state of their own, and LLVM tells a floating-point format and the
# class of an error by the address of an object.  The classes of errors that
# its other libraries define are shared as well.  Every other symbol binds
# here: the functions that programs export over libneverd's are template
# instances and stateless helpers compiled from the same sources, and GNU ld
# binds the data outside such a list too, where lld leaves it preemptible.
# This needs GNU ld 2.35 or lld 14.
if(UNIX AND NOT APPLE AND CMAKE_NM AND TARGET LLVMSupport)
    set(_neverd_probe_symbols "${CMAKE_CURRENT_BINARY_DIR}/probe-symbols.list")
    file(WRITE "${_neverd_probe_symbols}" "{ main; };\n")
    include(CheckCXXSourceCompiles)
    set(CMAKE_REQUIRED_LINK_OPTIONS
        "LINKER:-Bsymbolic-functions"
        "LINKER:--export-dynamic-symbol-list=${_neverd_probe_symbols}")
    check_cxx_source_compiles("int main() { return 0; }"
        NEVERD_LINKER_BINDS_OWN_FUNCTIONS)
    unset(CMAKE_REQUIRED_LINK_OPTIONS)
    if(NEVERD_LINKER_BINDS_OWN_FUNCTIONS)
        set(_neverd_preemptible_symbols
            "${CMAKE_CURRENT_BINARY_DIR}/preemptible-symbols-$<CONFIG>.list")
        set(_neverd_symbol_list_script
            "${PROJECT_SOURCE_DIR}/cmake/NeverDWriteSymbolList.cmake")
        add_custom_command(OUTPUT "${_neverd_preemptible_symbols}"
            COMMAND "${CMAKE_COMMAND}" "-DNM=${CMAKE_NM}"
                    "-DLIBRARY=$<TARGET_FILE:LLVMSupport>"
                    "-DEXTRA=_ZN4llvm*2IDE"
                    "-DOUTPUT=${_neverd_preemptible_symbols}"
                    -P "${_neverd_symbol_list_script}"
            DEPENDS LLVMSupport "${_neverd_symbol_list_script}"
            COMMENT "Listing the symbols of LLVM's support library" VERBATIM)
        add_custom_target(neverd_sdk_preemptible_symbols
            DEPENDS "${_neverd_preemptible_symbols}")
        add_dependencies(neverd_shared neverd_sdk_preemptible_symbols)
        target_link_options(neverd_shared PRIVATE
            "LINKER:-Bsymbolic-functions"
            "LINKER:--export-dynamic-symbol-list=${_neverd_preemptible_symbols}")
        set_property(TARGET neverd_shared APPEND PROPERTY
            LINK_DEPENDS "${_neverd_preemptible_symbols}")
    endif()
endif()

neverd_shorten_elf_start(neverd_shared)

# On ELF the initializers already sit together in .text.startup, but the
# llvm::cl templates they call are spread over .text, and each start maps
# the fault-around window of every page it touches. text-section-order.ld
# places them right after the initializers. This needs GNU ld 2.43; other
# linkers keep their order.
if(UNIX AND NOT APPLE)
    set(_neverd_text_order "${CMAKE_CURRENT_SOURCE_DIR}/text-section-order.ld")
    include(CheckCXXSourceCompiles)
    set(CMAKE_REQUIRED_LINK_OPTIONS
        "LINKER:--section-ordering-file=${_neverd_text_order}")
    check_cxx_source_compiles("int main() { return 0; }"
        NEVERD_LINKER_ORDERS_SECTIONS)
    unset(CMAKE_REQUIRED_LINK_OPTIONS)
    if(NEVERD_LINKER_ORDERS_SECTIONS)
        target_link_options(neverd_shared PRIVATE
            "LINKER:--section-ordering-file=${_neverd_text_order}")
        set_property(TARGET neverd_shared APPEND PROPERTY
            LINK_DEPENDS "${_neverd_text_order}")
    endif()
endif()

# Keep LLVM's C++ initializer code close together so dyld can execute the
# existing initializer sequence with fewer file-backed text pages.
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND CMAKE_NM)
    set(_neverd_init_libs ${LLVM_LIBS})
    foreach(_lib IN LISTS LLVM_LIBS)
        if(TARGET "${_lib}")
            get_target_property(_deps ${_lib} INTERFACE_LINK_LIBRARIES)
            list(APPEND _neverd_init_libs ${_deps})
        endif()
    endforeach()
    list(REMOVE_DUPLICATES _neverd_init_libs)
    set(_neverd_init_archives)
    foreach(_lib IN LISTS _neverd_init_libs)
        if(_lib MATCHES "^LLVM" AND TARGET "${_lib}")
            get_target_property(_type ${_lib} TYPE)
            if(_type STREQUAL "STATIC_LIBRARY")
                list(APPEND _neverd_init_archives "$<TARGET_FILE:${_lib}>")
            endif()
        endif()
    endforeach()
    if(_neverd_init_archives)
        set(_neverd_init_tool "${PROJECT_SOURCE_DIR}/scripts/macos_sdk_init_order.py")
        set(_neverd_init_order "${CMAKE_CURRENT_BINARY_DIR}/sdk-initializers-$<CONFIG>.order")
        add_custom_command(OUTPUT "${_neverd_init_order}"
            COMMAND "${Python3_EXECUTABLE}" "${_neverd_init_tool}" "${CMAKE_NM}"
                    "${_neverd_init_order}" ${_neverd_init_archives}
            DEPENDS "${_neverd_init_tool}" ${_neverd_init_archives}
            COMMENT "Ordering SDK initializer code" VERBATIM)
        add_custom_target(neverd_sdk_init_order DEPENDS "${_neverd_init_order}")
        add_dependencies(neverd_shared neverd_sdk_init_order)
        target_link_options(neverd_shared PRIVATE "LINKER:-order_file,${_neverd_init_order}")
        set_property(TARGET neverd_shared APPEND PROPERTY LINK_DEPENDS "${_neverd_init_order}")
    endif()
endif()

# On macOS, shared-backed frontends resolve LLVM support APIs from libneverd.
# Static archives only contribute referenced objects, so force the complete
# support archive into the dylib (notably InitLLVM and the single command-line
# registry).
if(APPLE AND TARGET LLVMSupport)
    get_target_property(_neverd_llvm_support_type LLVMSupport TYPE)
    if(_neverd_llvm_support_type STREQUAL "STATIC_LIBRARY")
        target_link_options(neverd_shared PRIVATE
            "LINKER:-force_load,$<TARGET_FILE:LLVMSupport>")
    endif()
endif()

target_compile_definitions(neverd_shared PRIVATE NEVERD_EXPORTS)
neverd_own_task_scheduler(neverd_shared)
# A Zstandard inside the library stays its own in a process that has another.
if(NEVERD_ZSTD_ARCHIVE_IN_SHARED_LIBRARY)
  get_filename_component(_neverd_zstd_archive "${NEVERD_ZSTD_ARCHIVE}" NAME)
  target_link_options(neverd_shared PRIVATE
    "LINKER:--exclude-libs,${_neverd_zstd_archive}")
  # Web analysis brings the same notices.
  if(NOT NEVERD_ENABLE_WEB_ANALYSIS)
    neverd_stage_notices(neverd_shared zstd "${CMAKE_SOURCE_DIR}/LICENSES/zstd")
    install(DIRECTORY "${CMAKE_SOURCE_DIR}/LICENSES/zstd/"
            DESTINATION share/neverd/licenses/zstd)
  endif()
endif()
neverd_stage_performance_notices(neverd_shared)

set_target_properties(neverd_shared PROPERTIES
    OUTPUT_NAME "neverd"
    FOLDER "NeverD/Lib")

if(APPLE)
    set_target_properties(neverd_shared PROPERTIES
        INSTALL_RPATH "@loader_path")
elseif(UNIX)
    set_target_properties(neverd_shared PROPERTIES
        INSTALL_RPATH "$ORIGIN")
endif()

# Copy public SDK headers alongside the output binaries.  Keep the historical
# flat entry points, and also preserve the include hierarchy used by every
# header so consumers can compile with `-I<libneverd_dir>/sdk` without reaching
# back into the source tree, including with multi-configuration generators.
set(NEVERD_SDK_HEADERS
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPIBytePatch.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPIWeb.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPIBytecode.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPI.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPICPU.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPICSupport.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPIX87.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPIInstructionHelp.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPIIRHelp.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPIContinuation.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPIProcess.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPITypes.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPISession.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPIDisasm.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPIDevirtualize.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPIDiff.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPIEmulation.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPIFast.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPIExecution.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPIQuery.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPILineage.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPILocalTypes.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPIModules.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPISymbolic.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPISafety.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPIPatch.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPIPersist.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPISigs.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPIPlugin.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPIObjectInspector.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPIOptimize.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPISimplify.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPISynth.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPITranslate.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDCAPIUnpack.h
    ${CMAKE_SOURCE_DIR}/include/neverd/sdk/NeverDPlugin.h)

set(NEVERD_STAGED_SDK_DIRECTORY
    "$<TARGET_FILE_DIR:neverd_shared>/sdk")

add_custom_command(TARGET neverd_shared POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory
        "${NEVERD_STAGED_SDK_DIRECTORY}"
    COMMAND ${CMAKE_COMMAND} -E make_directory
        "${NEVERD_STAGED_SDK_DIRECTORY}/neverd/sdk"
    COMMAND ${CMAKE_COMMAND} -E make_directory
        "${NEVERD_STAGED_SDK_DIRECTORY}/neverd"
    COMMAND ${CMAKE_COMMAND} -E make_directory
        "${NEVERD_STAGED_SDK_DIRECTORY}/neverd/emulation"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${NEVERD_SDK_HEADERS}
        "${NEVERD_STAGED_SDK_DIRECTORY}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${NEVERD_SDK_HEADERS}
        "${NEVERD_STAGED_SDK_DIRECTORY}/neverd/sdk"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/include/neverd/OutputLanguages.def"
        "${NEVERD_STAGED_SDK_DIRECTORY}/neverd"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/include/neverd/emulation/DriverScenarioLimits.def"
        "${CMAKE_SOURCE_DIR}/include/neverd/emulation/ExecutionInputLimits.def"
        "${CMAKE_SOURCE_DIR}/include/neverd/emulation/ExecutionReport.def"
        "${CMAKE_SOURCE_DIR}/include/neverd/emulation/ProcessReport.def"
        "${NEVERD_STAGED_SDK_DIRECTORY}/neverd/emulation"
    COMMAND ${CMAKE_COMMAND} -E make_directory
        "${NEVERD_STAGED_SDK_DIRECTORY}/neverd/modules"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/include/neverd/modules/ModuleInputLimits.def"
        "${NEVERD_STAGED_SDK_DIRECTORY}/neverd/modules"
    COMMAND ${CMAKE_COMMAND} -E make_directory
        "${NEVERD_STAGED_SDK_DIRECTORY}/neverd/unpack"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/include/neverd/unpack/Unpack.def"
        "${NEVERD_STAGED_SDK_DIRECTORY}/neverd/unpack"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/LICENSE"
        "${CMAKE_SOURCE_DIR}/NOTICE"
        "${CMAKE_SOURCE_DIR}/THIRD_PARTY_NOTICES.md"
        "${NEVERD_STAGED_SDK_DIRECTORY}"
    COMMENT "Copying SDK headers and legal notices next to libneverd")

if(NEVERD_ENABLE_CPU_EMULATION OR NEVERD_ENABLE_DRIVER_EMULATION)
  foreach(_neverd_bionic_notices_dir
      "$<TARGET_FILE_DIR:neverd_shared>/licenses/android-bionic"
      "${NEVERD_STAGED_SDK_DIRECTORY}/licenses/android-bionic")
    add_custom_command(TARGET neverd_shared POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_directory
          "${CMAKE_SOURCE_DIR}/LICENSES/android-bionic"
          "${_neverd_bionic_notices_dir}"
      COMMENT "Copying pinned Android error catalog notices"
      VERBATIM)
  endforeach()
  install(DIRECTORY "${CMAKE_SOURCE_DIR}/LICENSES/android-bionic/"
    DESTINATION share/neverd/licenses/android-bionic)
endif()

foreach(_neverd_sqlite_notices_dir
    "$<TARGET_FILE_DIR:neverd_shared>/licenses/sqlite"
    "${NEVERD_STAGED_SDK_DIRECTORY}/licenses/sqlite")
  add_custom_command(TARGET neverd_shared POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${_neverd_sqlite_notices_dir}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${CMAKE_SOURCE_DIR}/LICENSES/sqlite/SOURCE.md" "${_neverd_sqlite_notices_dir}")
endforeach()

foreach(_neverd_windows_type_notices_dir
    "$<TARGET_FILE_DIR:neverd_shared>/licenses/windows-types"
    "${NEVERD_STAGED_SDK_DIRECTORY}/licenses/windows-types")
  add_custom_command(TARGET neverd_shared POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory
        "${_neverd_windows_type_notices_dir}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/LICENSES/mingw-w64-headers.txt"
        "${CMAKE_SOURCE_DIR}/LICENSES/phnt.txt"
        "${CMAKE_SOURCE_DIR}/LICENSES/reactos-ddk.txt"
        "${_neverd_windows_type_notices_dir}"
    COMMENT "Copying Windows type library notices"
    VERBATIM)
endforeach()

if(NEVERD_WINDOWS_TYPES_DIRECTORY)
  foreach(_neverd_microsoft_type_dir
      "$<TARGET_FILE_DIR:neverd_shared>" "${NEVERD_STAGED_SDK_DIRECTORY}")
  add_custom_command(TARGET neverd_shared POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${NEVERD_WINDOWS_TYPES_DIRECTORY}/licenses"
        "${_neverd_microsoft_type_dir}/licenses/microsoft-windows-types"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_BINARY_DIR}/neverd-windows-types-inputs.json"
        "${_neverd_microsoft_type_dir}/neverd-windows-types-inputs.json"
    COMMENT "Copying the local Microsoft type library provenance and notices"
    VERBATIM)
  endforeach()
endif()

if(NEVERD_ENABLE_Z3)
  foreach(_neverd_z3_notices_dir
      "$<TARGET_FILE_DIR:neverd_shared>/licenses/z3"
      "${NEVERD_STAGED_SDK_DIRECTORY}/licenses/z3")
    add_custom_command(TARGET neverd_shared POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E make_directory "${_neverd_z3_notices_dir}"
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
          "${CMAKE_SOURCE_DIR}/LICENSES/Z3.txt"
          "${_neverd_z3_notices_dir}/LICENSE.txt"
      VERBATIM)
  endforeach()
endif()

if(NEVERD_ENABLE_WEB_ANALYSIS)
  set(_neverd_web_notice_sets bun node asar whatwg ada zstd)
  if(NEVERD_ENABLE_WEB_ASAR)
    list(APPEND _neverd_web_notice_sets icu)
  endif()
  foreach(_neverd_web_notice_set IN LISTS _neverd_web_notice_sets)
    foreach(_neverd_web_notices_dir
        "$<TARGET_FILE_DIR:neverd_shared>/licenses/${_neverd_web_notice_set}"
        "${NEVERD_STAGED_SDK_DIRECTORY}/licenses/${_neverd_web_notice_set}")
      add_custom_command(TARGET neverd_shared POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_SOURCE_DIR}/LICENSES/${_neverd_web_notice_set}"
            "${_neverd_web_notices_dir}"
        COMMENT "Copying web analysis dependency and format reference notices"
        VERBATIM)
    endforeach()
  endforeach()
endif()

if(NEVERD_ENABLE_WEB_ANALYSIS AND NEVERD_ENABLE_WEB_JAVASCRIPT)
  foreach(_neverd_webpack_notices_dir
      "$<TARGET_FILE_DIR:neverd_shared>/licenses/webpack"
      "${NEVERD_STAGED_SDK_DIRECTORY}/licenses/webpack")
    add_custom_command(TARGET neverd_shared POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_directory
          "${CMAKE_SOURCE_DIR}/LICENSES/webpack"
          "${_neverd_webpack_notices_dir}"
      COMMENT "Copying bundle profile reference license"
      VERBATIM)
  endforeach()
  foreach(_neverd_hermes_notices_dir
      "$<TARGET_FILE_DIR:neverd_shared>/licenses/hermes"
      "${NEVERD_STAGED_SDK_DIRECTORY}/licenses/hermes")
    add_custom_command(TARGET neverd_shared POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_directory
          "${CMAKE_SOURCE_DIR}/LICENSES/hermes"
          "${_neverd_hermes_notices_dir}"
      COMMENT "Copying embedded JavaScript parser dependency notices"
      VERBATIM)
  endforeach()
endif()

if(NEVERD_ENABLE_DRIVER_EMULATION)
  # The production library now contains Unicorn. Preserve the dependency's
  # original notices both beside binaries and inside the staged SDK.
  foreach(_neverd_unicorn_notices_dir
      "$<TARGET_FILE_DIR:neverd_shared>/licenses/unicorn"
      "${NEVERD_STAGED_SDK_DIRECTORY}/licenses/unicorn")
    add_custom_command(TARGET neverd_shared POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E make_directory
          "${_neverd_unicorn_notices_dir}/qemu"
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
          "${CMAKE_SOURCE_DIR}/third_party/unicorn/COPYING"
          "${CMAKE_SOURCE_DIR}/third_party/unicorn/COPYING.LGPL2"
          "${CMAKE_SOURCE_DIR}/third_party/unicorn/COPYING_GLIB"
          "${CMAKE_SOURCE_DIR}/third_party/unicorn/AUTHORS.TXT"
          "${CMAKE_SOURCE_DIR}/third_party/unicorn/CREDITS.TXT"
          "${CMAKE_SOURCE_DIR}/third_party/unicorn/THIRD_PARTY_NOTICES.md"
          "${_neverd_unicorn_notices_dir}"
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
          "${CMAKE_SOURCE_DIR}/third_party/unicorn/qemu/LICENSE"
          "${CMAKE_SOURCE_DIR}/third_party/unicorn/qemu/COPYING"
          "${CMAKE_SOURCE_DIR}/third_party/unicorn/qemu/COPYING.LIB"
          "${_neverd_unicorn_notices_dir}/qemu"
      COMMENT "Copying Unicorn dependency notices"
      VERBATIM)
  endforeach()
endif()

if(NEVERD_PYTHON_PLUGIN_HOST_ENABLED)
  set(NEVERD_PYTHON_SDK_ROOT_FILES
    "${CMAKE_SOURCE_DIR}/pluginsdk/python/LICENSE"
    "${CMAKE_SOURCE_DIR}/pluginsdk/python/NOTICE"
    "${CMAKE_SOURCE_DIR}/pluginsdk/python/README.md"
    "${CMAKE_SOURCE_DIR}/pluginsdk/python/pyproject.toml")
  set(NEVERD_PYTHON_SDK_PACKAGE_FILES
    "${CMAKE_SOURCE_DIR}/pluginsdk/python/neverd_plugin/__init__.py"
    "${CMAKE_SOURCE_DIR}/pluginsdk/python/neverd_plugin/_version.py"
    "${CMAKE_SOURCE_DIR}/pluginsdk/python/neverd_plugin/_limits.py"
    "${CMAKE_SOURCE_DIR}/pluginsdk/python/neverd_plugin/abi.py"
    "${CMAKE_SOURCE_DIR}/pluginsdk/python/neverd_plugin/api.py"
    "${CMAKE_SOURCE_DIR}/pluginsdk/python/neverd_plugin/architecture.py"
    "${CMAKE_SOURCE_DIR}/pluginsdk/python/neverd_plugin/bytecode.py"
    "${CMAKE_SOURCE_DIR}/pluginsdk/python/neverd_plugin/execution.py"
    "${CMAKE_SOURCE_DIR}/pluginsdk/python/neverd_plugin/ffi.py"
    "${CMAKE_SOURCE_DIR}/pluginsdk/python/neverd_plugin/lineage.py"
    "${CMAKE_SOURCE_DIR}/pluginsdk/python/neverd_plugin/py.typed")
  set(NEVERD_PYTHON_SDK_EXAMPLE_FILES
    "${CMAKE_SOURCE_DIR}/pluginsdk/python/examples/analysis_report.py"
    "${CMAKE_SOURCE_DIR}/pluginsdk/python/examples/external_bytecode.py"
    "${CMAKE_SOURCE_DIR}/pluginsdk/python/examples/minimal.py"
    "${CMAKE_SOURCE_DIR}/pluginsdk/python/examples/semantic_optimizer.py"
    "${CMAKE_SOURCE_DIR}/pluginsdk/python/examples/tiny_arch.py")
  add_custom_target(neverd-python-plugin-sdk
    COMMAND ${CMAKE_COMMAND} -E make_directory
        "${NEVERD_STAGED_SDK_DIRECTORY}/python"
    COMMAND ${CMAKE_COMMAND} -E make_directory
        "${NEVERD_STAGED_SDK_DIRECTORY}/python/neverd_plugin"
    COMMAND ${CMAKE_COMMAND} -E make_directory
        "${NEVERD_STAGED_SDK_DIRECTORY}/python/examples"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${NEVERD_PYTHON_SDK_ROOT_FILES}
        "${NEVERD_STAGED_SDK_DIRECTORY}/python"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${NEVERD_PYTHON_SDK_PACKAGE_FILES}
        "${NEVERD_STAGED_SDK_DIRECTORY}/python/neverd_plugin"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${NEVERD_PYTHON_SDK_EXAMPLE_FILES}
        "${NEVERD_STAGED_SDK_DIRECTORY}/python/examples"
    COMMENT "Copying Python plugin SDK next to libneverd")
  add_dependencies(neverd_shared neverd-python-plugin-sdk)
endif()
