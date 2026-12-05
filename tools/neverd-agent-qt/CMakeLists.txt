cmake_minimum_required(VERSION 3.24)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(NeverDAgentQt VERSION 0.1.0 LANGUAGES CXX)
  set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
  include(CTest)
endif()

set(agent_dir "${CMAKE_CURRENT_SOURCE_DIR}/../neverd-agent")
if(NOT TARGET neverd-agent)
  add_subdirectory("${agent_dir}" "${CMAKE_CURRENT_BINARY_DIR}/agent")
endif()
find_package(Qt6 6.12 REQUIRED COMPONENTS Core Gui Quick QuickControls2 Svg Network)
qt_standard_project_setup(REQUIRES 6.12)

qt_add_executable(neverd-agent-qt WIN32 MACOSX_BUNDLE
  main.cpp app/MarkdownDocument.cpp platform/AgentAppearance.cpp
  platform/AgentWindowFrame.cpp
  "${agent_dir}/platform/AppPaths.cpp" "${agent_dir}/platform/Translation.cpp"
  "${agent_dir}/platform/WorkbenchSettings.cpp"
  "${agent_dir}/client/AgentProcess.cpp" "${agent_dir}/client/WorkspaceClient.cpp")
target_compile_features(neverd-agent-qt PRIVATE cxx_std_20)
target_include_directories(neverd-agent-qt PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${agent_dir}")
target_include_directories(neverd-agent-qt PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../neverd-qt/app")
target_link_libraries(neverd-agent-qt PRIVATE Qt6::Quick Qt6::QuickControls2 Qt6::Svg
  Qt6::Network neverd-agent-translations)
add_dependencies(neverd-agent-qt neverd-agent)
if(MSVC)
  target_compile_options(neverd-agent-qt PRIVATE /utf-8 /W4)
endif()

# Share the workbench's QWindow-only OS integration, without linking its widgets,
# analysis services or application. Frame rendering belongs to this QML shell.
# The theme choice "system" reads the desktop's contrast as the workbench does.
if(WIN32)
  target_sources(neverd-agent-qt PRIVATE ../neverd-qt/app/platform/WindowFrameWindows.cpp
    ../neverd-qt/app/platform/DesktopContrastWindows.cpp)
  target_link_libraries(neverd-agent-qt PRIVATE dwmapi)
elseif(APPLE)
  enable_language(OBJCXX)
  target_sources(neverd-agent-qt PRIVATE ../neverd-qt/app/platform/WindowFrameMac.mm
    ../neverd-qt/app/platform/DesktopContrastMac.mm)
  target_link_libraries(neverd-agent-qt PRIVATE "-framework AppKit")
else()
  if(NOT TARGET Qt6::GuiPrivate)
    find_package(Qt6 6.12 REQUIRED COMPONENTS GuiPrivate)
  endif()
  target_sources(neverd-agent-qt PRIVATE ../neverd-qt/app/platform/WindowFrameUnix.cpp
    ../neverd-qt/app/platform/DesktopContrastUnix.cpp)
  target_link_libraries(neverd-agent-qt PRIVATE Qt6::GuiPrivate)
endif()

set_source_files_properties(ui/Theme.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
qt_add_qml_module(neverd-agent-qt
  URI NeverD.Agent
  VERSION 1.0
  NO_GENERATE_QTCONF
  QML_FILES ui/Main.qml ui/Theme.qml ui/ActionButton.qml ui/Icon.qml ui/Surface.qml
    ui/Field.qml ui/ProjectSidebar.qml ui/Conversation.qml ui/ChatComposer.qml ui/SidePanel.qml
    ui/WindowControl.qml ui/ChoiceField.qml ui/ModelSettings.qml ui/MarkdownView.qml ui/ContextMeter.qml ui/Backdrop.qml
    ui/ChatTranscript.qml ui/SideChatView.qml ui/GoalStrip.qml ui/GoalEditor.qml ui/InputQueue.qml ui/ObjectApprovalCard.qml ui/ExecutionView.qml ui/EvidenceView.qml ui/ContextPicker.qml ui/ContextChips.qml ui/ReviewView.qml ui/ResearchView.qml ui/MemoryView.qml ui/CheckField.qml
    ui/ThemedMenu.qml ui/ThemedMenuItem.qml ui/ThemedSeparator.qml ui/ThemedScrollBar.qml ui/ThemedToolTip.qml
    ui/ModalDim.qml ui/SidebarRow.qml ui/WindowDrag.qml ui/EditMenu.qml)

# Brand artwork is shared; action glyphs belong to ui/Icon.qml.
set(_agent_logo "${CMAKE_CURRENT_SOURCE_DIR}/../../docs/assets/neverd-logo-dark.svg")
set_source_files_properties("${_agent_logo}" PROPERTIES QT_RESOURCE_ALIAS "brand.svg")
qt_add_resources(neverd-agent-qt agent_icons PREFIX "/agent/icons" FILES "${_agent_logo}")

set(_agent_font_dir "${CMAKE_CURRENT_SOURCE_DIR}/../neverd-qt/resources/fonts")
qt_add_resources(neverd-agent-qt agent_fonts PREFIX "/agent/fonts" BASE "${_agent_font_dir}"
  FILES "${_agent_font_dir}/NotoSans.ttf" "${_agent_font_dir}/NotoSansCJK.ttc"
        "${_agent_font_dir}/JetBrainsMonoNL-Regular.ttf")
set(CMAKE_INSTALL_DEFAULT_COMPONENT_NAME NeverDDesktop)
install(FILES "${_agent_font_dir}/NotoSans-OFL.txt" "${_agent_font_dir}/NotoSansCJK-OFL.txt"
  "${_agent_font_dir}/JetBrainsMonoNL-OFL.txt" DESTINATION share/neverd-agent-qt/licenses/fonts)

if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  set_target_properties(neverd-agent-qt PROPERTIES MACOSX_BUNDLE_BUNDLE_NAME "neverd-agent-qt"
    MACOSX_BUNDLE_GUI_IDENTIFIER "org.neversight.neverd-agent")
  # A split Qt kit can expose its QML modules through relative symlinks.
  # Scan the original modules so Qt installs their descriptors and plugins as files.
  set(qt_quick_qmldir "${QT6_INSTALL_PREFIX}/${QT6_INSTALL_QML}/QtQuick/qmldir")
  set(qt_qml_root "")
  if(IS_SYMLINK "${qt_quick_qmldir}")
    file(REAL_PATH "${qt_quick_qmldir}" qt_quick_qmldir)
    cmake_path(GET qt_quick_qmldir PARENT_PATH qt_quick_dir)
    cmake_path(GET qt_quick_dir PARENT_PATH qt_qml_root)
    set_property(TARGET neverd-agent-qt APPEND PROPERTY QT_QML_IMPORT_PATH "${qt_qml_root}")
  endif()
  # Qt 6.12 omits the scanner's response file from its build dependencies.
  if(NOT "${NEVERD_AGENT_QML_SCAN_ROOT}" STREQUAL "${qt_qml_root}")
    file(REMOVE "${CMAKE_CURRENT_BINARY_DIR}/.qt/qml_imports/neverd-agent-qt_build.cmake")
    set(NEVERD_AGENT_QML_SCAN_ROOT "${qt_qml_root}" CACHE INTERNAL "Qt module root used by the Agent QML scanner")
  endif()
  include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDMacProduct.cmake")
  neverd_install_mac_product(neverd-agent-qt "NeverD Agent")
else()
  install(TARGETS neverd-agent-qt BUNDLE DESTINATION . RUNTIME DESTINATION bin)
endif()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDDesktopIcons.cmake")
neverd_desktop_icons(neverd-agent-qt "NeverD Agent")
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  qt_generate_deploy_script(TARGET neverd-agent-qt OUTPUT_SCRIPT _agent_deploy_script
    CONTENT "include(\"${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDMacAgentDeploy.cmake\")")
else()
  qt_generate_deploy_qml_app_script(TARGET neverd-agent-qt OUTPUT_SCRIPT _agent_deploy_script
    NO_UNSUPPORTED_PLATFORM_ERROR)
endif()
install(SCRIPT ${_agent_deploy_script})

if(BUILD_TESTING)
  find_package(Qt6 6.12 REQUIRED COMPONENTS Test)
  qt_add_executable(NeverDAgentMarkdownTests tests/MarkdownTests.cpp app/MarkdownDocument.cpp)
  target_compile_features(NeverDAgentMarkdownTests PRIVATE cxx_std_20)
  target_include_directories(NeverDAgentMarkdownTests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
  target_link_libraries(NeverDAgentMarkdownTests PRIVATE Qt6::Quick Qt6::Gui Qt6::Test)
  if(MSVC)
    target_compile_options(NeverDAgentMarkdownTests PRIVATE /utf-8)
  endif()
  add_test(NAME NeverDAgent.Markdown COMMAND NeverDAgentMarkdownTests)
  set_tests_properties(NeverDAgent.Markdown PROPERTIES
    LABELS "NeverDAgent" ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
  qt_add_executable(NeverDAgentOfflineTests tests/OfflineQmlTests.cpp)
  target_compile_features(NeverDAgentOfflineTests PRIVATE cxx_std_20)
  target_include_directories(NeverDAgentOfflineTests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
  target_link_libraries(NeverDAgentOfflineTests PRIVATE Qt6::Quick Qt6::Network Qt6::Test)
  if(MSVC)
    target_compile_options(NeverDAgentOfflineTests PRIVATE /utf-8)
  endif()
  add_test(NAME NeverDAgent.Offline COMMAND NeverDAgentOfflineTests)
  set_tests_properties(NeverDAgent.Offline PROPERTIES
    LABELS "NeverDAgent" TIMEOUT 60 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
  if(WIN32)
    qt_add_executable(NeverDAgentFrameTests tests/WindowFrameTests.cpp
      platform/AgentWindowFrame.cpp ../neverd-qt/app/platform/WindowFrameWindows.cpp)
    target_compile_features(NeverDAgentFrameTests PRIVATE cxx_std_20)
    target_include_directories(NeverDAgentFrameTests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
      "${CMAKE_CURRENT_SOURCE_DIR}/../neverd-qt/app")
    target_link_libraries(NeverDAgentFrameTests PRIVATE Qt6::Gui Qt6::Test dwmapi)
    if(MSVC)
      target_compile_options(NeverDAgentFrameTests PRIVATE /utf-8)
    endif()
    add_test(NAME NeverDAgent.WindowFrame COMMAND NeverDAgentFrameTests)
    # Native hit testing needs real Win32 windows, whatever platform the
    # surrounding test run chose for the others. Without a console QtTest
    # writes to the debugger, so its findings go to stderr for the log.
    set_tests_properties(NeverDAgent.WindowFrame PROPERTIES LABELS "NeverDAgent"
      ENVIRONMENT "QT_QPA_PLATFORM=windows;QT_FORCE_STDERR_LOGGING=1")
  endif()
endif()
