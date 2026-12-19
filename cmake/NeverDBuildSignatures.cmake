# Both the full build and the standalone Qt workbench stage one runtime
# tree. On macOS the development app links to its sibling worker directory.
if(TARGET neverd-worker)
  set(_signature_host neverd-worker)
else()
  set(_signature_host neverd)
endif()
add_custom_target(copy_sigs ALL
  COMMAND "${CMAKE_COMMAND}" -Dsignature_optional=ON
          "-Dsignature_destination=$<TARGET_FILE_DIR:${_signature_host}>/signature"
          -P "${CMAKE_CURRENT_LIST_DIR}/NeverDStageSignatures.cmake"
  COMMENT "Staging bundled signatures"
  VERBATIM)
unset(_signature_host)
if(TARGET neverd-gui)
  add_dependencies(neverd-gui copy_sigs)
endif()
