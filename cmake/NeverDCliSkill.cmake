# Stage the same portable skill for build-tree and installed CLI users.
function(neverd_stage_cli_skill target)
  set(_skill "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../resources/skills/neverd-cli")
  add_custom_target(${target}-skill
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:${target}>/skills/neverd-cli"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory "${_skill}"
      "$<TARGET_FILE_DIR:${target}>/skills/neverd-cli"
    VERBATIM)
  add_dependencies(${target} ${target}-skill)
endfunction()

function(neverd_install_cli_skill)
  install(DIRECTORY "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../resources/skills/neverd-cli/"
    DESTINATION bin/skills/neverd-cli FILES_MATCHING PATTERN "*.md")
endfunction()
