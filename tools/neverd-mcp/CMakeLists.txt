cmake_minimum_required(VERSION 3.24)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(NeverDMCP LANGUAGES C CXX)
  include(CTest)
endif()

if(NOT TARGET neverd_worker_engine)
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../neverd-worker" worker)
endif()
find_package(Threads REQUIRED)
if(NOT TARGET neverd_source_reading)
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../common/reading" reading)
endif()

# The external protocol; tests run it with a fake query backend.
# This directory is on the include path, so no header here may share a
# standard header's name: case-insensitive file systems (macOS, Windows)
# would resolve <stdio.h> to a Stdio.h.
add_library(neverd_mcp_protocol STATIC Server.cpp StdioTransport.cpp ClientSetup.cpp)
target_compile_features(neverd_mcp_protocol PUBLIC cxx_std_20)
target_include_directories(neverd_mcp_protocol PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../include")
target_link_libraries(neverd_mcp_protocol PUBLIC neverd_binary_queries Threads::Threads)
add_executable(neverd-mcp Main.cpp FileEngine.cpp FileEndpoint.cpp)
if(WIN32)
  target_link_libraries(neverd-mcp PRIVATE ws2_32 shell32 ole32)
endif()
target_link_libraries(neverd-mcp PRIVATE neverd_mcp_protocol neverd_worker_engine)
if(MINGW)
  target_link_options(neverd-mcp PRIVATE -municode)
endif()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDMimalloc.cmake")
neverd_link_mimalloc(neverd-mcp COMPONENT NeverDDesktop)
set_target_properties(neverd-mcp PROPERTIES
  INSTALL_RPATH "$ORIGIN/../lib;@loader_path/../lib")
set(CMAKE_INSTALL_DEFAULT_COMPONENT_NAME NeverDDesktop)
install(TARGETS neverd-mcp RUNTIME DESTINATION bin)
neverd_stage_json_notice(neverd-mcp)

if(BUILD_TESTING OR NEVERD_BUILD_TESTS)
  add_executable(neverd-mcp-tests tests/ProtocolTests.cpp tests/ReadingTests.cpp tests/AttachTests.cpp tests/SetupTests.cpp tests/Main.cpp)
  target_link_libraries(neverd-mcp-tests PRIVATE neverd_mcp_protocol)
  add_test(NAME NeverDMCP COMMAND neverd-mcp-tests)
  set_tests_properties(NeverDMCP PROPERTIES TIMEOUT 60 LABELS "mcp")
  # The process test reads real decompilation: a build against a mock
  # engine, such as the workbench's CI fixture, leaves it out.
  if(NOT DEFINED NEVERD_WORKER_REAL_ENGINE_TESTS OR NEVERD_WORKER_REAL_ENGINE_TESTS)
    add_executable(neverd-mcp-process-tests tests/ProcessTests.cpp)
    target_link_libraries(neverd-mcp-process-tests PRIVATE neverd_tool_json)
    add_dependencies(neverd-mcp-process-tests neverd-mcp)
    add_test(NAME NeverDMCPProcess COMMAND neverd-mcp-process-tests "$<TARGET_FILE:neverd-mcp>")
    set_tests_properties(NeverDMCPProcess PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77 LABELS "mcp")
    # An imported engine has independent build flags and may predate the solver.
    get_target_property(_imported neverd_shared IMPORTED)
    if(NOT _imported OR NEVERD_WORKER_REAL_ENGINE_TESTS)
      target_sources(neverd-mcp-tests PRIVATE tests/EngineBackendTests.cpp)
      # The MSVC build trims the checkout prefix from __FILE__.
      file(REAL_PATH "../../unittests/symbolic/fixtures/entry_notype_elf_x64" _entry_fixture)
      target_compile_definitions(neverd-mcp-tests PRIVATE
        TEST_ENTRY_FIXTURE="${_entry_fixture}")
      target_link_libraries(neverd-mcp-tests PRIVATE neverd_worker_engine)
    endif()
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
      add_test(NAME NeverDMCPSharedFile COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/shared_sessions.py" "$<TARGET_FILE:neverd-mcp>")
      set_tests_properties(NeverDMCPSharedFile PROPERTIES TIMEOUT 90 LABELS "mcp")
    endif()
    if(Python3_Interpreter_FOUND AND (NOT _imported OR NEVERD_WORKER_REAL_ENGINE_TESTS))
      set(_guest_options --guest disabled)
      if(_imported)
        # Local CMake flags say nothing about a separately built SDK's guests.
        # Still exercise the solver and the other image-independent queries.
        set(_guest_options --guest skip)
      elseif(NEVERD_ENABLE_CPU_EMULATION OR NEVERD_ENABLE_DRIVER_EMULATION)
        if(NEVERD_EMULATION_BACKEND_UNICORN)
          set(_guest_options --guest unicorn)
        else()
          set(_guest_options --guest skip)
        endif()
      endif()
      add_dependencies(neverd-mcp-process-tests neverd-worker)
      add_test(NAME NeverDMCPAnalysisQueries COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/analysis_queries.py"
        "$<TARGET_FILE:neverd-mcp>" --worker "$<TARGET_FILE:neverd-worker>" ${_guest_options})
      set_tests_properties(NeverDMCPAnalysisQueries PROPERTIES TIMEOUT 120 LABELS "mcp")
    endif()
  endif()
endif()
