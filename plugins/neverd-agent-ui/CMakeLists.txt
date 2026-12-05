cmake_minimum_required(VERSION 3.24)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(NeverDAgentUi LANGUAGES CXX)
  find_package(Qt6 6.12 REQUIRED COMPONENTS Widgets LinguistTools)
endif()

set(agent_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/neverd-agent")
add_library(neverd-agent-ui MODULE AgentUiPlugin.cpp ChatTranscript.cpp
  "${agent_dir}/client/AgentProcess.cpp" "${agent_dir}/platform/AppPaths.cpp")
set_target_properties(neverd-agent-ui PROPERTIES AUTOMOC ON
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_features(neverd-agent-ui PRIVATE cxx_std_20)
target_include_directories(neverd-agent-ui PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../../pluginsdk/gui" "${agent_dir}")
target_link_libraries(neverd-agent-ui PRIVATE Qt6::Widgets)
# The conversation's own catalogs, loaded for the workbench's language.
file(GLOB agent_ui_translations CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/i18n/*.ts")
if(agent_ui_translations)
  qt_add_translations(neverd-agent-ui TS_FILES ${agent_ui_translations}
    SOURCE_TARGETS neverd-agent-ui RESOURCE_PREFIX /neverd-agent-ui/i18n
    LUPDATE_TARGET neverd-agent-ui_lupdate
    LRELEASE_TARGET neverd-agent-ui_lrelease)
endif()
if(APPLE)
  set_property(TARGET neverd-agent-ui PROPERTY INSTALL_RPATH
    "@executable_path/../Frameworks")
endif()
if(MSVC)
  target_compile_options(neverd-agent-ui PRIVATE /utf-8 /W4)
endif()
set(agent_ui_package_dir plugins/neverd-agent-ui)
if(APPLE AND TARGET neverd-qt)
  set(agent_ui_package_dir PlugIns/neverd-agent-ui)
  set(agent_ui_install_dir
    "$<TARGET_BUNDLE_DIR_NAME:neverd-qt>/Contents/${agent_ui_package_dir}")
  if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    set(agent_ui_install_dir "NeverD.app/Contents/${agent_ui_package_dir}")
  endif()
  set(agent_ui_package_dir "../${agent_ui_package_dir}")
else()
  set(agent_ui_install_dir "bin/${agent_ui_package_dir}")
endif()
if(TARGET neverd-qt)
  # Use the same executable-relative plugin layout in the build and installation.
  set(agent_ui_output "$<TARGET_FILE_DIR:neverd-qt>/${agent_ui_package_dir}")
  set_target_properties(neverd-agent-ui PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${agent_ui_output}" RUNTIME_OUTPUT_DIRECTORY "${agent_ui_output}")
endif()
file(GENERATE OUTPUT "$<TARGET_FILE_DIR:neverd-agent-ui>/plugin.json"
  INPUT "${CMAKE_CURRENT_SOURCE_DIR}/plugin.json.in")
set_property(TARGET neverd-agent-ui PROPERTY NEVERD_PLUGIN_PACKAGE_DIR
  "${agent_ui_package_dir}")
install(TARGETS neverd-agent-ui
  LIBRARY DESTINATION "${agent_ui_install_dir}"
  RUNTIME DESTINATION "${agent_ui_install_dir}")
install(FILES "$<TARGET_FILE_DIR:neverd-agent-ui>/plugin.json"
  DESTINATION "${agent_ui_install_dir}")
