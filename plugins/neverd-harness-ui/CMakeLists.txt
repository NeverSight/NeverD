cmake_minimum_required(VERSION 3.24)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(NeverDHarnessUi LANGUAGES CXX)
  find_package(Qt6 6.12 REQUIRED COMPONENTS Widgets Svg LinguistTools)
endif()

set(harness_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/neverd-harness")
set(chat_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/neverd-harness-gui/app")
add_library(neverd-harness-ui MODULE
  HarnessUiPlugin.cpp
  ChatEvidence.cpp
  ChatExecution.cpp
  ChatFind.cpp
  ChatImages.cpp
  "${harness_dir}/client/ImageInput.cpp"
  ChatModelField.cpp
  ChatPassage.cpp
  ChatPicker.cpp
  ChatPrompts.cpp
  ChatQueue.cpp
  ChatTask.cpp
  ChatTranscript.cpp
  ChatUsage.cpp
  MessageText.cpp
  "${harness_dir}/client/SourceTokens.cpp"
  "${chat_dir}/MarkdownDocument.cpp" "${chat_dir}/SourceSyntax.cpp"
  "${harness_dir}/client/HarnessProcess.cpp" "${harness_dir}/platform/AppPaths.cpp")
set_target_properties(neverd-harness-ui PROPERTIES AUTOMOC ON
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_features(neverd-harness-ui PRIVATE cxx_std_20)
target_include_directories(neverd-harness-ui PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../../pluginsdk/gui" "${harness_dir}" "${chat_dir}"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/neverd-gui/app")
target_link_libraries(neverd-harness-ui PRIVATE Qt6::Widgets Qt6::Svg)
# Keep the workbench's Codicons available to a standalone plugin build.
# Use the host's active appearance for the ink.
set(harness_icons "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/neverd-gui/resources/icons")
qt_add_resources(neverd-harness-ui harness_launcher
  PREFIX "/neverd-harness-ui/icons" BASE "${harness_icons}"
  FILES
    "${harness_icons}/chevron_left-dark.svg"
    "${harness_icons}/chevron_right-dark.svg"
    "${harness_icons}/chevron_down-dark.svg"
    "${harness_icons}/chevron_up-dark.svg"
    "${harness_icons}/filter.svg"
    "${harness_icons}/comment.svg"
    "${harness_icons}/string_references.svg"
    "${harness_icons}/refresh.svg"
    "${harness_icons}/pseudocode.svg"
    "${harness_icons}/keyboard.svg"
    "${harness_icons}/patch_nop.svg"
    "${harness_icons}/back.svg"
    "${harness_icons}/forward.svg"
    "${harness_icons}/search_text.svg"
    "${harness_icons}/start_previous.svg"
    "${harness_icons}/copy.svg"
    "${harness_icons}/file_produce.svg"
    "${harness_icons}/pin.svg"
    "${harness_icons}/bookmark.svg"
    "${harness_icons}/file_load.svg"
    "${harness_icons}/save.svg"
    "${harness_icons}/rename.svg"
    "${harness_icons}/options.svg"
    "${harness_icons}/link.svg"
    "${harness_icons}/view_list.svg"
    "${harness_icons}/font.svg"
    "${harness_icons}/check.svg"
    "${harness_icons}/help.svg"
    "${harness_icons}/undo.svg"
    "${harness_icons}/view_details.svg"
    "${harness_icons}/output_clear.svg"
    "${harness_icons}/calculator.svg"
    "${harness_icons}/zoom_reset.svg"
    "${harness_icons}/list_remove.svg"
    "${harness_icons}/up.svg"
    "${harness_icons}/down.svg"
    "${harness_icons}/start_new.svg"
    "${harness_icons}/sync.svg"
    "${harness_icons}/dock_back.svg"
    "${harness_icons}/float.svg"
    "${harness_icons}/text_view.svg"
    "${harness_icons}/jump.svg"
    "${harness_icons}/close_small.svg"
    "${harness_icons}/chrome_close.svg"
    "${harness_icons}/package.svg"
    "${harness_icons}/source_optimize.svg"
    "${harness_icons}/source_control_flow.svg")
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
