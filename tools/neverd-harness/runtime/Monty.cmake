# Build the native sandbox from the Monty submodule and keep its dependency
# record beside the staged runtime.
find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
set(NEVERD_HARNESS_MONTY_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/../../../third_party/monty"
  CACHE PATH "Monty source checkout; the third_party/monty submodule by default")
set(NEVERD_HARNESS_MONTY_OFFLINE OFF CACHE BOOL "Build Monty from an already populated Cargo cache, without network access")
set(NEVERD_HARNESS_MONTY_PREBUILT_DIR "" CACHE PATH "Optional verified prebuilt Monty runtime directory for headless packaging")
# The earlier settings named a directory holding the source archive. The
# source is a submodule now, and either of them still asks for an offline build.
if(NEVERD_HARNESS_MONTY_OFFLINE_DIR OR NEVERD_HARNESS_MONTY_WHEEL_DIR)
  set(NEVERD_HARNESS_MONTY_OFFLINE ON)
endif()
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
set(_monty_stage "${CMAKE_CURRENT_LIST_DIR}/stage_monty.py")
# The submodule's commit is not a file a build graph can depend on. The stage
# step runs with every build and returns at once for a clean checkout it has
# already staged; Cargo judges an edited one.
add_custom_target(neverd-harness-python-stage
  COMMAND "${Python3_EXECUTABLE}" "${_monty_stage}" "${CMAKE_SYSTEM_NAME}" "${_monty_arch}"
    "${_monty_runtime}" "${NEVERD_HARNESS_MONTY_SOURCE_DIR}" "${NEVERD_HARNESS_MONTY_OFFLINE}"
    "${NEVERD_HARNESS_MONTY_PREBUILT_DIR}"
  BYPRODUCTS "${_monty_runtime}" "${_monty_dir}/monty.cdx.json"
  COMMENT "Staging the Monty interpreter"
  USES_TERMINAL VERBATIM)
add_custom_target(neverd-harness-python-runtime
  COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:neverd-harness>"
  COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_monty_runtime}"
    "$<TARGET_FILE_DIR:neverd-harness>/${_monty_name}"
  VERBATIM)
add_dependencies(neverd-harness-python-runtime neverd-harness-python-stage)
add_dependencies(neverd-harness neverd-harness-python-runtime)
install(PROGRAMS "${_monty_runtime}" DESTINATION bin)
install(FILES "${_monty_dir}/monty.cdx.json" "${CMAKE_CURRENT_LIST_DIR}/Monty-LICENSE.txt"
  DESTINATION share/neverd-harness/licenses/monty)
