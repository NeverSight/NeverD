# Qt's QML scanner installs into the build target's bundle name. Collect its
# selected modules before deploying native dependencies against the final name.
function(neverd_collect_agent_imports stage output)
  set(CMAKE_INSTALL_PREFIX "${CMAKE_INSTALL_PREFIX}/${stage}")
  set(QT_DEPLOY_PREFIX "${QT_DEPLOY_PREFIX}/${stage}")
  qt6_deploy_qml_imports(TARGET neverd-agent-qt PLUGINS_FOUND plugins)
  list(TRANSFORM plugins REPLACE "^neverd-agent-qt[.]app/" "NeverD Agent.app/")
  list(REMOVE_DUPLICATES plugins)
  set(${output} "${plugins}" PARENT_SCOPE)
endfunction()

string(RANDOM LENGTH 12 ALPHABET 0123456789abcdef stage_id)
set(stage ".neverd-agent-qml-${stage_id}")
neverd_collect_agent_imports("${stage}" agent_plugins)
file(INSTALL "${QT_DEPLOY_PREFIX}/${stage}/neverd-agent-qt.app/Contents/"
  DESTINATION "${CMAKE_INSTALL_PREFIX}/NeverD Agent.app/Contents" TYPE DIRECTORY USE_SOURCE_PERMISSIONS)
file(REMOVE_RECURSE "${QT_DEPLOY_PREFIX}/${stage}")
qt6_deploy_runtime_dependencies(EXECUTABLE "NeverD Agent.app"
  ADDITIONAL_MODULES ${agent_plugins} DEPLOY_TOOL_OPTIONS "-executable=bin/neverd-agent")
