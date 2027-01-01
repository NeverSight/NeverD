cmake_minimum_required(VERSION 3.24)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(NeverDHarnessTui VERSION 0.1.0 LANGUAGES C CXX)
  set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
  include(CTest)
  include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDMimalloc.cmake")
endif()

set(ftxui_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/FTXUI")
if(NOT EXISTS "${ftxui_dir}/CMakeLists.txt")
  message(FATAL_ERROR "The Harness terminal needs the NeverSight FTXUI submodule. "
                      "Run git submodule update --init third_party/FTXUI from the repository root.")
endif()

# Compile the checkout in place so local changes participate in incremental builds.
function(neverd_add_ftxui)
  set(FTXUI_ENABLE_INSTALL OFF)
  set(BUILD_SHARED_LIBS OFF)
  set(CMAKE_AUTOMOC OFF)
  set(CMAKE_AUTOUIC OFF)
  add_subdirectory("${ftxui_dir}" "${CMAKE_CURRENT_BINARY_DIR}/ftxui" EXCLUDE_FROM_ALL)
endfunction()
neverd_add_ftxui()

find_package(Qt6 6.12 REQUIRED COMPONENTS Core Concurrent Gui LinguistTools)
qt_standard_project_setup(REQUIRES 6.12)

set(harness_dir "${CMAKE_CURRENT_SOURCE_DIR}/../neverd-harness")
qt_add_executable(neverd-harness-tui main.cpp Terminal.cpp TerminalLine.cpp TerminalMouse.cpp TerminalSelection.cpp TerminalSyntax.cpp
  TerminalCommands.cpp TerminalSessions.cpp TerminalSharing.cpp TerminalChannel.cpp
  TerminalMessages.cpp TerminalMap.cpp TerminalFollowUps.cpp TerminalExecution.cpp TerminalEvidence.cpp
  TerminalProjects.cpp TerminalDocument.cpp TerminalFiles.cpp TerminalEditor.cpp TerminalContext.cpp TerminalModels.cpp TerminalSettings.cpp
  TerminalResearch.cpp TerminalGit.cpp TerminalTools.cpp TerminalToolReport.cpp
  TerminalNavigation.cpp TerminalPaths.cpp TerminalUpdates.cpp TerminalImages.cpp TerminalClipboard.cpp
  "${harness_dir}/client/ImageInput.cpp"
  "${harness_dir}/client/CollaborationProfile.cpp"
  "${harness_dir}/client/SourceTokens.cpp"
  "${harness_dir}/client/ProjectText.cpp" "../neverd-harness-gui/app/ProjectGit.cpp"
  "../neverd-harness-gui/app/PathDirectory.cpp"
  "${harness_dir}/client/HarnessProcess.cpp" "${harness_dir}/client/WorkspaceClient.cpp"
  "${harness_dir}/platform/AppearanceSettings.cpp"
  "${harness_dir}/platform/AppPaths.cpp" "${harness_dir}/platform/Translation.cpp"
  "${harness_dir}/platform/WorkbenchSettings.cpp")
neverd_link_mimalloc(neverd-harness-tui COMPONENT NeverDDesktop)
set_target_properties(neverd-harness-tui PROPERTIES WIN32_EXECUTABLE FALSE MACOSX_BUNDLE FALSE)
target_compile_features(neverd-harness-tui PRIVATE cxx_std_20)
target_include_directories(neverd-harness-tui PRIVATE "${harness_dir}" "${CMAKE_CURRENT_SOURCE_DIR}/../../include"
  "${CMAKE_CURRENT_SOURCE_DIR}/../neverd-gui/app")
target_link_libraries(neverd-harness-tui PRIVATE Qt6::Core Qt6::Concurrent Qt6::Gui ftxui::component)
# Native BiDi terminals want logical text. For cell renderers such as
# xterm.js the system FriBidi library can shape read-only Arabic lines.
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
  pkg_check_modules(NEVERD_TUI_FRIBIDI QUIET IMPORTED_TARGET fribidi>=1.0)
  if(TARGET PkgConfig::NEVERD_TUI_FRIBIDI)
    target_link_libraries(neverd-harness-tui PRIVATE PkgConfig::NEVERD_TUI_FRIBIDI)
    target_compile_definitions(neverd-harness-tui PRIVATE NEVERD_TUI_FRIBIDI)
  endif()
endif()
file(GLOB terminal_catalogs CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/i18n/*.ts")
qt_add_lrelease(TS_FILES ${terminal_catalogs}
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
# The Qt command-line parser writes local 8-bit output, including to pipes.
if(MSVC)
  target_sources(neverd-harness-tui PRIVATE utf8.manifest)
  target_compile_options(neverd-harness-tui PRIVATE /utf-8 /W4)
elseif(MINGW)
  target_sources(neverd-harness-tui PRIVATE utf8.rc)
  set_source_files_properties(utf8.rc PROPERTIES
    OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/utf8.manifest")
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
install(FILES "${ftxui_dir}/LICENSE" DESTINATION share/neverd/licenses/FTXUI)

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
      # The fixture SDK supplies synthetic digests and listings, not the ELF
      # evidence these sessions verify. An installed CLI brings its own worker.
      if(NOT TARGET neverd-worker OR NEVERD_WORKER_REAL_ENGINE_TESTS)
        neverd_terminal_test(Session terminal_session.py 180)
        neverd_terminal_test(Inspection terminal_inspection.py 180)
        neverd_terminal_test(Mouse terminal_mouse.py 180)
        neverd_terminal_test(History historical_evidence.py 90)
        neverd_terminal_test(EvidencePages evidence_pages.py 90)
      endif()
      if(TARGET neverd-harness)
        # A separately installed runtime may predate these workspace features.
        neverd_terminal_test(Images terminal_images.py 180)
        neverd_terminal_test(Sharing terminal_sharing.py 180)
        neverd_terminal_test(Revisions terminal_revisions.py 180)
        neverd_terminal_test(Approvals terminal_approvals.py 180)
        neverd_terminal_test(Related terminal_related.py 90)
        neverd_terminal_test(FollowUps terminal_followups.py 120)
      endif()
      if(TARGET neverd-harness AND TARGET neverd-worker AND NEVERD_WORKER_REAL_ENGINE_TESTS)
        # These require the current runtime and real worker records.
        neverd_terminal_test(ScriptDocuments terminal_script_documents.py 180)
        neverd_terminal_test(RevisionEvidence terminal_revision_evidence.py 180)
        neverd_terminal_test(ReplyUpdates terminal_reply_updates.py 180)
      endif()
      neverd_terminal_test(Workspace terminal_workspace.py 180)
      if(TARGET neverd-collab)
        set(collab_test_server "${CMAKE_BINARY_DIR}/cargo/release/neverd-collab${CMAKE_EXECUTABLE_SUFFIX}")
      else()
        set(NEVERD_HARNESS_TEST_COLLAB "" CACHE FILEPATH "Optional matching Collab server for terminal tests")
        set(collab_test_server "${NEVERD_HARNESS_TEST_COLLAB}")
      endif()
      if(collab_test_server)
        add_test(NAME NeverDHarness.TerminalCollaboration
          COMMAND "${Python3_EXECUTABLE}" -IB "${CMAKE_CURRENT_SOURCE_DIR}/../neverd-collab/tests/Terminal.py"
            "${collab_test_server}" "${harness_test_cli}" "$<TARGET_FILE:neverd-harness-tui>")
        set_tests_properties(NeverDHarness.TerminalCollaboration PROPERTIES LABELS NeverDHarness TIMEOUT 180)
      endif()
      neverd_terminal_test(Documents terminal_documents.py 180)
      neverd_terminal_test(Editor terminal_editor.py 180)
      neverd_terminal_test(Syntax terminal_syntax.py 180)
      neverd_terminal_test(Shortcuts terminal_shortcuts.py 180)
      neverd_terminal_test(Picker terminal_picker.py 180)
      neverd_terminal_test(Paths terminal_paths.py 180)
      neverd_terminal_test(Markdown terminal_markdown.py 180)
      neverd_terminal_test(Selection terminal_selection.py 180)
      neverd_terminal_test(Execution terminal_execution.py 180)
      neverd_terminal_test(Preferences terminal_preferences.py 180)
      neverd_terminal_test(Research terminal_research.py 180)
      neverd_terminal_test(Experts terminal_experts.py 180)
      neverd_terminal_test(Git terminal_git.py 180)
      neverd_terminal_test(Navigation terminal_navigation.py 180)
      neverd_terminal_test(Tools terminal_tools.py 180)
      if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NEVERD_HARNESS_TEST_CLI)
        get_filename_component(package_bin "${NEVERD_HARNESS_TEST_CLI}" DIRECTORY)
        if(EXISTS "${package_bin}/neverd")
          neverd_terminal_test(Updates terminal_updates.py 90)
        endif()
      endif()
      neverd_terminal_test(Startup terminal_startup.py 90)
      neverd_terminal_test(Languages terminal_languages.py 180)
      if(TARGET PkgConfig::NEVERD_TUI_FRIBIDI)
        neverd_terminal_test(Bidi terminal_bidi.py 90)
      endif()
      neverd_terminal_test(Search terminal_search.py 90)
      neverd_terminal_test(Queue terminal_queue.py 90)
      neverd_terminal_test(Models provider_models.py 90)
      if(UNIX)
        # SignIn runs against a private shell launcher with no network access.
        neverd_terminal_test(SignIn terminal_signin.py 90)
        # Recovery suspends the child with SIGSTOP. Editing inspects termios.
        neverd_terminal_test(Recovery terminal_recovery.py 90)
        neverd_terminal_test(Editing terminal_editing.py 90)
      endif()
    endif()
  endif()
endif()
