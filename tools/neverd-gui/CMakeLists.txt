cmake_minimum_required(VERSION 3.24)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(NeverDDesktop VERSION 3389.0.1 LANGUAGES C CXX)
  include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDReleaseIdentity.cmake")
  set(CMAKE_CXX_STANDARD 20)
  set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
  if(MSVC)
    add_compile_options(/utf-8)
  endif()
  include(CTest)
  include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDMimalloc.cmake")
  include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDHarness.cmake")
  include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDZlib.cmake")
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../neverd-worker" "${CMAKE_BINARY_DIR}/worker")
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../neverd-mcp" "${CMAKE_BINARY_DIR}/mcp")
endif()

if(NOT TARGET NeverDChecksum)
  include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDChecksum.cmake")
  if(NOT LLVM_INCLUDE_DIRS)
    find_package(LLVM REQUIRED CONFIG)
  endif()
  neverd_add_checksum()
endif()
if(NOT TARGET NeverDUpdate)
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../lib/update"
    "${CMAKE_CURRENT_BINARY_DIR}/update")
endif()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDJson.cmake")
include(${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDProjectDatabase.cmake)
neverd_add_project_database()
if(NOT TARGET neverd_plugin_host)
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../lib/plugin"
    "${CMAKE_CURRENT_BINARY_DIR}/plugin-host")
endif()
if(NOT TARGET neverd-plugin-host)
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../neverd-plugin-host"
    "${CMAKE_CURRENT_BINARY_DIR}/plugin-cli")
endif()

find_package(Qt6 6.12 REQUIRED COMPONENTS Core Gui Widgets Network LinguistTools Svg
  Sql Concurrent)
# Resolve the matching private packages when the public module packages do
# not export their targets. KDDockWidgets and the Wayland integration require
# private headers from the exact Qt build shipped with the application.
foreach(_neverd_private_module Gui Widgets)
  if(NOT TARGET Qt6::${_neverd_private_module}Private)
    find_package(Qt6 6.12 REQUIRED COMPONENTS ${_neverd_private_module}Private)
  endif()
endforeach()
qt_standard_project_setup(REQUIRES 6.12)
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDQtCrossHost.cmake")
neverd_redirect_qt_cross_host_tools()
include(FetchContent)
set(KDDockWidgets_FRONTENDS "qtwidgets" CACHE STRING "" FORCE)
set(KDDockWidgets_QT6 ON CACHE BOOL "" FORCE)
set(KDDockWidgets_STATIC ON CACHE BOOL "" FORCE)
set(KDDockWidgets_QML_MODULE OFF CACHE BOOL "" FORCE)
set(KDDockWidgets_EXAMPLES OFF CACHE BOOL "" FORCE)
set(KDDockWidgets_TESTS OFF CACHE BOOL "" FORCE)
set(KDDockWidgets_NO_SPDLOG ON CACHE BOOL "" FORCE)
set(KDDockWidgets_LINTER OFF CACHE BOOL "" FORCE)
FetchContent_Declare(neverd_docking
  URL https://github.com/KDAB/KDDockWidgets/archive/refs/tags/v2.4.1.tar.gz
  URL_HASH SHA256=5cd9495d9316cf6cc937bb328a7fd491c3248ef2469cfa42511f1039f6148aca
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(neverd_docking)
# The application embeds KDDockWidgets; its development SDK is not part of
# the desktop runtime install. Referenced targets still build normally.
set_property(DIRECTORY "${neverd_docking_SOURCE_DIR}" PROPERTY EXCLUDE_FROM_ALL TRUE)

if(NOT TARGET neverd_source_reading)
  add_subdirectory(../common/reading reading)
endif()

# Worker transport, request dispatch and MCP bridges: no widgets.
add_library(neverd_gui_core STATIC EngineClient.cpp QueryService.cpp PageDelta.cpp
  plugins/PluginManifest.cpp plugins/PluginJobs.cpp
  LibraryCodeView.cpp mcp/McpConnectionManager.cpp mcp/GuiSessionBroker.cpp)
target_include_directories(neverd_gui_core PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../include")
target_compile_features(neverd_gui_core PUBLIC cxx_std_20)
target_link_libraries(neverd_gui_core PUBLIC Qt6::Core Qt6::Gui Qt6::Network neverd_plugin_protocol
  PRIVATE neverd_source_reading)

# Offline package data, session and local journals. The dialog belongs to
# the workbench so it can use the shared controls without a reverse link.
add_library(neverd_gui_web STATIC
  web/ReviewJournal.cpp web/PackageSession.cpp web/FindingModel.cpp)
target_link_libraries(neverd_gui_web PUBLIC neverd_gui_core)

# The workbench: views, windows and the command set.
file(GLOB NEVERD_GUI_APP_SOURCES CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/app/*.cpp")
include(app/DesktopIpc.cmake)
list(REMOVE_ITEM NEVERD_GUI_APP_SOURCES
  "${CMAKE_CURRENT_SOURCE_DIR}/app/InstanceServer.cpp"
  "${CMAKE_CURRENT_SOURCE_DIR}/app/DeepLink.cpp")
add_library(neverd_gui_app STATIC ${NEVERD_GUI_APP_SOURCES} web/PackageReviewDialog.cpp
  "${CMAKE_CURRENT_SOURCE_DIR}/../../lib/sigs/SignatureInstall.cpp")
target_compile_definitions(neverd_gui_app PUBLIC
  NEVERD_VERSION_STRING="${PROJECT_VERSION}")
target_include_directories(neverd_gui_app PUBLIC
  "${CMAKE_CURRENT_SOURCE_DIR}/app"
  # Listing roles and address classes are shared with the worker, and
  # header-only tables such as the wide characters with the engine.
  "${CMAKE_CURRENT_SOURCE_DIR}/../neverd-worker"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../include"
  "${neverd_docking_SOURCE_DIR}/src")
target_include_directories(neverd_gui_app PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../../pluginsdk/gui")
target_link_libraries(neverd_gui_app PUBLIC neverd_desktop_ipc neverd_gui_core neverd_gui_web Qt6::Widgets Qt6::Svg
  Qt6::Sql Qt6::Concurrent KDAB::kddockwidgets NeverDProjectDatabase NeverDUpdate
  NeverDChecksum nlohmann_json::nlohmann_json)
# A window that draws its own frame tells the Wayland compositor where its
# shadow ends through Qt's private native window interface.
target_link_libraries(neverd_gui_app PRIVATE Qt6::GuiPrivate)
# How a window loses the system's title bar differs by platform
# (app/WindowFramePlatform.h).
# So does whether the desktop asks for high contrast (app/DesktopContrast.h).
if(WIN32)
  target_sources(neverd_gui_app PRIVATE app/platform/WindowFrameWindows.cpp
    app/platform/DesktopContrastWindows.cpp)
  target_link_libraries(neverd_gui_app PRIVATE dwmapi)
elseif(APPLE)
  enable_language(OBJCXX)
  target_sources(neverd_gui_app PRIVATE app/platform/WindowFrameMac.mm
    app/platform/DesktopContrastMac.mm)
  target_link_libraries(neverd_gui_app PRIVATE "-framework AppKit"
    "-framework Security" "-framework CoreFoundation")
else()
  target_sources(neverd_gui_app PRIVATE app/platform/WindowFrameUnix.cpp
    app/platform/DesktopContrastUnix.cpp)
endif()
file(GLOB NEVERD_GUI_ICONS CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/resources/icons/*.svg")
# The Codicons license is named, not globbed: a build without it must fail.
set(NEVERD_GUI_ICON_NOTICES
  "${CMAKE_CURRENT_SOURCE_DIR}/resources/icons/Codicons-LICENSE.txt"
  "${CMAKE_CURRENT_SOURCE_DIR}/resources/icons/README.md")
file(GLOB NEVERD_GUI_FONTS CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/resources/fonts/*.ttf"
  "${CMAKE_CURRENT_SOURCE_DIR}/resources/fonts/*.ttc"
  "${CMAKE_CURRENT_SOURCE_DIR}/resources/fonts/*-OFL.txt"
  "${CMAKE_CURRENT_SOURCE_DIR}/resources/fonts/README.md")
qt_add_resources(neverd_gui_app "workbench_assets" PREFIX /neverd
  BASE "${CMAKE_CURRENT_SOURCE_DIR}/resources"
  FILES ${NEVERD_GUI_ICONS} ${NEVERD_GUI_ICON_NOTICES} ${NEVERD_GUI_FONTS}
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/theme.qss"
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/theme-high-contrast.qss")
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/../../docs/assets/neverd-logo-dark.svg"
  PROPERTIES QT_RESOURCE_ALIAS "icons/app.svg")
set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/../../docs/assets/neverd-logo-light.svg"
  PROPERTIES QT_RESOURCE_ALIAS "brand/logo-light.svg")
qt_add_resources(neverd_gui_app "brand_assets" PREFIX /neverd
  FILES "${CMAKE_CURRENT_SOURCE_DIR}/../../docs/assets/neverd-logo-dark.svg"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../docs/assets/neverd-logo-light.svg")

qt_add_executable(neverd-gui WIN32 MACOSX_BUNDLE main.cpp)
neverd_link_mimalloc(neverd-gui COMPONENT NeverDDesktop)
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  set_target_properties(neverd-gui PROPERTIES MACOSX_BUNDLE_BUNDLE_NAME "neverd-gui"
    MACOSX_BUNDLE_GUI_IDENTIFIER "dev.neversight.neverd")
endif()
target_link_libraries(neverd-gui PRIVATE neverd_gui_app)
set(_gui_build_notices "$<TARGET_FILE_DIR:neverd-gui>/licenses")
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  set(_gui_build_notices "$<TARGET_BUNDLE_CONTENT_DIR:neverd-gui>/Resources/licenses")
endif()
add_custom_command(TARGET neverd-gui POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory "${_gui_build_notices}/sqlite"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_CURRENT_SOURCE_DIR}/../../LICENSES/sqlite/SOURCE.md"
    "${_gui_build_notices}/sqlite")
set(CMAKE_INSTALL_DEFAULT_COMPONENT_NAME NeverDDesktop)
file(GLOB NEVERD_GUI_FONT_NOTICES CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/resources/fonts/*-OFL.txt"
  "${CMAKE_CURRENT_SOURCE_DIR}/resources/fonts/README.md")
add_custom_command(TARGET neverd-gui POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory "${_gui_build_notices}/fonts"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${NEVERD_GUI_FONT_NOTICES}
    "${_gui_build_notices}/fonts")
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  install(FILES ${NEVERD_GUI_FONT_NOTICES} DESTINATION "NeverD.app/Contents/Resources/licenses/fonts")
elseif(APPLE)
  install(FILES ${NEVERD_GUI_FONT_NOTICES}
    DESTINATION "$<TARGET_BUNDLE_DIR_NAME:neverd-gui>/Contents/Resources/licenses/fonts")
else()
  install(FILES ${NEVERD_GUI_FONT_NOTICES} DESTINATION share/neverd/licenses/fonts)
endif()

add_custom_command(TARGET neverd-gui POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory "${_gui_build_notices}/icons"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${NEVERD_GUI_ICON_NOTICES}
    "${_gui_build_notices}/icons")
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  install(FILES ${NEVERD_GUI_ICON_NOTICES} DESTINATION "NeverD.app/Contents/Resources/licenses/icons")
elseif(APPLE)
  install(FILES ${NEVERD_GUI_ICON_NOTICES}
    DESTINATION "$<TARGET_BUNDLE_DIR_NAME:neverd-gui>/Contents/Resources/licenses/icons")
else()
  install(FILES ${NEVERD_GUI_ICON_NOTICES} DESTINATION share/neverd/licenses/icons)
endif()

file(GLOB NEVERD_TRANSLATIONS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/i18n/*.ts")
if(NEVERD_TRANSLATIONS)
  qt_add_translations(neverd-gui TS_FILES ${NEVERD_TRANSLATIONS}
    SOURCE_TARGETS neverd-gui neverd_gui_app neverd_gui_core neverd_gui_web
    QM_FILES_OUTPUT_VARIABLE NEVERD_QM_FILES)
  qt_add_resources(neverd-gui "app_translations" PREFIX /i18n
    BASE "${CMAKE_CURRENT_BINARY_DIR}" FILES ${NEVERD_QM_FILES})
endif()
# The MCP server ships beside the workbench, whose sessions it can attach to.
add_dependencies(neverd-gui neverd-worker neverd-mcp)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDBuildSignatures.cmake")
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  # The development bundle starts the matching worker built beside the app.
  add_custom_command(TARGET neverd-gui POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E create_symlink
      "$<PATH:RELATIVE_PATH,$<TARGET_FILE:neverd-worker>,$<TARGET_FILE_DIR:neverd-gui>>"
      "$<TARGET_FILE_DIR:neverd-gui>/$<TARGET_FILE_NAME:neverd-worker>"
    COMMAND ${CMAKE_COMMAND} -E create_symlink
      "$<PATH:RELATIVE_PATH,$<TARGET_FILE_DIR:neverd-worker>/signature,$<TARGET_FILE_DIR:neverd-gui>>"
      "$<TARGET_FILE_DIR:neverd-gui>/signature"
    VERBATIM)
endif()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDCommandAliases.cmake")
neverd_build_alias(neverd-gui nd-gui)
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDMacProduct.cmake")
  neverd_install_mac_product(neverd-gui "NeverD" nd-gui)
else()
  install(TARGETS neverd-gui RUNTIME DESTINATION bin BUNDLE DESTINATION .)
  neverd_install_alias(neverd-gui nd-gui)
endif()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDDesktopIcons.cmake")
neverd_desktop_icons(neverd-gui "NeverD Workbench")
install(FILES ../../pluginsdk/gui/GuiPluginUi.h DESTINATION include/neverd/gui)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR AND NEVERD_HARNESS_ENABLED)
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../neverd-harness-gui"
    "${CMAKE_BINARY_DIR}/harness-gui")
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../neverd-harness-tui"
    "${CMAKE_BINARY_DIR}/harness-tui")
endif()
if(NEVERD_HARNESS_ENABLED)
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../plugins/neverd-harness-ui" harness-ui)
  add_dependencies(neverd-gui neverd-harness-gui neverd-harness-tui neverd-harness-ui)
  target_compile_definitions(neverd-gui PRIVATE
    NEVERD_GUI_BUNDLES_HARNESS
    NEVERD_BUNDLED_HARNESS_PACKAGE_DIR="$<TARGET_PROPERTY:neverd-harness-ui,NEVERD_PLUGIN_PACKAGE_DIR>")
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
  qt_generate_deploy_script(TARGET neverd-gui OUTPUT_SCRIPT deploy_script
    CONTENT [[qt6_deploy_runtime_dependencies(EXECUTABLE "NeverD.app")]])
  install(PROGRAMS "$<TARGET_FILE:neverd-worker>" "$<TARGET_FILE:neverd-mcp>"
    DESTINATION "NeverD.app/Contents/MacOS")
else()
  qt_generate_deploy_app_script(TARGET neverd-gui OUTPUT_SCRIPT deploy_script
    NO_UNSUPPORTED_PLATFORM_ERROR)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CROSSCOMPILING)
    # Qt 6 skips Linux runtime deployment when cross-compiling. Deploy the Qt
    # libraries, plugins and translations with Qt's generic deploy path.
    qt_generate_deploy_script(TARGET neverd-gui OUTPUT_SCRIPT deploy_script
      CONTENT "
include(\"${CMAKE_BINARY_DIR}/.qt/QtDeploySupport.cmake\")
include(\"\${CMAKE_CURRENT_LIST_DIR}/neverd-gui-plugins.cmake\" OPTIONAL)
include(\"${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDLinuxCrossDeploy.cmake\")
qt6_deploy_runtime_dependencies(
    EXECUTABLE \"$<TARGET_FILE:neverd-gui>\"
    GENERATE_QT_CONF
)
")
  endif()
endif()
install(SCRIPT ${deploy_script})
# Applications remain independent executables, with one build/install entry
# for the enabled desktop product and its matching analysis helpers.
add_custom_target(neverd-desktop DEPENDS neverd-gui neverd-worker neverd-mcp neverd-plugin-host)
foreach(_desktop_application neverd-harness-gui neverd-harness neverd-harness-ui neverd)
  if(TARGET ${_desktop_application})
    add_dependencies(neverd-desktop ${_desktop_application})
  endif()
endforeach()
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/NeverDDesktopPackaging.cmake")

if(BUILD_TESTING)
  if(TARGET NeverDHarnessTests)
    add_test(NAME NeverDHarness.DesktopDiscovery
      COMMAND NeverDHarnessTests discoversInstalledDesktopProgramsFromTheCliDirectory)
    set_tests_properties(NeverDHarness.DesktopDiscovery PROPERTIES LABELS "NeverDHarness"
      ENVIRONMENT "NEVERD_TEST_GUI_WORKBENCH=$<TARGET_FILE:neverd-gui>;NEVERD_TEST_GUI_HARNESS=$<TARGET_FILE:neverd-harness-gui>;NEVERD_TEST_HARNESS_CLI=$<TARGET_FILE:neverd-harness>")
  endif()
  option(NEVERD_GUI_CI_DIAGNOSTICS
    "Write file diagnostics for GitHub Actions GUI test runners" OFF)
  set(_neverd_controller_test_log_args)
  set(_neverd_units_test_log_args)
  set(_neverd_update_test_log_args)
  set(_neverd_signature_test_log_args)
  if(NEVERD_GUI_CI_DIAGNOSTICS)
    if(NOT "$ENV{CI}" STREQUAL "true" OR
       NOT "$ENV{GITHUB_ACTIONS}" STREQUAL "true")
      message(FATAL_ERROR "GUI contract diagnostics require GitHub Actions")
    endif()
    set(_neverd_gui_ci_log_dir "${CMAKE_CURRENT_BINARY_DIR}/ci-diagnostics")
    file(MAKE_DIRECTORY "${_neverd_gui_ci_log_dir}")
    set(_neverd_controller_test_log_args
      -o "${_neverd_gui_ci_log_dir}/controller.txt,txt"
      -o "${_neverd_gui_ci_log_dir}/controller.xml,xml"
      -o "-,txt")
    # A crash loses what a pipe buffered; the file keeps each line.
    set(_neverd_units_test_log_args
      -o "${_neverd_gui_ci_log_dir}/units.txt,txt"
      -o "-,txt")
    # A Windows QtTest failure can reach CTest with an empty console log.
    set(_neverd_update_test_log_args
      -o "${_neverd_gui_ci_log_dir}/update.txt,txt"
      -o "-,txt")
    set(_neverd_signature_test_log_args
      -o "${_neverd_gui_ci_log_dir}/signature-download.txt,txt"
      -o "-,txt")
  endif()
  find_package(Qt6 6.12 REQUIRED COMPONENTS Test)
  if(APPLE)
    qt_add_executable(neverd-gui-mac-image-tests tests/platform/MacImageConversionTests.mm)
    target_link_libraries(neverd-gui-mac-image-tests PRIVATE
      Qt6::Widgets Qt6::Test "-framework CoreGraphics")
    add_test(NAME NeverDGuiMacImageConversion COMMAND neverd-gui-mac-image-tests)
    set_tests_properties(NeverDGuiMacImageConversion PROPERTIES
      ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
  endif()
  if(NEVERD_WORKER_REAL_ENGINE_TESTS)
    qt_add_executable(neverd-gui-lineage-tests tests/LineageTests.cpp)
    target_link_libraries(neverd-gui-lineage-tests PRIVATE neverd_gui_app Qt6::Test)
    target_compile_definitions(neverd-gui-lineage-tests PRIVATE
      TEST_LINEAGE_WORKER="$<TARGET_FILE:neverd-worker>")
    if(NEVERD_TRANSLATIONS)
      qt_add_resources(neverd-gui-lineage-tests "lineage_test_translations" PREFIX /i18n
        BASE "${CMAKE_CURRENT_BINARY_DIR}" FILES ${NEVERD_QM_FILES})
    endif()
    add_dependencies(neverd-gui-lineage-tests neverd-worker)
    set_target_properties(neverd-gui-lineage-tests PROPERTIES WIN32_EXECUTABLE FALSE)
    add_test(NAME NeverDGuiLineage COMMAND neverd-gui-lineage-tests)
    set_tests_properties(NeverDGuiLineage PROPERTIES
      ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 180 LABELS "NeverDBinaryDiff")
    qt_add_executable(neverd-gui-comparison-tests tests/ComparisonTests.cpp)
    target_link_libraries(neverd-gui-comparison-tests PRIVATE neverd_gui_app Qt6::Test)
    target_compile_definitions(neverd-gui-comparison-tests PRIVATE
      TEST_COMPARISON_WORKER="$<TARGET_FILE:neverd-worker>")
    if(NEVERD_TRANSLATIONS)
      qt_add_resources(neverd-gui-comparison-tests "comparison_test_translations" PREFIX /i18n
        BASE "${CMAKE_CURRENT_BINARY_DIR}" FILES ${NEVERD_QM_FILES})
    endif()
    add_dependencies(neverd-gui-comparison-tests neverd-worker)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
      set(_neverd_diff_effect_fixture "${CMAKE_CURRENT_BINARY_DIR}/comparison-effects.so")
      set(_neverd_diff_effect_source "${CMAKE_CURRENT_SOURCE_DIR}/../../unittests/diff/call_effects_fixture.c")
      add_custom_command(OUTPUT "${_neverd_diff_effect_fixture}"
        COMMAND "${CMAKE_C_COMPILER}" -shared -nostdlib -fPIC -O1 -fno-builtin
          -fno-asynchronous-unwind-tables -fno-stack-protector
          "${_neverd_diff_effect_source}"
          -o "${_neverd_diff_effect_fixture}"
        DEPENDS "${_neverd_diff_effect_source}"
        VERBATIM)
      add_custom_target(neverd-gui-comparison-effects-fixture DEPENDS "${_neverd_diff_effect_fixture}")
      add_dependencies(neverd-gui-comparison-tests neverd-gui-comparison-effects-fixture)
      target_compile_definitions(neverd-gui-comparison-tests PRIVATE
        TEST_COMPARISON_EFFECT_FIXTURE="${_neverd_diff_effect_fixture}")
    endif()
    set_target_properties(neverd-gui-comparison-tests PROPERTIES WIN32_EXECUTABLE FALSE)
    add_test(NAME NeverDGuiComparison COMMAND neverd-gui-comparison-tests)
    set_tests_properties(NeverDGuiComparison PROPERTIES
      ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120 LABELS "NeverDBinaryDiff")
  endif()

  if(NEVERD_WORKER_WEB_ENGINE_TESTS)
    qt_add_executable(neverd-gui-web-tests tests/WebReviewTests.cpp)
    target_link_libraries(neverd-gui-web-tests PRIVATE neverd_gui_app Qt6::Test)
    target_include_directories(neverd-gui-web-tests PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/../../unittests/web")
    target_compile_definitions(neverd-gui-web-tests PRIVATE
      TEST_WEB_WORKER="$<TARGET_FILE:neverd-worker>")
    add_dependencies(neverd-gui-web-tests neverd-worker)
    add_test(NAME NeverDGuiWebReview COMMAND neverd-gui-web-tests)
    set_tests_properties(NeverDGuiWebReview PROPERTIES
      ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120)
    set_target_properties(neverd-gui-web-tests PROPERTIES WIN32_EXECUTABLE FALSE)
  endif()
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_test(NAME NeverDDesktopArchives COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_desktop_archives.py")
  add_test(NAME NeverDWindowsInstaller COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_package_windows_installer.py")
  add_test(NAME NeverDGuiPluginSdk COMMAND "${Python3_EXECUTABLE}" -m unittest discover
    -s "${CMAKE_CURRENT_SOURCE_DIR}/../../pluginsdk/gui/tests" -v)
  add_test(NAME NeverDGuiPluginLaunch COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/plugin_launch_test.py"
    "$<TARGET_FILE:neverd-gui>")
  set_tests_properties(NeverDGuiPluginLaunch PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_FORCE_STDERR_LOGGING=1" TIMEOUT 30)
  target_sources(neverd-gui PRIVATE tests/WidgetsProbe.cpp)
  target_compile_definitions(neverd-gui PRIVATE NEVERD_GUI_TEST_PROBES=1)
  target_link_libraries(neverd-gui PRIVATE Qt6::Test)

  qt_add_executable(neverd-gui-query-tests tests/QueryServiceTests.cpp QueryService.cpp
    PageDelta.cpp)
  if(NOT TARGET neverd_binary_queries)
    add_subdirectory("../common/binary" nd-binary-queries)
  endif()
  target_link_libraries(neverd-gui-query-tests PRIVATE Qt6::Core Qt6::Test
    neverd_binary_queries)
  target_include_directories(neverd-gui-query-tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../include")
  add_test(NAME NeverDGuiQueries COMMAND neverd-gui-query-tests)
  set_tests_properties(NeverDGuiQueries PROPERTIES TIMEOUT 60)

  qt_add_executable(neverd-gui-library-view-tests tests/LibraryCodeViewTests.cpp)
  target_link_libraries(neverd-gui-library-view-tests PRIVATE neverd_gui_core Qt6::Test)
  target_compile_definitions(neverd-gui-library-view-tests PRIVATE
    TEST_C_COMPILER="${CMAKE_C_COMPILER}" TEST_CXX_COMPILER="${CMAKE_CXX_COMPILER}")
  add_test(NAME NeverDGuiLibraryView COMMAND neverd-gui-library-view-tests)
  set_tests_properties(NeverDGuiLibraryView PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)

  qt_add_executable(neverd-gui-update-tests tests/SoftwareUpdateTests.cpp
    tests/SoftwareUpdateTests.h)
  target_link_libraries(neverd-gui-update-tests PRIVATE neverd_gui_app Qt6::Test Qt6::Network)
  set_target_properties(neverd-gui-update-tests PROPERTIES WIN32_EXECUTABLE FALSE)
  add_test(NAME NeverDGuiUpdate
    COMMAND neverd-gui-update-tests ${_neverd_update_test_log_args})
  set_tests_properties(NeverDGuiUpdate PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)

  qt_add_executable(neverd-gui-signature-download-tests
    tests/SignatureDownloadTests.cpp)
  target_link_libraries(neverd-gui-signature-download-tests PRIVATE
    neverd_gui_app Qt6::Test Qt6::Network)
  set_target_properties(neverd-gui-signature-download-tests PROPERTIES
    WIN32_EXECUTABLE FALSE)
  add_test(NAME NeverDGuiSignatureDownload
    COMMAND neverd-gui-signature-download-tests ${_neverd_signature_test_log_args})
  set_tests_properties(NeverDGuiSignatureDownload PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30 LABELS "GUI;Signatures")

  qt_add_executable(neverd-gui-unit-tests tests/WorkbenchUnitTests.cpp)
  qt_add_executable(neverd-gui-wheel-tests tests/WheelInputTests.cpp)
  target_link_libraries(neverd-gui-wheel-tests PRIVATE neverd_gui_app Qt6::Test)
  set_target_properties(neverd-gui-wheel-tests PROPERTIES WIN32_EXECUTABLE FALSE)
  add_test(NAME NeverDGuiWheelInput COMMAND neverd-gui-wheel-tests)
  set_tests_properties(NeverDGuiWheelInput PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
  qt_add_executable(neverd-gui-appearance-tests tests/AppearanceTests.cpp)
  target_link_libraries(neverd-gui-appearance-tests PRIVATE neverd_gui_app Qt6::Test)
  set_target_properties(neverd-gui-appearance-tests PROPERTIES WIN32_EXECUTABLE FALSE)
  add_test(NAME NeverDGuiAppearance COMMAND neverd-gui-appearance-tests)
  set_tests_properties(NeverDGuiAppearance PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
  # A standalone SDK desktop may already supply a matching CLI.
  if(NEVERD_WORKER_REAL_ENGINE_TESTS AND (TARGET neverd OR EXISTS "${NEVERD_DESKTOP_CLI}"))
    qt_add_executable(neverd-gui-object-inspector-tests tests/ObjectInspectorViewTests.cpp)
    target_link_libraries(neverd-gui-object-inspector-tests PRIVATE neverd_gui_app Qt6::Test)
    set_target_properties(neverd-gui-object-inspector-tests PROPERTIES WIN32_EXECUTABLE FALSE)
    target_compile_definitions(neverd-gui-object-inspector-tests PRIVATE TEST_OBJECT_WORKER="$<TARGET_FILE:neverd-worker>")
    add_dependencies(neverd-gui-object-inspector-tests neverd-worker)
    if(TARGET neverd)
      target_compile_definitions(neverd-gui-object-inspector-tests PRIVATE TEST_OBJECT_CLI="$<TARGET_FILE:neverd>")
      add_dependencies(neverd-gui-object-inspector-tests neverd)
    else()
      target_compile_definitions(neverd-gui-object-inspector-tests PRIVATE TEST_OBJECT_CLI="${NEVERD_DESKTOP_CLI}")
    endif()
    add_test(NAME NeverDGuiObjectInspector COMMAND neverd-gui-object-inspector-tests)
    set_tests_properties(NeverDGuiObjectInspector PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 90 LABELS "GUI;ObjectInspector")
  endif()
  if(NEVERD_WORKER_REAL_ENGINE_TESTS AND TARGET neverd)
    qt_add_executable(neverd-gui-model-scan-tests tests/ModelScanDialogTests.cpp)
    target_link_libraries(neverd-gui-model-scan-tests PRIVATE neverd_gui_app Qt6::Test)
    set_target_properties(neverd-gui-model-scan-tests PROPERTIES WIN32_EXECUTABLE FALSE)
    target_compile_definitions(neverd-gui-model-scan-tests PRIVATE
      TEST_MODEL_CLI="$<TARGET_FILE:neverd>" TEST_MODEL_WORKER="$<TARGET_FILE:neverd-worker>")
    add_dependencies(neverd-gui-model-scan-tests neverd neverd-worker)
    add_test(NAME NeverDGuiModelScan COMMAND neverd-gui-model-scan-tests)
    set_tests_properties(NeverDGuiModelScan PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60 LABELS "GUI;Model")
    function(add_script_recovery_dialog_test language manifest)
      string(TOLOWER "${language}" lower)
      string(TOUPPER "${language}" upper)
      set(target "neverd-gui-${lower}-tests")
      qt_add_executable(${target} tests/${language}RecoveryDialogTests.cpp)
      target_link_libraries(${target} PRIVATE neverd_gui_app Qt6::Test)
      set_target_properties(${target} PROPERTIES WIN32_EXECUTABLE FALSE)
      target_compile_definitions(${target} PRIVATE
        TEST_${upper}_CLI="$<TARGET_FILE:neverd>" TEST_${upper}_WORKER="$<TARGET_FILE:neverd-worker>"
        TEST_${upper}_MANIFEST="${CMAKE_CURRENT_SOURCE_DIR}/../../unittests/${lower}/fixtures/${manifest}")
      add_dependencies(${target} neverd neverd-worker)
      add_test(NAME NeverDGui${language}Recovery COMMAND ${target})
      set_tests_properties(NeverDGui${language}Recovery PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120)
    endfunction()
    add_script_recovery_dialog_test(JVM jars.json)
    add_script_recovery_dialog_test(Lua dumps.json)
    add_script_recovery_dialog_test(Python artifacts.json)
  endif()
  if(NEVERD_WORKER_REAL_ENGINE_TESTS)
    qt_add_executable(neverd-gui-bytecode-tests tests/BytecodeTests.cpp)
    target_link_libraries(neverd-gui-bytecode-tests PRIVATE neverd_gui_app Qt6::Test)
    set_target_properties(neverd-gui-bytecode-tests PROPERTIES WIN32_EXECUTABLE FALSE)
    if(NEVERD_TRANSLATIONS)
      qt_add_resources(neverd-gui-bytecode-tests "bytecode_test_translations" PREFIX /i18n
        BASE "${CMAKE_CURRENT_BINARY_DIR}" FILES ${NEVERD_QM_FILES})
    endif()
    target_compile_definitions(neverd-gui-bytecode-tests PRIVATE
      TEST_WORKER="$<TARGET_FILE:neverd-worker>"
      TEST_MANIFESTS="${CMAKE_CURRENT_SOURCE_DIR}/../../unittests")
    add_dependencies(neverd-gui-bytecode-tests neverd-worker)
    add_test(NAME NeverDGuiBytecode COMMAND neverd-gui-bytecode-tests)
    set_tests_properties(NeverDGuiBytecode PROPERTIES
      ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120 LABELS "GUI;Bytecode")
  endif()
  qt_add_executable(neverd-gui-safety-scan-tests tests/SafetyScanDialogTests.cpp)
  target_link_libraries(neverd-gui-safety-scan-tests PRIVATE neverd_gui_app Qt6::Test)
  set_target_properties(neverd-gui-safety-scan-tests PROPERTIES WIN32_EXECUTABLE FALSE)
  if(NEVERD_WORKER_REAL_ENGINE_TESTS AND TARGET neverd)
    target_compile_definitions(neverd-gui-safety-scan-tests PRIVATE
      TEST_SAFETY_CLI="$<TARGET_FILE:neverd>"
      TEST_SAFETY_WORKER="$<TARGET_FILE:neverd-worker>"
      TEST_SAFETY_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/../../unittests/safety/fixtures/binaries/safety_cases_elf_x64")
    add_dependencies(neverd-gui-safety-scan-tests neverd neverd-worker)
  endif()
  add_test(NAME NeverDGuiSafetyScan COMMAND neverd-gui-safety-scan-tests)
  set_tests_properties(NeverDGuiSafetyScan PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

  qt_add_executable(neverd-gui-x87-tests tests/X87CapabilitiesTests.cpp)
  target_link_libraries(neverd-gui-x87-tests PRIVATE neverd_gui_app Qt6::Test)
  if(NEVERD_TRANSLATIONS)
    qt_add_resources(neverd-gui-x87-tests "x87_test_translations" PREFIX /i18n
      BASE "${CMAKE_CURRENT_BINARY_DIR}" FILES ${NEVERD_QM_FILES})
  endif()
  set_target_properties(neverd-gui-x87-tests PROPERTIES WIN32_EXECUTABLE FALSE)
  if(NEVERD_WORKER_REAL_ENGINE_TESTS)
    target_compile_definitions(neverd-gui-x87-tests PRIVATE TEST_REAL_WORKER="$<TARGET_FILE:neverd-worker>")
    add_dependencies(neverd-gui-x87-tests neverd-worker)
  endif()
  add_test(NAME NeverDGuiX87Capabilities COMMAND neverd-gui-x87-tests)
  set_tests_properties(NeverDGuiX87Capabilities PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
  qt_add_executable(neverd-gui-instruction-help-tests tests/InstructionHelpTests.cpp)
  target_link_libraries(neverd-gui-instruction-help-tests PRIVATE neverd_gui_app Qt6::Test)
  set_target_properties(neverd-gui-instruction-help-tests PROPERTIES WIN32_EXECUTABLE FALSE)
  if(NEVERD_WORKER_REAL_ENGINE_TESTS)
    target_compile_definitions(neverd-gui-instruction-help-tests PRIVATE TEST_REAL_WORKER="$<TARGET_FILE:neverd-worker>")
    add_dependencies(neverd-gui-instruction-help-tests neverd-worker)
  endif()
  add_test(NAME NeverDGuiInstructionHelp COMMAND neverd-gui-instruction-help-tests)
  set_tests_properties(NeverDGuiInstructionHelp PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120)
  qt_add_executable(neverd-gui-ir-help-tests tests/IRHelpTests.cpp)
  target_link_libraries(neverd-gui-ir-help-tests PRIVATE neverd_gui_app Qt6::Test)
  set_target_properties(neverd-gui-ir-help-tests PROPERTIES WIN32_EXECUTABLE FALSE)
  # The explanation asks the engine in the interface language, and the window
  # around it must read in that language as well.
  if(NEVERD_TRANSLATIONS)
    qt_add_resources(neverd-gui-ir-help-tests "ir_help_test_translations" PREFIX /i18n
      BASE "${CMAKE_CURRENT_BINARY_DIR}" FILES ${NEVERD_QM_FILES})
  endif()
  if(NEVERD_WORKER_REAL_ENGINE_TESTS)
    target_compile_definitions(neverd-gui-ir-help-tests PRIVATE TEST_REAL_WORKER="$<TARGET_FILE:neverd-worker>")
    add_dependencies(neverd-gui-ir-help-tests neverd-worker)
  endif()
  add_test(NAME NeverDGuiIRHelp COMMAND neverd-gui-ir-help-tests)
  set_tests_properties(NeverDGuiIRHelp PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 240)
  qt_add_executable(neverd-gui-unwind-tests tests/UnwindInfoTests.cpp)
  target_link_libraries(neverd-gui-unwind-tests PRIVATE neverd_gui_app Qt6::Test)
  set_target_properties(neverd-gui-unwind-tests PROPERTIES WIN32_EXECUTABLE FALSE)
  add_test(NAME NeverDGuiUnwindInfo COMMAND neverd-gui-unwind-tests)
  # Reuse the existing read-only inspection dialog test environment/budget.
  get_property(_neverd_gui_inspection_timeout TEST NeverDGuiX87Capabilities
    PROPERTY TIMEOUT)
  get_property(_neverd_gui_inspection_environment TEST NeverDGuiX87Capabilities
    PROPERTY ENVIRONMENT)
  set_tests_properties(NeverDGuiUnwindInfo PROPERTIES
    ENVIRONMENT "${_neverd_gui_inspection_environment}"
    TIMEOUT "${_neverd_gui_inspection_timeout}")
  if(NEVERD_WORKER_REAL_ENGINE_TESTS)
    qt_add_executable(neverd-gui-source-types-tests tests/SourceVariableTypesTests.cpp)
    target_link_libraries(neverd-gui-source-types-tests PRIVATE neverd_gui_app Qt6::Test)
    target_compile_definitions(neverd-gui-source-types-tests PRIVATE TEST_REAL_WORKER="$<TARGET_FILE:neverd-worker>")
    add_dependencies(neverd-gui-source-types-tests neverd-worker)
    set_target_properties(neverd-gui-source-types-tests PROPERTIES WIN32_EXECUTABLE FALSE)
    add_test(NAME NeverDGuiSourceVariableTypes COMMAND neverd-gui-source-types-tests)
    set_tests_properties(NeverDGuiSourceVariableTypes PROPERTIES
      ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 180)
    if(TARGET neverd-python-plugin-sdk)
      qt_add_executable(neverd-gui-processor-tests tests/ProcessorPluginTests.cpp)
      target_link_libraries(neverd-gui-processor-tests PRIVATE neverd_gui_app Qt6::Test)
      target_compile_definitions(neverd-gui-processor-tests PRIVATE
        TEST_REAL_WORKER="$<TARGET_FILE:neverd-worker>"
        TEST_PROCESSOR_PYTHON="${Python3_EXECUTABLE}"
        TEST_PROCESSOR_SDK="$<TARGET_FILE_DIR:neverd_shared>/sdk/python")
      add_dependencies(neverd-gui-processor-tests neverd-worker neverd-python-plugin-sdk)
      set_target_properties(neverd-gui-processor-tests PROPERTIES WIN32_EXECUTABLE FALSE)
      add_test(NAME NeverDGuiProcessorPlugin COMMAND neverd-gui-processor-tests)
      set_tests_properties(NeverDGuiProcessorPlugin PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 180)
    endif()
  endif()
  # The window system interface sets the application's active state, which
  # the progress bar's animation follows.
  target_link_libraries(neverd-gui-unit-tests PRIVATE neverd_gui_app Qt6::Test
    Qt6::GuiPrivate)
  # A console program on Windows too, so CTest records what failed.
  set_target_properties(neverd-gui-unit-tests PROPERTIES WIN32_EXECUTABLE FALSE)
  add_test(NAME NeverDGuiUnits COMMAND neverd-gui-unit-tests
    ${_neverd_units_test_log_args})
  set_tests_properties(NeverDGuiUnits PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)

  qt_add_executable(neverd-gui-docking-tests tests/DockingTests.cpp)
  target_link_libraries(neverd-gui-docking-tests PRIVATE neverd_gui_app Qt6::Test)
  if(TARGET neverd-worker-test-server)
    target_compile_definitions(neverd-gui-docking-tests PRIVATE
      TEST_WORKER="$<TARGET_FILE:neverd-worker-test-server>")
    add_dependencies(neverd-gui-docking-tests neverd-worker-test-server)
  endif()
  if(APPLE)
    target_sources(neverd-gui-docking-tests PRIVATE
      tests/platform/NativeWindowStateMac.mm)
    target_sources(neverd-gui-unit-tests PRIVATE
      tests/platform/NativeWindowStateMac.mm)
    # Cocoa window moving/resizing needs real native pointer events, not
    # synthetic Qt events without a current NSEvent.
    target_link_libraries(neverd-gui-docking-tests PRIVATE "-framework ApplicationServices")
  endif()
  set_target_properties(neverd-gui-docking-tests PROPERTIES WIN32_EXECUTABLE FALSE)
  add_test(NAME NeverDGuiDocking COMMAND neverd-gui-docking-tests)
  set_tests_properties(NeverDGuiDocking PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

  # The fixture SDK cannot load the PE or publish real worker history.
  if(NEVERD_WORKER_REAL_ENGINE_TESTS AND TARGET neverd-harness-gui AND
     TARGET neverd-harness-ui AND TARGET neverd-worker)
    find_package(Qt6 6.12 REQUIRED COMPONENTS Quick)
    set(harness_dir "${CMAKE_CURRENT_SOURCE_DIR}/../neverd-harness")
    set(harness_gui_dir "${CMAKE_CURRENT_SOURCE_DIR}/../neverd-harness-gui")
    get_target_property(harness_client_sources neverd-harness-gui NEVERD_CLIENT_SOURCES)
    get_target_property(harness_document_sources neverd-harness-gui NEVERD_DOCUMENT_SOURCES)
    qt_add_executable(NeverDHarnessHandoffTests tests/HandoffTests.cpp ${harness_client_sources}
      "${harness_gui_dir}/platform/HarnessAppearance.cpp" ${harness_document_sources})
    target_include_directories(NeverDHarnessHandoffTests PRIVATE "${harness_dir}" "${harness_gui_dir}")
    target_compile_definitions(NeverDHarnessHandoffTests PRIVATE
      TEST_HARNESS_UI="$<TARGET_FILE_DIR:neverd-harness-ui>/plugin.json"
      TEST_MCP="$<TARGET_FILE:neverd-mcp>"
      TEST_FIXTURE_MCP="$<TARGET_FILE:NeverDHarnessFixtureMcp>"
      TEST_PYTHON="${Python3_EXECUTABLE}"
      TEST_EVIDENCE="${harness_dir}/tests/WorkbenchEvidence.py"
      TEST_HARNESS_CLI="$<TARGET_FILE:neverd-harness>"
      TEST_WORKER="$<TARGET_FILE:neverd-worker>"
      TEST_QML="${harness_gui_dir}/ui/"
      TEST_CODEC="${harness_dir}/tests/fixtures/message_codec.c")
    target_link_libraries(NeverDHarnessHandoffTests PRIVATE neverd_gui_app
      neverd-harness-model-defaults neverd-harness-translations Qt6::Quick Qt6::Test)
    add_dependencies(NeverDHarnessHandoffTests neverd-harness-ui neverd-harness neverd-worker
      neverd-mcp NeverDHarnessFixtureMcp)
    add_test(NAME NeverDHarness.Handoff COMMAND NeverDHarnessHandoffTests
      -o "${CMAKE_BINARY_DIR}/Handoff-qtest.txt,txt" -o "-,txt")
    set_tests_properties(NeverDHarness.Handoff PROPERTIES
      ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software"
      LABELS "NeverDHarness;NeverDGui" TIMEOUT 240)
  endif()
  if(TARGET neverd-worker-test-server)
    qt_add_executable(neverd-gui-plugin-tests tests/PluginTests.cpp)
    target_link_libraries(neverd-gui-plugin-tests PRIVATE neverd_gui_app Qt6::Test)
    target_compile_definitions(neverd-gui-plugin-tests PRIVATE
      TEST_WORKER="$<TARGET_FILE:neverd-worker-test-server>"
      TEST_PYTHON="${Python3_EXECUTABLE}"
      TEST_PROVIDER_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/../../unittests/plugin/process_provider.py"
      TEST_GUI_SDK="${CMAKE_CURRENT_SOURCE_DIR}/../../pluginsdk/gui")
    add_dependencies(neverd-gui-plugin-tests neverd-worker-test-server)
    add_test(NAME NeverDGuiPlugins COMMAND neverd-gui-plugin-tests
      -o "${CMAKE_CURRENT_BINARY_DIR}/plugin-tests.txt,txt")
    set_tests_properties(NeverDGuiPlugins PROPERTIES
      ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
    add_library(neverd-native-selection-ui MODULE tests/NativeSelectionUi.cpp)
    set_target_properties(neverd-native-selection-ui PROPERTIES AUTOMOC ON)
    target_compile_features(neverd-native-selection-ui PRIVATE cxx_std_20)
    target_include_directories(neverd-native-selection-ui PRIVATE ../../pluginsdk/gui)
    target_link_libraries(neverd-native-selection-ui PRIVATE Qt6::Widgets)
    qt_add_executable(neverd-gui-native-ui-tests tests/NativeUiTests.cpp)
    target_link_libraries(neverd-gui-native-ui-tests PRIVATE neverd_gui_app Qt6::Test)
    target_compile_definitions(neverd-gui-native-ui-tests PRIVATE
      TEST_WORKER="$<TARGET_FILE:neverd-worker-test-server>"
      TEST_NATIVE_UI="$<TARGET_FILE:neverd-native-selection-ui>")
    add_dependencies(neverd-gui-native-ui-tests neverd-worker-test-server neverd-native-selection-ui)
    if(TARGET neverd-harness-ui)
      target_compile_definitions(neverd-gui-native-ui-tests PRIVATE
        TEST_HARNESS_UI="$<TARGET_FILE_DIR:neverd-harness-ui>/plugin.json"
        TEST_MCP="$<TARGET_FILE:neverd-mcp>")
      add_dependencies(neverd-gui-native-ui-tests neverd-harness-ui neverd-harness neverd-mcp)
      if(NEVERD_WORKER_REAL_ENGINE_TESTS)
        target_compile_definitions(neverd-gui-native-ui-tests PRIVATE
          TEST_DOCUMENT_WORKER="$<TARGET_FILE:neverd-worker>"
          TEST_MANIFESTS="${CMAKE_CURRENT_SOURCE_DIR}/../../unittests")
        add_dependencies(neverd-gui-native-ui-tests neverd-worker)
      endif()
    endif()
    set_target_properties(neverd-gui-native-ui-tests PROPERTIES WIN32_EXECUTABLE FALSE)
    add_test(NAME NeverDGuiNativeUi COMMAND neverd-gui-native-ui-tests
      -o "${CMAKE_BINARY_DIR}/NativeUi-qtest.txt,txt" -o "-,txt")
    # The linked suite also opens real documents and exercises both chat
    # routes. Share Handoff's suite budget, not the fixture-only watchdog.
    if(TEST NeverDHarness.Handoff)
      get_property(_native_ui_timeout TEST NeverDHarness.Handoff PROPERTY TIMEOUT)
    else()
      set(_native_ui_timeout 60)
    endif()
    set_tests_properties(NeverDGuiNativeUi PROPERTIES
      ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT "${_native_ui_timeout}")
    if(WIN32 AND TARGET neverd-harness-ui)
      set_tests_properties(NeverDGuiNativeUi PROPERTIES ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:$<TARGET_FILE_DIR:neverd_shared>")
    endif()
    qt_add_executable(neverd-gui-symbol-tests tests/MicrosoftSymbolsTests.cpp)
    target_link_libraries(neverd-gui-symbol-tests PRIVATE neverd_gui_app Qt6::Test)
    target_compile_definitions(neverd-gui-symbol-tests PRIVATE
      TEST_WORKER="$<TARGET_FILE:neverd-worker-test-server>")
    add_dependencies(neverd-gui-symbol-tests neverd-worker-test-server)
    set_target_properties(neverd-gui-symbol-tests PROPERTIES WIN32_EXECUTABLE FALSE)
    add_test(NAME NeverDGuiMicrosoftSymbols COMMAND neverd-gui-symbol-tests)
    set_tests_properties(NeverDGuiMicrosoftSymbols PROPERTIES
      ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

    qt_add_executable(neverd-gui-tests tests/WorkbenchTests.cpp)
    # The controller suite exceeds the standard COFF section limit on MSVC.
    if(MSVC)
      target_compile_options(neverd-gui-tests PRIVATE /bigobj)
    endif()
    if(APPLE)
      target_sources(neverd-gui-tests PRIVATE tests/platform/NativeWindowStateMac.mm)
      target_link_libraries(neverd-gui-tests PRIVATE "-framework ApplicationServices")
    endif()
    target_link_libraries(neverd-gui-tests PRIVATE neverd_gui_app Qt6::Test)
    target_compile_definitions(neverd-gui-tests PRIVATE
      TEST_WORKER="$<TARGET_FILE:neverd-worker-test-server>"
      TEST_GUI="$<TARGET_FILE:neverd-gui>")
    add_dependencies(neverd-gui-tests neverd-worker-test-server neverd-gui)
    if(NEVERD_WORKER_REAL_ENGINE_TESTS)
      find_program(_neverd_fast_test_mc NAMES llvm-mc-${LLVM_VERSION_MAJOR} llvm-mc
        HINTS "${LLVM_TOOLS_BINARY_DIR}")
      target_compile_definitions(neverd-gui-tests PRIVATE
        TEST_REAL_WORKER="$<TARGET_FILE:neverd-worker>"
        TEST_FAST_LLVM_MC="${_neverd_fast_test_mc}"
        TEST_SOURCE_PATCH_INPUTS="${CMAKE_CURRENT_SOURCE_DIR}/../../unittests/Inputs/source-patch")
      add_dependencies(neverd-gui-tests neverd-worker)
    endif()
    add_test(NAME NeverDGuiController COMMAND neverd-gui-tests
      ${_neverd_controller_test_log_args})
    # The full controller inventory takes about ten minutes on hosted macOS
    # runners and grows with it. Individual waits still use the test's own
    # bounded operation deadlines; this limit only ends a hung run.
    set_tests_properties(NeverDGuiController PROPERTIES
      ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 1800)
    # A view that repaints the rows a change reaches relies on a row keeping
    # to itself where the display's scale is no whole number and its edges
    # round: the same tests at such a scale.
    add_test(NAME NeverDGuiPaintedRowsScaled COMMAND neverd-gui-tests
      aChangePaintsTheRowsItReachesAndNoOther
      aBracketsPartnerIsPaintedAgainInItsOwnRow
      aRowIsPaintedAgainForItsNumberItsMarkOrItsPlaceAlone
      aChangeToTheListingPaintsTheRowsItReachesAndNoOther
      aPatchedItemsRowIsPaintedOnceItsPatchIsKnown
      theViewsThatShowAnEditGoAheadOfTheOthersAtItsRevision)
    set_tests_properties(NeverDGuiPaintedRowsScaled PROPERTIES
      ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_SCALE_FACTOR=1.25" TIMEOUT 180)
    qt_add_executable(neverd-gui-patch-tests tests/PatchTests.cpp)
    target_link_libraries(neverd-gui-patch-tests PRIVATE neverd_gui_app Qt6::Test)
    target_compile_definitions(neverd-gui-patch-tests PRIVATE
      TEST_WORKER="$<TARGET_FILE:neverd-worker-test-server>")
    add_dependencies(neverd-gui-patch-tests neverd-worker-test-server)
    add_test(NAME NeverDGuiPatchKeys COMMAND neverd-gui-patch-tests
      allSecondKeysOwnNativeShortcutDispatch cancelledAndRepeatedKeysNeverPatch
      secondKeyPatchesThroughTheNativePopup patchEditorDismissalDoesNotApply
      patchEditorKeepsFirstPaintGeometry patchEditorDragsAndRetainsPosition
      patchPopupFollowsItsOrigin patchHistoryKeepsUnchangedFunctionRows
      patchColorsStayVisibleAcrossUnrelatedEdits)
    set_tests_properties(NeverDGuiPatchKeys PROPERTIES
      ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 180)
    if(NEVERD_WORKER_REAL_ENGINE_TESTS)
      add_dependencies(neverd-gui-patch-tests neverd-worker)
      add_test(NAME NeverDGuiNativePatchKeys COMMAND neverd-gui-patch-tests
        nativeInstructionKeysApplyUndoAndRedo)
      set_tests_properties(NeverDGuiNativePatchKeys PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;NEVERD_PATCH_NATIVE_WORKER=$<TARGET_FILE:neverd-worker>"
        TIMEOUT 180)
    endif()
    add_test(NAME NeverDGuiWidgets COMMAND neverd-gui --widgets-test
      --worker $<TARGET_FILE:neverd-worker-test-server>)
    set_tests_properties(NeverDGuiWidgets PROPERTIES
      ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
  endif()

  qt_add_executable(neverd-mcp-qt-tests mcp/tests/test_mcp.cpp)
  target_link_libraries(neverd-mcp-qt-tests PRIVATE neverd_gui_core Qt6::Test)
  target_include_directories(neverd-mcp-qt-tests PRIVATE mcp)
  target_compile_definitions(neverd-mcp-qt-tests PRIVATE
    TEST_PYTHON="${Python3_EXECUTABLE}" TEST_SERVER="${CMAKE_CURRENT_SOURCE_DIR}/mcp/tests/fake_mcp.py")
  add_test(NAME NeverDMcpQt COMMAND neverd-mcp-qt-tests)
  set_tests_properties(NeverDMcpQt PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_FORCE_STDERR_LOGGING=1" TIMEOUT 30)
  if(NEVERD_WORKER_REAL_ENGINE_TESTS)
    add_test(NAME NeverDGuiAnalysis COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/analysis_probe_test.py"
      "$<TARGET_FILE:neverd-gui>" "$<TARGET_FILE:neverd_shared>")
    set_tests_properties(NeverDGuiAnalysis PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60 SKIP_RETURN_CODE 77)
  endif()
  add_test(NAME NeverDGuiSmoke COMMAND neverd-gui --smoke-test)
  set_tests_properties(NeverDGuiSmoke PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 15)
  add_test(NAME NeverDGuiLinksCLI COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/link_cli_test.py" "$<TARGET_FILE:neverd-gui>")
  set_tests_properties(NeverDGuiLinksCLI PROPERTIES TIMEOUT 120)
  if(NEVERD_TRANSLATIONS)
    qt_add_executable(neverd-gui-language-tests tests/LanguageSwitchTests.cpp)
    target_link_libraries(neverd-gui-language-tests PRIVATE neverd_gui_app Qt6::Test)
    target_compile_definitions(neverd-gui-language-tests PRIVATE
      TEST_PYTHON="${Python3_EXECUTABLE}" TEST_SERVER="${CMAKE_CURRENT_SOURCE_DIR}/mcp/tests/fake_mcp.py")
    qt_add_resources(neverd-gui-language-tests "test_translations" PREFIX /i18n
      BASE "${CMAKE_CURRENT_BINARY_DIR}" FILES ${NEVERD_QM_FILES})
    add_test(NAME NeverDGuiLanguages COMMAND neverd-gui-language-tests)
    set_tests_properties(NeverDGuiLanguages PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
  endif()
  # These are console test runners, even though they exercise Qt GUI objects.
  # Keep their diagnostics connected to CTest's stdout on Windows.
  foreach(_neverd_gui_test IN ITEMS neverd-gui-tests neverd-gui-unit-tests
      neverd-gui-patch-tests
      neverd-gui-plugin-tests
      neverd-gui-library-view-tests neverd-gui-query-tests neverd-mcp-qt-tests
      neverd-gui-language-tests NeverDHarnessHandoffTests)
    if(TARGET ${_neverd_gui_test})
      set_target_properties(${_neverd_gui_test} PROPERTIES WIN32_EXECUTABLE FALSE)
    endif()
  endforeach()
endif()

if(BUILD_TESTING AND NEVERD_WORKER_REAL_ENGINE_TESTS)
  qt_add_executable(neverd-gui-analysis-section-tests tests/AnalysisSectionTests.cpp)
  target_link_libraries(neverd-gui-analysis-section-tests PRIVATE neverd_gui_app Qt6::Test)
  target_compile_definitions(neverd-gui-analysis-section-tests PRIVATE
    TEST_REAL_WORKER="$<TARGET_FILE:neverd-worker>")
  set_target_properties(neverd-gui-analysis-section-tests PROPERTIES WIN32_EXECUTABLE FALSE)
  add_dependencies(neverd-gui-analysis-section-tests neverd-worker)
  add_test(NAME NeverDGuiAnalysisSections COMMAND neverd-gui-analysis-section-tests
    -o "${CMAKE_CURRENT_BINARY_DIR}/analysis-section-tests.txt,txt")
  set_tests_properties(NeverDGuiAnalysisSections PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
endif()
