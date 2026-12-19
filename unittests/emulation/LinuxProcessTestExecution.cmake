foreach(_neverd_linux_test IN LISTS NeverDLinuxProcessTests_TESTS)
  if(_neverd_linux_test MATCHES
      "^Backends/LinuxProcess\\.SustainedGPUCommandsPreserveTimeAndContextOwnership/")
    # Allow 60 seconds of guest execution and 15 seconds for host overhead.
    set_tests_properties("${_neverd_linux_test}" PROPERTIES TIMEOUT 75)
    # WHP x64 shares that budget across O0 and O2 and runs in isolation.
    if(_neverd_linux_test MATCHES "/WhpX64(  # GetParam\\(\\) = .*)?$")
      set_tests_properties("${_neverd_linux_test}" PROPERTIES RUN_SERIAL TRUE)
    endif()
  endif()
endforeach()
unset(_neverd_linux_test)
