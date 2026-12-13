foreach(_neverd_linux_test IN LISTS NeverDLinuxProcessTests_TESTS)
  if(_neverd_linux_test MATCHES
      "^Backends/LinuxProcess\\.SustainedGPUCommandsPreserveTimeAndContextOwnership/")
    # Both O0 and O2 run with their own 30-second guest deadline.
    set_tests_properties("${_neverd_linux_test}" PROPERTIES TIMEOUT 75)
    # Let the sustained WHP run keep its guest deadline without competing
    # with other CTest jobs for the hosted Windows CPU.
    if(_neverd_linux_test MATCHES "/WhpX64(  # GetParam\\(\\) = .*)?$")
      set_tests_properties("${_neverd_linux_test}" PROPERTIES RUN_SERIAL TRUE)
    endif()
  endif()
endforeach()
unset(_neverd_linux_test)
