cmake_minimum_required(VERSION 3.24)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(NeverDHarnessUi LANGUAGES CXX)
  find_package(Qt6 6.12 REQUIRED COMPONENTS Widgets Svg LinguistTools)
endif()

set(harness_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/neverd-harness")
add_library(neverd-harness-ui MODULE HarnessUiPlugin.cpp ChatTranscript.cpp
  "${harness_dir}/client/HarnessProcess.cpp" "${harness_dir}/platform/AppPaths.cpp")
set_target_properties(neverd-harness-ui PROPERTIES AUTOMOC ON
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_features(neverd-harness-ui PRIVATE cxx_std_20)
target_include_directories(neverd-harness-ui PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../../pluginsdk/gui" "${harness_dir}")
target_link_libraries(neverd-harness-ui PRIVATE Qt6::Widgets Qt6::Svg)
# Reuse the same Microsoft Codicon as the Harness chat command, including
# in a plugin built without the workbench's main resource bundle.
set(harness_icons "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/neverd-gui/resources/icons")
qt_add_resources(neverd-harness-ui harness_launcher
  PREFIX "/neverd-harness-ui/icons" BASE "${harness_icons}"
  FILES "${harness_icons}/comment.svg")
# The conversation's own catalogs, loaded for the workbench's language.
file(GLOB harness_ui_translations CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/i18n/*.ts")
if(harness_ui_translations)
  qt_add_translations(neverd-harness-ui TS_FILES ${harness_ui_translations}
    SOURCE_TARGETS neverd-harness-ui RESOURCE_PREFIX /neverd-harness-ui/i18n
    LUPDATE_TARGET neverd-harness-ui_lupdate
    LRELEASE_TARGET neverd-harness-ui_lrelease)
endif()
if(APPLE)
  set_property(TARGET neverd-harness-ui PROPERTY INSTALL_RPATH
    "@executable_path/../Frameworks")
endif()
if(MSVC)
  target_compile_options(neverd-harness-ui PRIVATE /utf-8 /W4)
endif()
set(harness_ui_package_dir plugins/neverd-harness-ui)
if(APPLE AND TARGET neverd-gui)
  set(harness_ui_package_dir PlugIns/neverd-harness-ui)
  set(harness_ui_install_dir
    "$<TARGET_BUNDLE_DIR_NAME:neverd-gui>/Contents/${harness_ui_package_dir}")
  if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    set(harness_ui_install_dir "NeverD.app/Contents/${harness_ui_package_dir}")
  endif()
  set(harness_ui_package_dir "../${harness_ui_package_dir}")
else()
  set(harness_ui_install_dir "bin/${harness_ui_package_dir}")
endif()
if(TARGET neverd-gui)
  # Use the same executable-relative plugin layout in the build and installation.
  set(harness_ui_output "$<TARGET_FILE_DIR:neverd-gui>/${harness_ui_package_dir}")
  set_target_properties(neverd-harness-ui PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${harness_ui_output}" RUNTIME_OUTPUT_DIRECTORY "${harness_ui_output}")
endif()
file(GENERATE OUTPUT "$<TARGET_FILE_DIR:neverd-harness-ui>/plugin.json"
  INPUT "${CMAKE_CURRENT_SOURCE_DIR}/plugin.json.in")
set_property(TARGET neverd-harness-ui PROPERTY NEVERD_PLUGIN_PACKAGE_DIR
  "${harness_ui_package_dir}")
install(TARGETS neverd-harness-ui
  LIBRARY DESTINATION "${harness_ui_install_dir}"
  RUNTIME DESTINATION "${harness_ui_install_dir}")
install(FILES "$<TARGET_FILE_DIR:neverd-harness-ui>/plugin.json"
  DESTINATION "${harness_ui_install_dir}")
