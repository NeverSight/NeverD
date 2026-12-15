# This case compiles eight fault-mode and width combinations. Keep the normal
# deadline without competing compiler jobs on hosted Windows runners.
foreach(_neverd_f16c_case IN LISTS NeverDX86F16CStateTests_TESTS)
  if(_neverd_f16c_case STREQUAL "F16CFixture.StoreFaultsPreserveOutputsAndAccessBounds")
    set_tests_properties("${_neverd_f16c_case}" PROPERTIES RUN_SERIAL TRUE)
  endif()
endforeach()
unset(_neverd_f16c_case)
