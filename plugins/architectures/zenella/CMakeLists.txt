# Only stage the shipped processor, not arbitrary plugins or local caches.
set(_staged "$<TARGET_FILE_DIR:neverd_shared>/plugins/architectures/zenella")
add_custom_target(neverd-zenella
  COMMAND ${CMAKE_COMMAND} -E make_directory "${_staged}/decoder"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${CMAKE_CURRENT_SOURCE_DIR}/zenella.py" "${CMAKE_CURRENT_SOURCE_DIR}/architecture_demo.py"
      "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE" "${CMAKE_CURRENT_SOURCE_DIR}/NOTICE" "${CMAKE_CURRENT_SOURCE_DIR}/README.md"
      "${_staged}"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
      "${CMAKE_CURRENT_SOURCE_DIR}/decoder/__init__.py" "${CMAKE_CURRENT_SOURCE_DIR}/decoder/zenella_core.py"
      "${CMAKE_CURRENT_SOURCE_DIR}/decoder/prezen_core.py" "${CMAKE_CURRENT_SOURCE_DIR}/decoder/opcodes.py"
      "${CMAKE_CURRENT_SOURCE_DIR}/decoder/reports.py" "${CMAKE_CURRENT_SOURCE_DIR}/decoder/cpuid_descriptions.json"
      "${_staged}/decoder"
  VERBATIM
  COMMENT "Staging the official Zenella processor")
add_dependencies(neverd_shared neverd-zenella)
