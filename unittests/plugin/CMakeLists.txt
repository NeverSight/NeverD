add_library(neverd-native-plugin-fixture SHARED
  Inputs/native_fixture_plugin.c
)

add_library(neverd-no-export-plugin-fixture SHARED
  Inputs/no_export_plugin.c
)

add_library(neverd-null-name-plugin-fixture SHARED
  Inputs/null_name_plugin.c
)

add_library(neverd-lifecycle-probe-plugin-fixture SHARED
  Inputs/lifecycle_probe_plugin.c
)

foreach(_fixture_target IN ITEMS
    neverd-native-plugin-fixture
    neverd-no-export-plugin-fixture
    neverd-null-name-plugin-fixture
    neverd-lifecycle-probe-plugin-fixture)
  target_include_directories(${_fixture_target} PRIVATE
    ${CMAKE_SOURCE_DIR}/include
  )
  set_target_properties(${_fixture_target} PROPERTIES
    PREFIX ""
    FOLDER "NeverD/Tests/Fixtures"
  )
endforeach()

set_target_properties(neverd-native-plugin-fixture PROPERTIES
  OUTPUT_NAME "neverd_native_plugin_fixture"
)
set_target_properties(neverd-no-export-plugin-fixture PROPERTIES
  OUTPUT_NAME "neverd_no_export_plugin_fixture")
set_target_properties(neverd-null-name-plugin-fixture PROPERTIES
  OUTPUT_NAME "neverd_null_name_plugin_fixture")
set_target_properties(neverd-lifecycle-probe-plugin-fixture PROPERTIES
  OUTPUT_NAME "neverd_lifecycle_probe_plugin_fixture"
  C_STANDARD 11
  C_STANDARD_REQUIRED YES
  C_EXTENSIONS NO)

set(_neverd_plugin_runtime_test_sources
  ${CMAKE_SOURCE_DIR}/lib/sdk/plugin/PluginManager.cpp)
set(_neverd_plugin_runtime_test_libs ${CMAKE_DL_LIBS})
if(NEVERD_PYTHON_PLUGIN_HOST_ENABLED)
  list(APPEND _neverd_plugin_runtime_test_sources
    ${CMAKE_SOURCE_DIR}/lib/sdk/plugin/PythonPluginBridge.cpp
    ${CMAKE_SOURCE_DIR}/lib/sdk/plugin/PythonPluginError.cpp
    ${CMAKE_SOURCE_DIR}/lib/sdk/plugin/PythonPluginInterpreter.cpp
    ${CMAKE_SOURCE_DIR}/lib/sdk/plugin/PythonPluginMarshal.cpp
    ${CMAKE_SOURCE_DIR}/lib/sdk/plugin/PythonPluginRuntime.cpp)
  list(APPEND _neverd_plugin_runtime_test_libs Python3::Python)
endif()

add_library(neverd-plugin-runtime-test-support STATIC
  ${_neverd_plugin_runtime_test_sources})
target_include_directories(neverd-plugin-runtime-test-support PUBLIC
  ${CMAKE_SOURCE_DIR}/include
  ${CMAKE_SOURCE_DIR}/lib/sdk/plugin)
target_compile_features(neverd-plugin-runtime-test-support PUBLIC cxx_std_20)
target_link_libraries(neverd-plugin-runtime-test-support PUBLIC
  ${_neverd_plugin_runtime_test_libs})
set_target_properties(neverd-plugin-runtime-test-support PROPERTIES
  FOLDER "NeverD/Tests/Support")
if(NEVERD_PYTHON_PLUGIN_HOST_ENABLED)
  target_compile_definitions(neverd-plugin-runtime-test-support PRIVATE
    NEVERD_ENABLE_PYTHON_PLUGINS=1
    NEVERD_PYTHON_SDK_VERSION="${PROJECT_VERSION}")
endif()

add_neverd_unittest(NeverDPluginRuntimeTests
  PluginRuntimeTests.cpp
  LINK_LIBS neverd-plugin-runtime-test-support
)
add_dependencies(NeverDPluginRuntimeTests
  neverd-native-plugin-fixture
  neverd-no-export-plugin-fixture
  neverd-null-name-plugin-fixture
  neverd-lifecycle-probe-plugin-fixture)
if(NEVERD_PYTHON_PLUGIN_HOST_ENABLED)
  add_dependencies(NeverDPluginRuntimeTests neverd-python-plugin-sdk)
endif()
target_compile_definitions(NeverDPluginRuntimeTests PRIVATE
  NEVERD_NATIVE_PLUGIN_FIXTURE="$<TARGET_FILE:neverd-native-plugin-fixture>"
  NEVERD_NO_EXPORT_PLUGIN_FIXTURE="$<TARGET_FILE:neverd-no-export-plugin-fixture>"
  NEVERD_NULL_NAME_PLUGIN_FIXTURE="$<TARGET_FILE:neverd-null-name-plugin-fixture>"
  NEVERD_LIFECYCLE_PROBE_FIXTURE="$<TARGET_FILE:neverd-lifecycle-probe-plugin-fixture>"
  NEVERD_PYTHON_FILE_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/Inputs/RuntimeLifecyclePlugin.py"
  NEVERD_TEST_PYTHON_PLUGINS_ENABLED=$<BOOL:${NEVERD_PYTHON_PLUGIN_HOST_ENABLED}>)

if(NEVERD_BUILD_PLUGINS AND TARGET neverd AND TARGET example_plugin)
  add_test(
    NAME NeverDExamplePluginTests
    COMMAND "${CMAKE_COMMAND}" -E env
            "NEVERD_TEST_CLI=$<TARGET_FILE:neverd>"
            "NEVERD_TEST_EXAMPLE_PLUGIN=$<TARGET_FILE:example_plugin>"
            "NEVERD_TEST_LIFECYCLE_PLUGIN=$<TARGET_FILE:neverd-lifecycle-probe-plugin-fixture>"
            "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/test_plugin_cli.py" -v
  )
  set_tests_properties(NeverDExamplePluginTests PROPERTIES
    LABELS NeverDExamplePluginTests
    TIMEOUT 120)
  add_dependencies(NeverDUnitTests
    neverd
    example_plugin
    neverd-lifecycle-probe-plugin-fixture)
endif()

if(NEVERD_BUILD_SHARED)
  add_library(neverd-bytecode-plugin-fixture SHARED
    ${CMAKE_SOURCE_DIR}/plugins/example/bytecode/bytecode_plugin.c)
  target_link_libraries(neverd-bytecode-plugin-fixture PRIVATE neverd_shared)
  set_target_properties(neverd-bytecode-plugin-fixture PROPERTIES
    PREFIX "" C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
  add_neverd_unittest(NeverDPluginTests
    PluginManagerTests.cpp
    LINK_LIBS neverd_shared
  )

  add_dependencies(NeverDPluginTests neverd-native-plugin-fixture)
  add_dependencies(NeverDPluginTests neverd-bytecode-plugin-fixture)
  target_compile_definitions(NeverDPluginTests PRIVATE
    NEVERD_NATIVE_PLUGIN_FIXTURE="$<TARGET_FILE:neverd-native-plugin-fixture>"
    NEVERD_BYTECODE_PLUGIN_FIXTURE="$<TARGET_FILE:neverd-bytecode-plugin-fixture>"
  )
endif()

if(NEVERD_PYTHON_PLUGIN_HOST_ENABLED)
  add_neverd_unittest(NeverDPythonPluginTests
    PythonPluginTests.cpp
    LINK_LIBS neverd_shared
  )

  target_compile_definitions(NeverDPythonPluginTests PRIVATE
    NEVERD_PYTHON_LIFECYCLE_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/Inputs/LifecyclePlugin.py"
    NEVERD_PYTHON_BYTECODE_FIXTURE="${CMAKE_SOURCE_DIR}/pluginsdk/python/examples/external_bytecode.py"
    NEVERD_PYTHON_ARCH_FIXTURE="$<TARGET_FILE_DIR:neverd_shared>/sdk/python/examples/tiny_arch.py"
    NEVERD_PYTHON_RAISING_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/Inputs/RaisingPlugin.py"
  )

  add_test(NAME NeverDArchitecturePluginSDK
    COMMAND "${CMAKE_COMMAND}" -E env
            "NEVERD_TEST_LIBNEVERD=$<TARGET_FILE:neverd_shared>"
            "PYTHONPATH=${CMAKE_SOURCE_DIR}/pluginsdk/python"
            "${Python3_EXECUTABLE}" -B -m unittest discover
            -s "${CMAKE_SOURCE_DIR}/pluginsdk/python/tests"
            -p test_architecture_integration.py -v)
  set_tests_properties(NeverDArchitecturePluginSDK PROPERTIES
    LABELS "NeverDArchitecturePluginSDK;NeverDPythonPluginTests" TIMEOUT 60)

  if(TARGET neverd)
    add_test(NAME NeverDArchitecturePluginCLI
      COMMAND "${CMAKE_COMMAND}" -E env
              "NEVERD_TEST_CLI=$<TARGET_FILE:neverd>"
              "NEVERD_TEST_PYTHON_SDK=$<TARGET_FILE_DIR:neverd_shared>/sdk/python"
              "${Python3_EXECUTABLE}"
              "${CMAKE_CURRENT_SOURCE_DIR}/test_architecture_cli.py" -v)
    set_tests_properties(NeverDArchitecturePluginCLI PROPERTIES
      LABELS "NeverDArchitecturePluginCLI;NeverDPythonPluginTests" TIMEOUT 120)
    add_dependencies(NeverDPythonPluginTests neverd)
  endif()

  # A focused adapter test remains link-independent from the decompiler core.
  # This makes GIL/lifetime/traceback regressions cheap to isolate.
  add_neverd_unittest(NeverDPythonRuntimeTests
    PythonRuntimeTests.cpp
    LINK_LIBS neverd-plugin-runtime-test-support
  )
  target_compile_definitions(NeverDPythonRuntimeTests PRIVATE
    NEVERD_PYTHON_RUNTIME_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/Inputs/RuntimeLifecyclePlugin.py"
    NEVERD_PYTHON_RAISING_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/Inputs/RaisingPlugin.py"
    NEVERD_PYTHON_STALE_PROBE_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/Inputs/StaleSessionProbePlugin.py"
    NEVERD_PYTHON_RELOAD_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/Inputs/ReloadStatePlugin.py"
    NEVERD_NATIVE_PLUGIN_FIXTURE="$<TARGET_FILE:neverd-native-plugin-fixture>"
  )
  add_dependencies(NeverDPythonRuntimeTests neverd-native-plugin-fixture)
endif()
