cmake_minimum_required(VERSION 3.24)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(NeverDHarnessGui VERSION 0.1.0 LANGUAGES C CXX)
  include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDReleaseIdentity.cmake")
  set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
  include(CTest)
  include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDMimalloc.cmake")
endif()

if(NOT TARGET NeverDUpdate)
  include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDChecksum.cmake")
  if(NOT LLVM_INCLUDE_DIRS)
    find_package(LLVM REQUIRED CONFIG)
  endif()
  neverd_add_checksum()
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../lib/update"
    "${CMAKE_CURRENT_BINARY_DIR}/update")
endif()

set(harness_dir "${CMAKE_CURRENT_SOURCE_DIR}/../neverd-harness")
if(NOT TARGET neverd-harness)
  add_subdirectory("${harness_dir}" "${CMAKE_CURRENT_BINARY_DIR}/harness")
endif()
find_package(Qt6 6.12 REQUIRED COMPONENTS Core Gui Quick QuickControls2 Svg Network Concurrent)
qt_standard_project_setup(REQUIRES 6.12)

set(harness_document_sources
  "${CMAKE_CURRENT_SOURCE_DIR}/app/QuickMarkdownDocument.h"
  "${CMAKE_CURRENT_SOURCE_DIR}/app/MarkdownDocument.cpp"
  "${harness_dir}/client/SourceTokens.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/app/SourceSyntax.cpp")
set(harness_editor_sources "${harness_dir}/client/ProjectText.cpp"
  app/PathDirectory.cpp app/ProjectDocument.cpp app/ProjectGit.cpp)
set(harness_desktop_fonts "${CMAKE_CURRENT_SOURCE_DIR}/../neverd-gui/app/DesktopFonts.cpp")
set(harness_client_sources
  "${harness_dir}/client/ImageInput.cpp"
  "${harness_dir}/platform/AppearanceSettings.cpp"
  "${harness_dir}/platform/AppPaths.cpp" "${harness_dir}/platform/Translation.cpp"
  "${harness_dir}/platform/WorkbenchSettings.cpp"
  "${harness_dir}/client/HarnessProcess.cpp" "${harness_dir}/client/WorkspaceClient.cpp")
qt_add_executable(neverd-harness-gui WIN32 MACOSX_BUNDLE
  main.cpp app/HarnessUpdate.cpp app/ComposerImages.cpp ${harness_document_sources} platform/HarnessAppearance.cpp ${harness_desktop_fonts}
  platform/HarnessWindowFrame.cpp ${harness_client_sources} ${harness_editor_sources})
neverd_link_mimalloc(neverd-harness-gui COMPONENT NeverDDesktop)
set_property(TARGET neverd-harness-gui PROPERTY NEVERD_CLIENT_SOURCES "${harness_client_sources}")
set_property(TARGET neverd-harness-gui PROPERTY NEVERD_DOCUMENT_SOURCES "${harness_document_sources}")
target_compile_features(neverd-harness-gui PRIVATE cxx_std_20)
target_include_directories(neverd-harness-gui PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${harness_dir}")
target_include_directories(neverd-harness-gui PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../neverd-gui/app")
target_link_libraries(neverd-harness-gui PRIVATE Qt6::Quick Qt6::QuickControls2 Qt6::Svg
  Qt6::Network Qt6::Concurrent neverd-harness-translations neverd-harness-model-defaults
  NeverDUpdate)
add_dependencies(neverd-harness-gui neverd-harness)
if(MSVC)
  target_compile_options(neverd-harness-gui PRIVATE /utf-8 /W4)
endif()

# Share the workbench's QWindow-only OS integration, without linking its widgets,
# analysis services or application. Frame rendering belongs to this QML shell.
# The theme choice "system" reads the desktop's contrast as the workbench does.
if(WIN32)
  set(harness_contrast ../neverd-gui/app/platform/DesktopContrastWindows.cpp)
  target_sources(neverd-harness-gui PRIVATE ../neverd-gui/app/platform/WindowFrameWindows.cpp)
  target_link_libraries(neverd-harness-gui PRIVATE dwmapi)
elseif(APPLE)
  enable_language(OBJCXX)
  set(harness_contrast ../neverd-gui/app/platform/DesktopContrastMac.mm)
  target_sources(neverd-harness-gui PRIVATE ../neverd-gui/app/platform/WindowFrameMac.mm)
  target_link_libraries(neverd-harness-gui PRIVATE "-framework AppKit")
else()
  if(NOT TARGET Qt6::GuiPrivate)
    find_package(Qt6 6.12 REQUIRED COMPONENTS GuiPrivate)
  endif()
  set(harness_contrast ../neverd-gui/app/platform/DesktopContrastUnix.cpp)
  target_sources(neverd-harness-gui PRIVATE ../neverd-gui/app/platform/WindowFrameUnix.cpp)
  target_link_libraries(neverd-harness-gui PRIVATE Qt6::GuiPrivate)
endif()
target_sources(neverd-harness-gui PRIVATE ${harness_contrast})

set_source_files_properties(ui/Theme.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
qt_add_qml_module(neverd-harness-gui
  URI NeverD.Harness
  VERSION 1.0
  NO_GENERATE_QTCONF
  QML_FILES ui/Main.qml ui/Theme.qml ui/ActionButton.qml ui/Icon.qml ui/Codicons.js ui/Seti.js ui/Surface.qml
    ui/AppearanceSettings.qml ui/WorkspaceSettings.qml ui/SettingsSwitch.qml ui/PromptSettings.qml
    ui/PromptTarget.qml ui/ConversationTitles.js
    ui/ToolCenter.qml ui/InputSurface.qml ui/Field.qml ui/NoteField.qml ui/ProjectSidebar.qml ui/Conversation.qml ui/ConversationHistory.js ui/ChatComposer.qml ui/FollowUpActions.qml ui/ComposerButtons.qml ui/ComposerSurface.qml ui/DraftButton.qml ui/PromptHistory.qml ui/ReplyPicker.qml ui/ToolAccessButton.qml ui/CommandMenu.qml ui/ComposerFocusArea.qml ui/SidePanel.qml ui/SidebarTabs.qml
    ui/VerticalWheel.qml ui/WheelScroll.qml ui/ScrollPane.qml ui/ScrollList.qml ui/PickerList.qml ui/PickerLabel.qml ui/SearchPicker.qml ui/ConversationPicker.qml ui/RenameConversation.qml ui/AdvisorDialog.qml ui/BackupOverview.qml ui/BackupKeys.qml
    ui/CaptionButton.qml ui/WindowControl.qml ui/ChoiceField.qml ui/ReasoningChoice.qml ui/SessionModelDialog.qml ui/CoordinationDialog.qml ui/CollaborationDialog.qml ui/ModelSettings.qml ui/SubscriptionConnection.qml ui/ModelPicker.qml ui/ContextWindowField.qml
    ui/MarkdownView.qml ui/FilePreview.qml ui/SourceBar.qml ui/ContextMeter.qml ui/CostReport.qml ui/CompactSelection.qml ui/OutputRateLabel.qml ui/RunBudgetLabel.qml ui/TurnUsageLabel.qml ui/Backdrop.qml
    ui/ChatTranscript.qml ui/SelectionActions.qml ui/PassageThread.qml ui/ConversationMap.qml ui/ChatFindBar.qml ui/SideChatView.qml ui/ExpertTeam.qml ui/GoalStrip.qml ui/GoalEditor.qml ui/FunctionModesEditor.qml ui/InputQueue.qml ui/ObjectApprovalCard.qml ui/ExecutionView.qml ui/EvidenceLinks.qml ui/EvidenceView.qml ui/ContextPicker.qml ui/ContextChips.qml ui/ReviewView.qml ui/ResearchView.qml ui/MemoryView.qml ui/CheckField.qml
    ui/ThemedMenu.qml ui/ThemedMenuItem.qml ui/ThemedSeparator.qml ui/ThemedScrollBar.qml ui/FormScrollView.qml ui/ThemedToolTip.qml
    ui/CodeEditor.qml ui/ProjectTree.qml ui/PaneGrip.qml ui/ProjectFilePicker.qml ui/SourceLocation.js ui/GitPanel.qml ui/GitDiffNavigator.qml ui/GitPathButton.qml ui/GitSetup.qml ui/GitHistoryDialog.qml ui/GitRemoteDialog.qml ui/GitSplitView.qml ui/GitHunkPreview.qml ui/EditorWorkspace.qml
    ui/PathDialog.qml ui/FolderTrail.qml ui/SheetDialog.qml ui/SheetHeading.qml ui/SheetBar.qml ui/FormLabel.qml ui/ShortcutGuide.qml ui/PaneHint.qml ui/QueryField.qml
    ui/ModalDim.qml ui/SidebarRow.qml ui/WindowDrag.qml ui/EditMenu.qml
    ui/ImageStrip.qml ui/AttachmentButton.qml)

# Keep attribution alongside the path data, including standalone packages.
set(_harness_icon_notices
  "${CMAKE_CURRENT_SOURCE_DIR}/resources/Seti-LICENSE.txt"
  "${CMAKE_CURRENT_SOURCE_DIR}/../neverd-gui/resources/icons/Codicons-LICENSE.txt"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../THIRD_PARTY_NOTICES.md")
qt_add_resources(neverd-harness-gui harness_notices PREFIX "/harness/licenses"
  BASE "${CMAKE_CURRENT_SOURCE_DIR}/../.." FILES ${_harness_icon_notices})
install(FILES ${_harness_icon_notices} DESTINATION share/neverd-harness-gui/licenses/icons)

set(_harness_logo "${CMAKE_CURRENT_SOURCE_DIR}/../../docs/assets/neverd-logo-dark.svg")
set(_harness_logo_light "${CMAKE_CURRENT_SOURCE_DIR}/../../docs/assets/neverd-logo-light.svg")
set_source_files_properties("${_harness_logo}" PROPERTIES QT_RESOURCE_ALIAS "brand.svg")
set_source_files_properties("${_harness_logo_light}" PROPERTIES QT_RESOURCE_ALIAS "brand-light.svg")
set(_harness_logos "${_harness_logo}" "${_harness_logo_light}")
qt_add_resources(neverd-harness-gui harness_icons PREFIX "/harness/icons" FILES ${_harness_logos})

set(_harness_font_dir "${CMAKE_CURRENT_SOURCE_DIR}/../neverd-gui/resources/fonts")
qt_add_resources(neverd-harness-gui harness_fonts PREFIX "/harness/fonts" BASE "${_harness_font_dir}"
  FILES "${_harness_font_dir}/NotoSans.ttf" "${_harness_font_dir}/NotoSansCJK.ttc"
        "${_harness_font_dir}/NotoSansArabic.ttf" "${_harness_font_dir}/NotoSansSymbols2.ttf"
        "${_harness_font_dir}/JetBrainsMonoNL-Regular.ttf"
        "${_harness_font_dir}/JetBrainsMonoNL-Medium.ttf"
        "${_harness_font_dir}/JetBrainsMonoNL-Bold.ttf")
set(CMAKE_INSTALL_DEFAULT_COMPONENT_NAME NeverDDesktop)
install(FILES "${_harness_font_dir}/NotoSans-OFL.txt" "${_harness_font_dir}/NotoSansCJK-OFL.txt"
  "${_harness_font_dir}/NotoSansArabic-OFL.txt" "${_harness_font_dir}/NotoSansSymbols2-OFL.txt"
  "${_harness_font_dir}/JetBrainsMonoNL-OFL.txt" DESTINATION share/neverd-harness-gui/licenses/fonts)

include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDCommandAliases.cmake")
neverd_build_alias(neverd-harness-gui ndh-gui)
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  set_target_properties(neverd-harness-gui PROPERTIES MACOSX_BUNDLE_BUNDLE_NAME "neverd-harness-gui"
    MACOSX_BUNDLE_GUI_IDENTIFIER "org.neversight.neverd-harness")
  # A split Qt kit can expose its QML modules through relative symlinks.
  # Scan the original modules so Qt installs their descriptors and plugins as files.
  set(qt_quick_qmldir "${QT6_INSTALL_PREFIX}/${QT6_INSTALL_QML}/QtQuick/qmldir")
  set(qt_qml_root "")
  if(IS_SYMLINK "${qt_quick_qmldir}")
    file(REAL_PATH "${qt_quick_qmldir}" qt_quick_qmldir)
    cmake_path(GET qt_quick_qmldir PARENT_PATH qt_quick_dir)
    cmake_path(GET qt_quick_dir PARENT_PATH qt_qml_root)
    set_property(TARGET neverd-harness-gui APPEND PROPERTY QT_QML_IMPORT_PATH "${qt_qml_root}")
  endif()
  # Qt 6.12 omits the scanner's response file from its build dependencies.
  if(NOT "${NEVERD_HARNESS_QML_SCAN_ROOT}" STREQUAL "${qt_qml_root}")
    file(REMOVE "${CMAKE_CURRENT_BINARY_DIR}/.qt/qml_imports/neverd-harness-gui_build.cmake")
    set(NEVERD_HARNESS_QML_SCAN_ROOT "${qt_qml_root}" CACHE INTERNAL "Qt module root used by the Harness QML scanner")
  endif()
  include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDMacProduct.cmake")
  neverd_install_mac_product(neverd-harness-gui "NeverD Harness" ndh-gui)
else()
  install(TARGETS neverd-harness-gui BUNDLE DESTINATION . RUNTIME DESTINATION bin)
  neverd_install_alias(neverd-harness-gui ndh-gui)
endif()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDDesktopIcons.cmake")
neverd_desktop_icons(neverd-harness-gui "NeverD Harness")
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  qt_generate_deploy_script(TARGET neverd-harness-gui OUTPUT_SCRIPT _harness_deploy_script
    CONTENT "include(\"${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDMacHarnessDeploy.cmake\")")
else()
  qt_generate_deploy_qml_app_script(TARGET neverd-harness-gui OUTPUT_SCRIPT _harness_deploy_script
    NO_UNSUPPORTED_PLATFORM_ERROR)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CROSSCOMPILING)
  # Qt 6 skips Linux runtime deployment when cross-compiling, which leaves the
  # Qt libraries and plugins out of the package. Use Qt's generic deploy path.
  qt_generate_deploy_script(TARGET neverd-harness-gui OUTPUT_SCRIPT _harness_deploy_script
    CONTENT "
include(\"${CMAKE_BINARY_DIR}/.qt/QtDeploySupport.cmake\")
include(\"\${CMAKE_CURRENT_LIST_DIR}/neverd-harness-gui-plugins.cmake\" OPTIONAL)
include(\"${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDLinuxCrossDeploy.cmake\")
qt6_deploy_qml_imports(TARGET neverd-harness-gui PLUGINS_FOUND plugins_found)
qt6_deploy_runtime_dependencies(
    EXECUTABLE \"$<TARGET_FILE:neverd-harness-gui>\"
    ADDITIONAL_MODULES \${plugins_found}
    GENERATE_QT_CONF
)
")
endif()
install(SCRIPT ${_harness_deploy_script})

if(BUILD_TESTING)
  find_package(Qt6 6.12 REQUIRED COMPONENTS Test)
  if(QT6_IS_SHARED_LIBS_BUILD)
    # Qt's -plugin option drives the actual desktop executable. The test
    # plugin is never installed or placed on the application's search path.
    find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    qt_add_plugin(NeverDHarnessBackupGuiTests CLASS_NAME BackupGuiPlugin
      tests/BackupGuiTests.cpp)
    target_compile_features(NeverDHarnessBackupGuiTests PRIVATE cxx_std_20)
    target_compile_definitions(NeverDHarnessBackupGuiTests PRIVATE QTEST_THROW_ON_FAIL)
    target_link_libraries(NeverDHarnessBackupGuiTests PRIVATE Qt6::Quick Qt6::Test)
    set_target_properties(NeverDHarnessBackupGuiTests PROPERTIES
      LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/backup-tests/$<CONFIG>/generic"
      RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/backup-tests/$<CONFIG>/generic")
    add_dependencies(NeverDHarnessBackupGuiTests neverd-harness-gui)
    add_test(NAME NeverDHarness.BackupGui COMMAND "${Python3_EXECUTABLE}" -IB
      "${harness_dir}/tests/native_backups.py" smoke "$<TARGET_FILE:neverd-harness-gui>"
      "$<TARGET_FILE_DIR:NeverDHarnessBackupGuiTests>/..")
    set_tests_properties(NeverDHarness.BackupGui PROPERTIES LABELS "NeverDHarness" TIMEOUT 120)
  endif()
  qt_add_executable(NeverDHarnessAppearanceTests tests/HarnessAppearanceTests.cpp
    app/ComposerImages.cpp platform/HarnessAppearance.cpp ${harness_desktop_fonts} ${harness_document_sources} ${harness_contrast}
    ${harness_client_sources} ${harness_editor_sources})
  add_dependencies(NeverDHarnessAppearanceTests neverd-harness)
  target_compile_features(NeverDHarnessAppearanceTests PRIVATE cxx_std_20)
  qt_add_resources(NeverDHarnessAppearanceTests harness_test_icons PREFIX "/harness/icons" FILES ${_harness_logos})
  target_include_directories(NeverDHarnessAppearanceTests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
    "${harness_dir}" "${CMAKE_CURRENT_SOURCE_DIR}/../neverd-gui/app")
  target_link_libraries(NeverDHarnessAppearanceTests PRIVATE Qt6::Quick Qt6::Network Qt6::Test Qt6::Concurrent Qt6::Svg neverd-harness-translations neverd-harness-model-defaults)
  if(APPLE)
    target_link_libraries(NeverDHarnessAppearanceTests PRIVATE "-framework AppKit")
  elseif(MSVC)
    # The appearance suite exceeds the standard COFF section limit.
    target_compile_options(NeverDHarnessAppearanceTests PRIVATE /utf-8 /bigobj)
  endif()
  # On Windows the CTest output pipe can be empty even on assertion failure.
  add_test(NAME NeverDHarness.Appearance COMMAND NeverDHarnessAppearanceTests
    -o "${CMAKE_BINARY_DIR}/HarnessAppearance-qtest.txt,txt" -o "-,txt")
  set_tests_properties(NeverDHarness.Appearance PROPERTIES
    LABELS "NeverDHarness" ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
  add_test(NAME NeverDHarness.ScaledForm COMMAND NeverDHarnessAppearanceTests
    modelFormKeepsToolsVisible subscriptionSignInNeedsApprovalAndSave memorySourcesStayWithTheirEntry)
  add_test(NAME NeverDHarness.ScaledSteering COMMAND NeverDHarnessAppearanceTests
    queueFromBothComposers steerFromBothComposers)
  set_tests_properties(NeverDHarness.ScaledForm NeverDHarness.ScaledSteering PROPERTIES
    LABELS "NeverDHarness"
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software;QT_SCALE_FACTOR=2")
  qt_add_executable(NeverDHarnessMarkdownTests tests/MarkdownTests.cpp ${harness_document_sources})
  target_compile_features(NeverDHarnessMarkdownTests PRIVATE cxx_std_20)
  target_include_directories(NeverDHarnessMarkdownTests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}" "${harness_dir}" "${CMAKE_CURRENT_SOURCE_DIR}/../neverd-gui/app")
  target_link_libraries(NeverDHarnessMarkdownTests PRIVATE Qt6::Quick Qt6::Gui Qt6::Test)
  if(MSVC)
    target_compile_options(NeverDHarnessMarkdownTests PRIVATE /utf-8)
  endif()
  add_test(NAME NeverDHarness.Markdown COMMAND NeverDHarnessMarkdownTests)
  set_tests_properties(NeverDHarness.Markdown PROPERTIES
    LABELS "NeverDHarness" ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
  qt_add_executable(NeverDHarnessConversationHistoryTests tests/ConversationHistoryTests.cpp)
  target_compile_features(NeverDHarnessConversationHistoryTests PRIVATE cxx_std_20)
  target_link_libraries(NeverDHarnessConversationHistoryTests PRIVATE Qt6::Qml Qt6::Test)
  add_test(NAME NeverDHarness.ConversationHistory COMMAND NeverDHarnessConversationHistoryTests)
  set_tests_properties(NeverDHarness.ConversationHistory PROPERTIES LABELS "NeverDHarness")
  qt_add_executable(NeverDHarnessOfflineTests tests/OfflineQmlTests.cpp)
  target_compile_features(NeverDHarnessOfflineTests PRIVATE cxx_std_20)
  target_include_directories(NeverDHarnessOfflineTests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
  target_link_libraries(NeverDHarnessOfflineTests PRIVATE Qt6::Quick Qt6::Network Qt6::Test)
  if(MSVC)
    target_compile_options(NeverDHarnessOfflineTests PRIVATE /utf-8)
  endif()
  add_test(NAME NeverDHarness.Offline COMMAND NeverDHarnessOfflineTests)
  set_tests_properties(NeverDHarness.Offline PROPERTIES
    LABELS "NeverDHarness" TIMEOUT 60 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
  qt_add_executable(NeverDHarnessUpdateTests tests/HarnessUpdateTests.cpp
    app/HarnessUpdate.cpp)
  target_compile_features(NeverDHarnessUpdateTests PRIVATE cxx_std_20)
  target_include_directories(NeverDHarnessUpdateTests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../../include"
    "${CMAKE_CURRENT_SOURCE_DIR}/../neverd-gui/app")
  target_link_libraries(NeverDHarnessUpdateTests PRIVATE Qt6::Core Qt6::Gui
    Qt6::Network Qt6::Concurrent Qt6::Test NeverDUpdate neverd-harness-translations)
  add_test(NAME NeverDHarness.Update COMMAND NeverDHarnessUpdateTests)
  set_tests_properties(NeverDHarness.Update PROPERTIES
    LABELS "NeverDHarness;Update" TIMEOUT 30
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
  qt_add_executable(NeverDHarnessLifecycleTests tests/DesktopLifecycleTests.cpp)
  target_compile_features(NeverDHarnessLifecycleTests PRIVATE cxx_std_20)
  target_include_directories(NeverDHarnessLifecycleTests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/../../include")
  target_link_libraries(NeverDHarnessLifecycleTests PRIVATE Qt6::Core Qt6::Gui)
  if(MSVC)
    target_compile_options(NeverDHarnessLifecycleTests PRIVATE /utf-8)
  endif()
  add_test(NAME NeverDHarness.DesktopLifecycle COMMAND NeverDHarnessLifecycleTests)
  set_tests_properties(NeverDHarness.DesktopLifecycle PROPERTIES
    LABELS "NeverDHarness" TIMEOUT 60 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

  if(WIN32)
    qt_add_executable(NeverDHarnessFrameTests tests/WindowFrameTests.cpp
      platform/HarnessWindowFrame.cpp ../neverd-gui/app/platform/WindowFrameWindows.cpp)
    target_compile_features(NeverDHarnessFrameTests PRIVATE cxx_std_20)
    target_include_directories(NeverDHarnessFrameTests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
      "${CMAKE_CURRENT_SOURCE_DIR}/../neverd-gui/app")
    target_link_libraries(NeverDHarnessFrameTests PRIVATE Qt6::Quick Qt6::Test dwmapi)
    if(MSVC)
      target_compile_options(NeverDHarnessFrameTests PRIVATE /utf-8)
    endif()
    add_test(NAME NeverDHarness.WindowFrame COMMAND NeverDHarnessFrameTests)
    # Native hit testing needs real Win32 windows, whatever platform the
    # surrounding test run chose for the others. Without a console QtTest
    # writes to the debugger, so its findings go to stderr for the log.
    set_tests_properties(NeverDHarness.WindowFrame PROPERTIES LABELS "NeverDHarness"
      ENVIRONMENT "QT_QPA_PLATFORM=windows;QT_FORCE_STDERR_LOGGING=1")
  endif()
endif()
