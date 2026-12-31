cmake_minimum_required(VERSION 3.24)
cmake_path(GET engine PARENT_PATH origin)
file(MAKE_DIRECTORY "${destination}")
if(cli AND NOT cli STREQUAL "${destination}/neverd")
  execute_process(COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${cli}" "${destination}/neverd"
    COMMAND_ERROR_IS_FATAL ANY)
endif()
if(origin STREQUAL destination)
  return()
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${engine}" "${destination}"
  COMMAND_ERROR_IS_FATAL ANY)
if(IS_DIRECTORY "${origin}/sdk/python")
  file(COPY "${origin}/sdk/python" DESTINATION "${destination}/sdk"
    PATTERN "__pycache__" EXCLUDE PATTERN "*.pyc" EXCLUDE)
endif()
if(IS_DIRECTORY "${origin}/plugins/architectures/zenella")
  file(COPY "${origin}/plugins/architectures/zenella" DESTINATION "${destination}/plugins/architectures"
    PATTERN "__pycache__" EXCLUDE PATTERN "*.pyc" EXCLUDE)
endif()
