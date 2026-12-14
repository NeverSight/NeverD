# Build the native sandbox once and keep its dependency record beside the staged runtime.
find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
set(NEVERD_HARNESS_MONTY_OFFLINE_DIR "" CACHE PATH "Offline directory holding the pinned Monty source archive")
set(NEVERD_HARNESS_MONTY_PREBUILT_DIR "" CACHE PATH "Optional verified prebuilt Monty runtime directory for headless packaging")
set(_monty_dir "${CMAKE_CURRENT_BINARY_DIR}/harness-python")
set(_monty_name "neverd-harness-python${CMAKE_EXECUTABLE_SUFFIX}")
set(_monty_runtime "${_monty_dir}/${_monty_name}")
set(_monty_arch "${CMAKE_SYSTEM_PROCESSOR}")
if(APPLE AND CMAKE_OSX_ARCHITECTURES)
  string(REPLACE ";" "," _monty_arch "${CMAKE_OSX_ARCHITECTURES}")
elseif(WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 4)
  set(_monty_arch "x86")
elseif(WIN32 AND CMAKE_GENERATOR_PLATFORM)
  set(_monty_arch "${CMAKE_GENERATOR_PLATFORM}")
endif()
# Accept the previous offline cache setting; it now needs the pinned source archive.
if(NEVERD_HARNESS_MONTY_WHEEL_DIR AND NOT NEVERD_HARNESS_MONTY_OFFLINE_DIR)
  set(NEVERD_HARNESS_MONTY_OFFLINE_DIR "${NEVERD_HARNESS_MONTY_WHEEL_DIR}")
endif()
set(_monty_inputs)
if(NEVERD_HARNESS_MONTY_PREBUILT_DIR)
  list(APPEND _monty_inputs "${NEVERD_HARNESS_MONTY_PREBUILT_DIR}/${_monty_name}"
    "${NEVERD_HARNESS_MONTY_PREBUILT_DIR}/monty.cdx.json")
elseif(NEVERD_HARNESS_MONTY_OFFLINE_DIR)
  list(APPEND _monty_inputs "${NEVERD_HARNESS_MONTY_OFFLINE_DIR}/monty-1bb51277758cd3b957baff77345b3bd39a3f0c1c.tar.gz")
endif()
set(_monty_stage "${CMAKE_CURRENT_LIST_DIR}/stage_monty.py")
set(_monty_patch "${CMAKE_CURRENT_LIST_DIR}/monty-byteops.patch")
add_custom_command(OUTPUT "${_monty_runtime}" "${_monty_dir}/monty.cdx.json"
  COMMAND "${Python3_EXECUTABLE}" "${_monty_stage}" "${CMAKE_SYSTEM_NAME}" "${_monty_arch}"
    "${_monty_runtime}" "${NEVERD_HARNESS_MONTY_OFFLINE_DIR}" "${NEVERD_HARNESS_MONTY_PREBUILT_DIR}"
  DEPENDS "${_monty_stage}" "${_monty_patch}" ${_monty_inputs} VERBATIM)
add_custom_target(neverd-harness-python-runtime
  COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:neverd-harness>"
  COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_monty_runtime}"
    "$<TARGET_FILE_DIR:neverd-harness>/${_monty_name}"
  DEPENDS "${_monty_runtime}" "${_monty_dir}/monty.cdx.json" VERBATIM)
add_dependencies(neverd-harness neverd-harness-python-runtime)
install(PROGRAMS "${_monty_runtime}" DESTINATION bin)
install(FILES "${_monty_dir}/monty.cdx.json" "${CMAKE_CURRENT_LIST_DIR}/Monty-LICENSE.txt"
  DESTINATION share/neverd-harness/licenses/monty)
