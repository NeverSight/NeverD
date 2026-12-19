# Qt's QML scanner installs into the build target's bundle name. Collect its
# selected modules before deploying native dependencies against the final name.
function(neverd_collect_harness_imports stage output)
  set(CMAKE_INSTALL_PREFIX "${CMAKE_INSTALL_PREFIX}/${stage}")
  set(QT_DEPLOY_PREFIX "${QT_DEPLOY_PREFIX}/${stage}")
  qt6_deploy_qml_imports(TARGET neverd-harness-gui PLUGINS_FOUND plugins)
  list(TRANSFORM plugins REPLACE "^neverd-harness-gui[.]app/" "NeverD Harness.app/")
  list(REMOVE_DUPLICATES plugins)
  set(${output} "${plugins}" PARENT_SCOPE)
endfunction()

string(RANDOM LENGTH 12 ALPHABET 0123456789abcdef stage_id)
set(stage ".neverd-harness-qml-${stage_id}")
neverd_collect_harness_imports("${stage}" harness_plugins)
file(INSTALL "${QT_DEPLOY_PREFIX}/${stage}/neverd-harness-gui.app/Contents/"
  DESTINATION "${CMAKE_INSTALL_PREFIX}/NeverD Harness.app/Contents" TYPE DIRECTORY USE_SOURCE_PERMISSIONS)
file(REMOVE_RECURSE "${QT_DEPLOY_PREFIX}/${stage}")
qt6_deploy_runtime_dependencies(EXECUTABLE "NeverD Harness.app"
  ADDITIONAL_MODULES ${harness_plugins} DEPLOY_TOOL_OPTIONS "-executable=bin/neverd-harness")
