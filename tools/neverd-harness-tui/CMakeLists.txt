cmake_minimum_required(VERSION 3.24)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(NeverDHarnessTui VERSION 0.1.0 LANGUAGES CXX)
  set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
  include(CTest)
endif()

find_package(Qt6 6.12 REQUIRED COMPONENTS Core LinguistTools)
qt_standard_project_setup(REQUIRES 6.12)
include(FetchContent)
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
set(FTXUI_ENABLE_INSTALL OFF)
set(BUILD_SHARED_LIBS OFF)
set(CMAKE_AUTOMOC OFF)
set(CMAKE_AUTOUIC OFF)
FetchContent_Declare(ftxui
  URL https://codeload.github.com/ArthurSonzogni/FTXUI/tar.gz/refs/tags/v6.1.9
  URL_HASH SHA256=45819c1e54914783d4a1ca5633885035d74146778a1f74e1213cdb7b76340e71
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(ftxui)
include(cmake/FtxuiPaste.cmake)
set(CMAKE_AUTOMOC ON)

set(harness_dir "${CMAKE_CURRENT_SOURCE_DIR}/../neverd-harness")
qt_add_executable(neverd-harness-tui main.cpp Terminal.cpp
  "${harness_dir}/client/HarnessProcess.cpp" "${harness_dir}/client/WorkspaceClient.cpp"
  "${harness_dir}/platform/AppPaths.cpp" "${harness_dir}/platform/Translation.cpp"
  "${harness_dir}/platform/WorkbenchSettings.cpp")
set_target_properties(neverd-harness-tui PROPERTIES WIN32_EXECUTABLE FALSE MACOSX_BUNDLE FALSE)
target_compile_features(neverd-harness-tui PRIVATE cxx_std_20)
target_include_directories(neverd-harness-tui PRIVATE "${harness_dir}"
  "${CMAKE_CURRENT_SOURCE_DIR}/../neverd-gui/app")
target_link_libraries(neverd-harness-tui PRIVATE Qt6::Core ftxui::component)
qt_add_lrelease(TS_FILES "${CMAKE_CURRENT_SOURCE_DIR}/i18n/neverd-harness-tui_zh_CN.ts"
  LRELEASE_TARGET neverd-harness-tui-ui-lrelease QM_FILES_OUTPUT_VARIABLE terminal_qm)
qt_add_resources(neverd-harness-tui terminal_translations PREFIX "/i18n"
  BASE "${CMAKE_CURRENT_BINARY_DIR}" FILES ${terminal_qm})
if(TARGET neverd-harness)
  target_link_libraries(neverd-harness-tui PRIVATE neverd-harness-model-defaults
    neverd-harness-translations)
  add_dependencies(neverd-harness-tui neverd-harness)
else()
  # An independent terminal build can use an already installed Harness CLI.
  target_sources(neverd-harness-tui PRIVATE "${harness_dir}/models/ModelDefaults.cpp")
  qt_add_resources(neverd-harness-tui harness_model_defaults PREFIX "/harness"
    BASE "${harness_dir}" FILES "${harness_dir}/models/models.json")
  file(GLOB harness_catalogs CONFIGURE_DEPENDS "${harness_dir}/i18n/*.ts")
  qt_add_lrelease(TS_FILES ${harness_catalogs} QM_FILES_OUTPUT_VARIABLE harness_qm)
  qt_add_resources(neverd-harness-tui harness_translations PREFIX "/i18n"
    BASE "${CMAKE_CURRENT_BINARY_DIR}" FILES ${harness_qm})
endif()
if(MSVC)
  target_compile_options(neverd-harness-tui PRIVATE /utf-8 /W4)
endif()
if(APPLE)
  set_property(TARGET neverd-harness-tui PROPERTY INSTALL_RPATH
    "@loader_path/../NeverD Harness.app/Contents/Frameworks")
elseif(UNIX)
  set_property(TARGET neverd-harness-tui PROPERTY INSTALL_RPATH "$ORIGIN/../lib")
endif()
if(APPLE AND CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  set_property(TARGET neverd-harness-tui PROPERTY INSTALL_RPATH_USE_LINK_PATH TRUE)
endif()

include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDCommandAliases.cmake")
neverd_build_alias(neverd-harness-tui ndh-tui)
set(CMAKE_INSTALL_DEFAULT_COMPONENT_NAME NeverDDesktop)
install(TARGETS neverd-harness-tui RUNTIME DESTINATION bin)
neverd_install_alias(neverd-harness-tui ndh-tui)
install(FILES "${ftxui_SOURCE_DIR}/LICENSE" DESTINATION share/neverd/licenses/FTXUI)

if(BUILD_TESTING)
  add_test(NAME NeverDHarness.TerminalHelp COMMAND neverd-harness-tui --help)
  set_tests_properties(NeverDHarness.TerminalHelp PROPERTIES
    LABELS NeverDHarness PASS_REGULAR_EXPRESSION "--project")
  add_test(NAME NeverDHarness.TerminalChineseHelp COMMAND neverd-harness-tui --language zh-CN --help)
  set_tests_properties(NeverDHarness.TerminalChineseHelp PROPERTIES
    LABELS NeverDHarness PASS_REGULAR_EXPRESSION "打开已有的 Harness 项目")
  if(UNIX OR WIN32)
    if(TARGET neverd-harness AND TARGET neverd-worker)
      set(harness_test_cli "$<TARGET_FILE:neverd-harness>")
    else()
      find_program(NEVERD_HARNESS_TEST_CLI NAMES neverd-harness
        DOC "Installed Harness CLI with its worker for the terminal session test")
      set(harness_test_cli "${NEVERD_HARNESS_TEST_CLI}")
    endif()
    if(harness_test_cli)
      find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
      function(neverd_terminal_test name script timeout)
        add_test(NAME "NeverDHarness.Terminal${name}"
          COMMAND "${Python3_EXECUTABLE}" -IB "${CMAKE_CURRENT_SOURCE_DIR}/tests/${script}"
            "$<TARGET_FILE:neverd-harness-tui>" "${harness_test_cli}")
        set_tests_properties("NeverDHarness.Terminal${name}"
          PROPERTIES LABELS NeverDHarness TIMEOUT "${timeout}")
      endfunction()
      neverd_terminal_test(Session terminal_session.py 180)
      neverd_terminal_test(Startup terminal_startup.py 90)
      if(UNIX)
        neverd_terminal_test(History historical_evidence.py 90)
        neverd_terminal_test(Recovery terminal_recovery.py 90)
        neverd_terminal_test(Search terminal_search.py 90)
        neverd_terminal_test(EvidencePages evidence_pages.py 90)
        neverd_terminal_test(Queue terminal_queue.py 90)
        neverd_terminal_test(Editing terminal_editing.py 90)
        neverd_terminal_test(Models provider_models.py 90)
      endif()
    endif()
  endif()
endif()
